// ======================================================================
//  ble_periph.cpp - periferico BLE de S3-OS (un solo servidor GATT)
// ======================================================================
// NimBLE solo permite UN servidor y los servicios deben existir antes de empezar a anunciar,
// asi que aqui se crean todos juntos la primera vez y despues cada modo solo cambia QUE se
// anuncia:
//   - Device Information (0x180A)  fabricante / modelo (lo crea BLEHIDDevice)
//   - Battery (0x180F)             nivel fijo 100%
//   - HID (0x1812)                 "Consumer Control": volumen, play/pausa, pistas
//   - Nordic UART (6E400001-...)   consola de texto: RX (escribir) / TX (notificaciones)
//
// Esta en un .cpp (no en un .ino) porque necesita clases de callbacks, y el generador de
// prototipos automaticos de los .ino se confunde con los metodos de una clase.
// Emparejamiento "Just Works" con bonding: el celular empareja sin pedir PIN.

#include "os_s3.h"
#include <BLEHIDDevice.h>
#include <BLESecurity.h>

#define NUS_SERVICE "6E400001-B5A3-F393-E0A9-E50E24DCCA9E"
#define NUS_RX      "6E400002-B5A3-F393-E0A9-E50E24DCCA9E"   // el celular escribe aqui
#define NUS_TX      "6E400003-B5A3-F393-E0A9-E50E24DCCA9E"   // S3-OS notifica aqui

static BLEServer*         srv = nullptr;
static BLEHIDDevice*      hid = nullptr;
static BLECharacteristic* hidIn = nullptr;
static BLECharacteristic* nusTx = nullptr;
static std::atomic<uint8_t> connCount{0};
static std::atomic<bool>  secured{false};
static uint8_t            advMode = BLE_ADV_BEACON;
static bool               advOn = false;

// Buffer circular de lo que llega por la consola (se llena desde la tarea de NimBLE)
static char              rxBuf[512];
static volatile uint16_t rxHead = 0, rxTail = 0;

static void rxPush(char c) {
  uint16_t n = (rxHead + 1) % sizeof(rxBuf);
  if (n == rxTail) return;                     // lleno: se descarta
  rxBuf[rxHead] = c;
  rxHead = n;
}

// HID "Consumer Control": un reporte (ID 1) de 16 bits con el codigo de uso (0 = soltar)
static const uint8_t HID_MAP[] = {
  0x05, 0x0C,        // Usage Page (Consumer)
  0x09, 0x01,        // Usage (Consumer Control)
  0xA1, 0x01,        // Collection (Application)
  0x85, 0x01,        //   Report ID (1)
  0x15, 0x00,        //   Logical Minimum (0)
  0x26, 0xFF, 0x03,  //   Logical Maximum (0x3FF)
  0x19, 0x00,        //   Usage Minimum (0)
  0x2A, 0xFF, 0x03,  //   Usage Maximum (0x3FF)
  0x75, 0x10,        //   Report Size (16)
  0x95, 0x01,        //   Report Count (1)
  0x81, 0x00,        //   Input (Data, Array, Absolute)
  0xC0               // End Collection
};

class SrvCallbacks : public BLEServerCallbacks {
  void onConnect(BLEServer* s) override {
    connCount++;
    Serial.printf("BLE: central conectada (%u)\n", (unsigned)connCount.load());
  }
  void onDisconnect(BLEServer* s) override {
    if (connCount) connCount--;
    secured = false;
    Serial.printf("BLE: central desconectada (%u)\n", (unsigned)connCount.load());
    if (advOn) BLEDevice::startAdvertising();  // NimBLE deja de anunciar al conectarse: se relanza
  }
};

class RxCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic* c) override {
    String v = c->getValue();
    for (size_t i = 0; i < v.length(); i++) rxPush(v[i]);
    // nRF Connect y otras apps suelen mandar cada comando sin salto de linea: se agrega uno
    if (v.length() && v[v.length() - 1] != '\n' && v[v.length() - 1] != '\r') rxPush('\n');
  }
};

class SecCallbacks : public BLESecurityCallbacks {
  uint32_t onPassKeyRequest() override { return 0; }
  void onPassKeyNotify(uint32_t) override {}
  bool onSecurityRequest() override { return true; }
  bool onConfirmPIN(uint32_t) override { return true; }
#if defined(CONFIG_NIMBLE_ENABLED)
  void onAuthenticationComplete(ble_gap_conn_desc* desc) override {
    secured = desc->sec_state.encrypted;
    Serial.printf("BLE: emparejamiento %s\n", secured.load() ? "OK (cifrado)" : "FALLO");
  }
#else
  void onAuthenticationComplete(esp_ble_auth_cmpl_t a) override {
    secured = a.success;
    Serial.printf("BLE: emparejamiento %s\n", secured.load() ? "OK" : "FALLO");
  }
#endif
};

