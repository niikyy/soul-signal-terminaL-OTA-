// ======================================================================
//  os_s3.h - declaraciones comunes de S3-OS
// ======================================================================
// El firmware esta repartido en varios .ino (os_s3.ino + os_s3_ble.ino + os_s3_wifitools.ino).
// Al compilar, PlatformIO/Arduino los une en un solo archivo y genera los prototipos solo, asi
// que esto no hace falta para compilar. Pero el IntelliSense de VS Code analiza cada .ino por
// separado y sin este header no ve ni los includes ni lo que esta definido en los otros archivos
// (por eso marcaba "uint8_t is undefined", "WiFi is undefined", etc.).
//
// Reglas:
//   - Los TIPOS (struct/enum) se definen SOLO aqui.
//   - Las variables globales se DEFINEN en su .ino y aqui solo van como extern.
//   - Toda funcion que se use desde otro .ino lleva su prototipo aqui.
#pragma once

#include <Arduino.h>
#include <SPI.h>
#include <Wire.h>
#include <Preferences.h>
#include <U8g2lib.h>
#include <RF24.h>
#include <RadioLib.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Update.h>
#include <BLEDevice.h>                 // BLE (pila NimBLE del core 3.3): ver os_s3_ble.ino
#include <BLEScan.h>
#include <BLEAdvertising.h>
#include <BLEServer.h>
#include <WebServer.h>                 // portal de configuracion: ver os_s3_portal.ino
#include <DNSServer.h>
#include <ArduinoJson.h>
#include <time.h>
#include <atomic>
#include "esp_wifi.h"                  // modo promiscuo (monitor de paquetes): ver os_s3_wifitools.ino
#include "sdkconfig.h"
#include "driver/gpio.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "esp_partition.h"
#include "mbedtls/sha256.h"

// ======================= Tipos =======================
enum Screen : uint8_t { SCR_HOME, SCR_INFO, SCR_BTNTEST, SCR_I2C, SCR_NRF, SCR_SPI, SCR_WIFI, SCR_OTA };
enum Focus : uint8_t { FOCUS_CAT, FOCUS_LIST };

enum ItemId : uint8_t {
  I_SW0, I_SW1, I_SW2, I_SW3, I_SW_ALL,          // I_SW0..I_SW3 deben ser consecutivos
  I_NRF_MENU,                                    // abre RADIO > nRF24 (config., Espectro, Enlace, Sniffer, Repetidor, etc.)
  I_LORA_MENU,                                   // abre RADIO > LoRa E22
  I_BLE_MENU,                                    // abre RADIO > BLE (os_s3_ble.ino)
  I_WIFITOOL_MENU,                               // abre RADIO > WiFi 2.4GHz (os_s3_wifitools.ino)
  I_INFO, I_BTN_TEST, I_I2C, I_UI_DEMO,
  I_WIFI_STAT, I_WIFI_SCAN, I_OTA, I_WIFI_SAVED, I_WIFI_MANUAL, I_WIFI_AUTO, I_TZ, I_OTA_URL, I_OTA_REVERT,
  I_PORTAL, I_CLOCK,                             // os_s3_portal.ino
  I_I2C_SENS, I_GPIO, I_PWM, I_FREQ, I_SWTIMER,  // os_s3_tools.ino (Fase 4)
  I_POWER, I_PIN, I_LOCK, I_LOG, I_CRASH, I_MESH, I_MQTT,   // os_s3_system.ino (Fase 5-7)
  I_INBOX, I_BGRX,                               // os_s3_bg.ino: bandeja y recepcion en segundo plano
  I_SUB_DISPLAY, I_SUB_SEC, I_SUB_UPDATE, I_SUB_DIAG,       // submenus de Sistema
  I_BRIGHT, I_AUTOSLEEP, I_FLIP, I_DEVNAME, I_RESET_CFG, I_ABOUT, I_POWEROFF
};