// Salida hacia la consola BLE: junta texto y lo manda en notificaciones de 20 bytes
// (el tamano seguro con el MTU por defecto de 23)
class NusPrint : public Print {
 public:
  size_t write(uint8_t c) override {
    buf[n++] = c;
    if (n >= sizeof(buf) || c == '\n') flush();
    return 1;
  }
  void flush() override {
    if (!n) return;
    if (nusTx && connCount) {
      nusTx->setValue(buf, n);
      nusTx->notify();
      delay(4);                                // da tiempo a la pila entre paquetes
    }
    n = 0;
  }
 private:
  uint8_t buf[20];
  size_t  n = 0;
};
static NusPrint nusPrint;

bool blePeriphBegin() {
  if (srv) return true;
  if (!bleBegin()) return false;

  BLESecurity* sec = new BLESecurity();
  sec->setCapability(ESP_IO_CAP_NONE);         // sin pantalla de PIN: "Just Works"
  sec->setAuthenticationMode(true, false, true);   // bonding, sin MITM, Secure Connections
  BLEDevice::setSecurityCallbacks(new SecCallbacks());

  srv = BLEDevice::createServer();
  srv->setCallbacks(new SrvCallbacks());

  hid = new BLEHIDDevice(srv);                 // crea Device Information, HID y Battery
  hid->manufacturer()->setValue(String("S3-OS"));
  hid->pnp(0x02, 0x303A, 0x0001, 0x0100);      // origen USB, VID Espressif, PID/version propios
  hid->hidInfo(0x00, 0x01);
  hid->reportMap((uint8_t*)HID_MAP, sizeof(HID_MAP));
  hidIn = hid->inputReport(1);
  hid->setBatteryLevel(100);

  BLEService* nus = srv->createService(NUS_SERVICE);
  nusTx = nus->createCharacteristic(NUS_TX, BLECharacteristic::PROPERTY_NOTIFY);
  BLECharacteristic* rx = nus->createCharacteristic(NUS_RX, BLECharacteristic::PROPERTY_WRITE |
                                                            BLECharacteristic::PROPERTY_WRITE_NR);
  rx->setCallbacks(new RxCallbacks());

  hid->startServices();
  nus->start();
  Serial.println("BLE: periferico listo (Device Info + HID + Battery + consola UART)");
  return true;
}

bool blePeriphAdvertise(uint8_t mode) {
  if (!blePeriphBegin()) return false;
  BLEAdvertising* adv = BLEDevice::getAdvertising();
  adv->stop();
  adv->reset();
  adv->setName(String(devName));
  adv->setScanResponse(true);
  switch (mode) {
    case BLE_ADV_HID:
      adv->setAppearance(0x03C0);              // HID generico
      adv->addServiceUUID(hid->hidService()->getUUID());
      break;
    case BLE_ADV_CONSOLE:
      adv->addServiceUUID(BLEUUID(NUS_SERVICE));
      break;
    default:
      adv->addServiceUUID(BLEUUID((uint16_t)0x180A));
      break;
  }
  advMode = mode;
  for (uint8_t i = 0; i < 30; i++) {           // hasta 3 s: la pila puede no estar sincronizada aun
    if (adv->start()) { advOn = true; return true; }
    delay(100);
  }
  return false;
}

void blePeriphStop() {
  advOn = false;
  if (srv) BLEDevice::getAdvertising()->stop();
}

uint8_t blePeriphConnected() { return connCount; }
bool    blePeriphSecured()   { return secured; }

bool bleHidSend(uint16_t usage) {
  if (!hidIn || !connCount) return false;
  uint8_t r[2] = {(uint8_t)(usage & 0xFF), (uint8_t)(usage >> 8)};
  hidIn->setValue(r, 2);
  hidIn->notify();
  delay(12);
  r[0] = r[1] = 0;                             // soltar
  hidIn->setValue(r, 2);
  hidIn->notify();
  return true;
}

int bleNusRead() {
  if (rxHead == rxTail) return -1;
  char c = rxBuf[rxTail];
  rxTail = (rxTail + 1) % sizeof(rxBuf);
  return (uint8_t)c;
}

Print &bleNusPrint() { return nusPrint; }
void bleNusFlush() { nusPrint.flush(); }