enum { B_UP, B_DOWN, B_ENTER, B_BACK, N_BTN };   // indices de btn[]

struct Button {
  uint8_t  pin;
  bool     state, lastRaw, longDone;   // state = presionado (ya filtrado)
  bool     evPress, evLong, evStep;    // eventos de este ciclo (evStep = pulsacion o repeticion)
  uint32_t tRaw, tDown, tRepeat;
};

struct Item { const char* name; uint8_t pin; bool on; bool activeLow; };
struct Config { uint8_t bright; uint8_t autoSleep; bool flip; uint8_t tz; bool wifiAuto; uint8_t power; };
enum PowerProfile : uint8_t { PWR_NORMAL, PWR_SAVE, PWR_MAX };   // Config.power

struct MqttCfg {                       // cliente MQTT (mqtt_client.cpp), NVS "mqtt"
  bool     en;
  char     host[64];
  uint16_t port;
  char     user[32];
  char     pass[64];
  char     base[48];                   // prefijo de topics, p. ej. "s3os/S3-OS"
};

struct SavedNet { char ssid[33]; char pass[64]; };                  // red WiFi guardada
struct ScanNet  { char ssid[33]; int8_t rssi; uint8_t auth; uint8_t ch; };   // resultado del escaneo
struct TzPreset { const char* name; const char* posix; };           // zona horaria (cadena POSIX)
struct OtaInfo  { char ver[16]; char url[160]; char sha[65]; char notes[40]; uint32_t size; };
struct NrfCfg   { uint8_t ver; uint8_t ch; uint8_t pa; uint8_t rate; bool ack; uint8_t crc; char tx[6]; char rx[6]; };
enum OtaState : uint8_t { OTA_NONE, OTA_NEW, OTA_SAME, OTA_OLDER, OTA_ERR };
struct LoraLinkStats {                 // resultado de una ronda de "Enlace" LoRa (ver loraLinkRound)
  uint8_t  ok, crc, corrupt, late, lost;
  float    rssiSum, snrSum;
  int32_t  ferrSum, ferrMin, ferrMax;
  uint8_t  ferrN;
  uint16_t bitErr;                     // bits distintos sumados en los corruptos
};
struct BleDev {                        // dispositivo BLE visto por el escaner (os_s3_ble.ino)
  char     mac[18];
  char     name[21];
  char     uuid[37];                   // primer UUID de servicio anunciado
  int8_t   rssi, txp;
  bool     hasTx, hasMfr, ibeacon, connectable;
  uint8_t  addrType;                   // 0 = publica, otro = aleatoria
  uint16_t company, seen;              // company = ID Bluetooth SIG del fabricante
  uint32_t lastSeen;                   // millis()
};

struct BleSensor {                     // sensor BLE decodificado (os_s3_ble.ino, modo Sensores)
  char     mac[18];
  char     name[13];
  uint8_t  type;                       // 1 ATC1441, 2 pvvx, 3 BTHome v2, 4 Ruuvi RAWv2
  float    temp, hum, press;           // NAN si el sensor no lo manda
  int16_t  batt;                       // % (-1 si no lo manda)
  uint16_t mv;                         // bateria en mV (0 si no lo manda)
  int8_t   rssi;
  uint16_t count;
  uint32_t lastSeen;
};

enum BleAdvMode : uint8_t { BLE_ADV_BEACON, BLE_ADV_HID, BLE_ADV_CONSOLE };

struct WtAp {                          // red vista por las herramientas WiFi (os_s3_wifitools.ino)
  char    ssid[33];
  uint8_t bssid[6];
  uint8_t ch;
  int8_t  rssi;
  uint8_t auth;
};

struct NetHost {                       // equipo encontrado en la red local (escaner ARP)
  uint32_t ip;                         // orden de red (como IPAddress)
  uint8_t  mac[6];
};

struct EnPacket {                      // paquete ESP-NOW recibido (net_tools.cpp -> os_s3_wifitools.ino)
  uint8_t mac[6];
  int8_t  rssi;
  uint8_t len;
  uint8_t data[250];
};

struct EnPeer {                        // otro equipo visto por ESP-NOW
  uint8_t  mac[6];
  char     name[17];
  int8_t   rssi;
  uint32_t lastSeen;
};

struct LoraCfg {                       // configuracion del E22 (os_s3.ino, se guarda en NVS "lora")
  uint8_t  ver;
  uint32_t freq;      // Hz
  uint8_t  bwIdx;     // indice a LORA_BW_VAL
  uint8_t  sf;        // 5..12
  uint8_t  cr;        // 5..8 (denominador 4/5 .. 4/8)
  int8_t   power;     // -9..22 dBm (limite real del chip, sin recorte artificial)
  uint8_t  sync;      // 0 = privado (0x12), 1 = publico (0x34, el que usan LoRaWAN/Meshtastic)
  uint8_t  crc;       // 0 = off, 1 = on (CRC de 16 bits)
  uint16_t preamble;  // simbolos
};

struct Weather {                       // ultimo clima descargado (os_s3_portal.ino)
  bool     valid;
  float    temp, feels, hum, wind, tmax, tmin;
  int      code;                       // codigo WMO de Open-Meteo
  bool     isDay;
  uint32_t fetchedAt;                  // millis()
};

enum I2cKind : uint8_t { IK_OTHER, IK_BME280, IK_BMP280, IK_SHT3X, IK_AHT, IK_BH1750, IK_MPU, IK_INA219, IK_DS3231, IK_MLX };   // sensores I2C (os_s3_tools.ino)

enum SwTimerMode : uint8_t { SWT_NONE, SWT_OFF_AFTER, SWT_ON_FOR, SWT_CYCLE, SWT_DAILY };
struct SwTimer {                       // temporizador de un switch (hw_tools.cpp corre la tarea)
  uint8_t  mode;                       // SwTimerMode
  uint32_t a, b;                       // segundos: OFF_AFTER/ON_FOR = a; CYCLE = a encendido, b apagado
  uint32_t t0;                         // millis() de inicio (o del ultimo cambio en CYCLE)
  uint16_t onMin, offMin;              // DAILY: minuto del dia (0..1439) para encender / apagar
  bool     phaseOn;                    // CYCLE: fase actual
};

struct Notif {                         // aviso de la recepcion en segundo plano (os_s3_bg.ino)
  char     src[10];                    // "LoRa", "ESP-NOW", "WiFi"...
  char     text[56];
  uint32_t t;                          // millis()
};

struct DeauthStats {                   // detector de ataques deauth (net_tools.cpp)
  uint32_t deauth, disassoc;           // tramas en el intervalo (se ponen a cero al leer)
  uint8_t  lastSrc[6], lastBssid[6];   // origen y BSSID de la ultima trama vista
  uint16_t lastReason;                 // codigo de motivo 802.11
  int8_t   lastRssi;
};

struct MenuItem { const char* label; uint8_t id; };
typedef void (*IconFn)(int, int);
struct Category { const char* name; const MenuItem* items; uint8_t count; IconFn icon; };

// ======================= Globales compartidas (definidas en os_s3.ino) =======================
extern U8G2_SSD1309_128X64_NONAME0_F_4W_HW_SPI u8g2;
extern Button   btn[N_BTN];
extern bool     needRedraw;
extern char     devName[17];
extern uint32_t autoT;

// ======================= Funciones compartidas =======================
// os_s3.ino: botones y widgets de la interfaz
void pollButtons();
void waitRelease(uint8_t pin, uint32_t timeoutMs);
void drawStatusBar(const char* title, bool showTemp);
void drawProgress(int x, int y, int w, int h, uint8_t pct);
void drawDialog(const char* l1, const char* l2, const char* foot);
void popup(const char* l1, const char* l2, uint32_t ms);
bool confirm(const char* l1, const char* l2);
void drawModeIntro(const char* title, const char* const* keys, uint8_t n, uint8_t pct, const char* status);
bool modeIntro(const char* title, const char* const* keys, uint8_t n, uint32_t minMs, const char* status);
bool textInput(const char* title, char* buf, uint8_t maxLen);
int  pickMenu(const char* title, char (*labels)[28], uint8_t n, uint8_t sel);
void go(uint8_t s);
// os_s3.ino: WiFi
void autoAbort();

// os_s3.ino: version (OS_VERSION se define alla porque make_manifest.py la lee de ese archivo)
const char* osVersionStr();
const char* resetReason();
// os_s3.ino: comandos de consola (los usan el monitor serie y la consola BLE)
void cmdExec(const char* line, Print &out);

// os_s3_ble.ino
void bleMenu();
extern BleSensor bleSens[];
extern uint8_t   bleSensCount;
bool bleBegin();

// ble_periph.cpp: periferico BLE (un solo servidor GATT con Device Information + HID + consola UART)
bool    blePeriphBegin();                // crea el servidor y los servicios (una sola vez; requiere bleBegin())
bool    blePeriphAdvertise(uint8_t mode);// BleAdvMode: que se anuncia (baliza, control HID, consola)
void    blePeriphStop();                 // deja de anunciar
uint8_t blePeriphConnected();            // centrales conectadas ahora
bool    blePeriphSecured();              // la conexion actual esta cifrada (emparejado)
bool    bleHidSend(uint16_t usage);      // "pulsa y suelta" una tecla multimedia (Consumer Control)
int     bleNusRead();                    // siguiente byte recibido por la consola BLE, -1 si no hay
Print  &bleNusPrint();                   // salida hacia la consola BLE (notificaciones)
void    bleNusFlush();                   // envia lo que quede en el buffer de salida
// os_s3.ino: configuracion y estado que tambien usa el portal web
extern Config   cfg;
extern char     otaUrl[128];
extern SavedNet saved[5];
extern uint8_t  savedCount;
extern LoraCfg  lcfg;
extern bool     loraReady;
extern Item     items[];
extern const TzPreset TZS[];
extern const char* const LORA_BW_LBL[10];
extern const char* AUTO_SLEEP_LBL[4];
void loraApply();
uint8_t tzCount();
uint8_t itemsCount();
void saveCfg();
void applyCfg();
void applyTz();
void savedAdd(const char* ssid, const char* pass);
void savedDel(uint8_t i);
void setSwitch(uint8_t i, bool on);
void loraSave();
bool timeValid();

// os_s3_wifitools.ino
void wifiToolsMenu();
// os_s3_portal.ino
void clockWeather();

// os_s3_tools.ino (Fase 4)
void i2cSensors();
void gpioTester();
void pwmGenerator();
void freqMeter();
void swTimersMenu();

// hw_tools.cpp: frecuencimetro por PCNT y tarea de temporizadores de los switches
extern SwTimer swTimers[4];
bool    freqBegin(uint8_t pin, bool pulldown);   // empieza a contar flancos de subida en el pin
int64_t freqCount();                             // flancos contados desde freqBegin (acumulado)
void    freqEnd();
void    swTimersBegin();                         // carga los horarios diarios de NVS y arranca la tarea
void    swTimerSet(uint8_t i, const SwTimer &t); // aplica (y guarda si es diario) el temporizador del switch i
uint32_t swTimerRemaining(uint8_t i);            // segundos hasta el proximo cambio (0 si no aplica)

// sys_log.cpp: registro de eventos en LittleFS (sobrevive a reinicios)
bool   logInit();
void   logEvent(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
String logTail(size_t maxBytes);                 // ultimo trozo del registro (empieza en un inicio de linea)
void   logClear();
size_t logSizeBytes();
bool   logFsOk();

// os_s3_system.ino (Fase 5 y 7)
void crashCheckAtBoot();                         // si se reinicio por un error: lo registra y lo muestra
void logViewer();
void crashShowLast();
void applyPower();                               // aplica cfg.power (CPU y ahorro del WiFi)
void applyPowerWifi();
bool pinIsSet();
bool pinCheck(const char* seq);                  // seq: letras U/D/E/B (mayus o minus)
void pinLock(const char* why);                   // bloquea hasta ingresar el PIN correcto
void pinMenu();
const char* pinGet();
void mqttMenu();
bool meshAvailable();                            // hay una imagen de Meshtastic en su particion
void bootSelector();                             // al encender: ENTER = S3-OS, BACK = Meshtastic
void bootMeshtastic();
const char* otaTargetLabel();                    // slot de S3-OS donde escribir el OTA (nunca el de Meshtastic)
String meshInstallFromUrl(const String &url);    // instala la app de Meshtastic desde una URL ("" = OK)

// mqtt_client.cpp: MQTT en su propia tarea (publica estado, recibe comandos)
extern MqttCfg mqttCfg;
void mqttBegin();                                // carga la config y arranca la tarea
void mqttSave();
bool mqttConnected();
void mqttStats(uint32_t* in, uint32_t* out);
void mqttPublishEvent(const char* sub, const char* payload);

// os_s3.ino: radio LoRa (lo usa la recepcion en segundo plano)
extern SX1262 e22;
bool loraUp();
void lmHandle(const uint8_t* p, size_t len, float rssi);
// os_s3_wifitools.ino: ESP-NOW
void enHandle(const EnPacket &p);
extern bool enFgActive;                          // el modo ESP-NOW de primer plano esta abierto

// os_s3_bg.ino: recepcion en segundo plano, avisos y bandeja de entrada
extern bool bgLoraOn, bgEspNowOn;
void bgBegin();                                  // carga la config y arranca la tarea
void bgMenu();
void inboxView();
void notifyPush(const char* src, const char* text);
extern Notif   notifs[];
extern uint8_t notifCount;
uint8_t notifyUnread();
void bgLoraSuspend();                            // una herramienta LoRa toma el E22 (el fondo se pausa)
void bgLoraResume();
// Guardia: se pone al principio de cada funcion LoRa de primer plano. Pausa la escucha de fondo
// mientras dura la funcion y la reanuda en cualquier "return".
struct LoraFg { LoraFg() { bgLoraSuspend(); } ~LoraFg() { bgLoraResume(); } };

// os_s3.ino: botones virtuales (pantalla remota del portal)
void remoteButton(uint8_t k, bool longPress);
// os_s3_portal.ino: el portal es un servicio en segundo plano
void portalMenu();
bool portalActive();
void portalSample();                             // guarda un punto de historial para el panel (cada 10 s)
void portalHead(String &h, const char* active);  // cabecera comun de las paginas del portal

// net_tools.cpp: detector de ataques deauth (modo promiscuo, solo cuenta tramas de gestion)
bool netDeauthStart();
void netDeauthStop();
void netDeauthTake(DeauthStats* out);

// net_tools.cpp: ARP, ping y ESP-NOW (en .cpp por los callbacks de ESP-IDF)
bool netArpProbe(uint32_t ip);                       // manda una consulta ARP (ip en orden de red)
bool netArpLookup(uint32_t ip, uint8_t mac[6]);      // busca la respuesta en la tabla ARP
bool netPingStart(uint32_t ip, uint32_t intervalMs, uint32_t timeoutMs);
void netPingStop();
bool netPingPoll(int32_t* ms);                       // siguiente resultado: ms, o -1 = sin respuesta
bool netEspNowBegin(uint8_t channel);
void netEspNowEnd();
bool netEspNowSend(const uint8_t mac[6], const uint8_t* data, uint8_t len);
bool netEspNowRecv(EnPacket* out);
void netEspNowSendStats(uint32_t* ok, uint32_t* fail);
