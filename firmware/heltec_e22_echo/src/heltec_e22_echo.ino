// ======================================================================
// heltec_e22_echo.ino - companero de pruebas para "Enlace" del E22 en S3-OS
// ======================================================================
// Para Heltec WiFi LoRa 32 (V3), que trae el mismo chip SX1262 que el E22-900M30S.
// Escucha LoRa con los MISMOS parametros por defecto del S3-OS (915MHz, SF9, BW125kHz,
// CR 4/5, sync privado 0x12, CRC on) y, apenas recibe un paquete, lo devuelve identico
// (eco). Eso es lo que usa "Enlace" del menu RADIO > LoRa E22 del S3-OS para medir
// perdida, RSSI y SNR contra un equipo de verdad y separado (sin el problema de
// acoplamiento por proximidad que tuvimos con el nRF24).
//
// Si en el S3-OS cambias Config (frecuencia/SF/BW/etc.), cambia los valores de
// abajo para que coincidan, o el eco no se va a escuchar.
//
// Pines: Heltec WiFi LoRa 32 V3 (SX1262 integrado en la placa, no hace falta cablear nada)
//   NSS=8  SCK=9  MOSI=10  MISO=11  RST=12  BUSY=13  DIO1=14
//   Vext (alimenta OLED y perifericos) = GPIO36, se enciende con LOW
//
// Si tu Heltec es V2 (chip SX1276, no SX1262) avisame y te armo la version para ese chip.
//
// ESP-NOW (Radio > WiFi > ESP-NOW del S3-OS): ademas del eco LoRa, el Heltec es un nodo ESP-NOW
// en el canal 1. Se anuncia como "Heltec" cada 2 s, contesta los ping de la "Prueba de enlace"
// y devuelve los mensajes ("eco: ..."). En el S3-OS hay que estar en el canal 1 (lo ofrece al entrar).

#include <SPI.h>
#include <RadioLib.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>

constexpr uint8_t PIN_NSS = 8, PIN_SCK = 9, PIN_MOSI = 10, PIN_MISO = 11;
constexpr uint8_t PIN_RST = 12, PIN_BUSY = 13, PIN_DIO1 = 14;
constexpr uint8_t PIN_VEXT = 36;

SX1262 radio = new Module(PIN_NSS, PIN_DIO1, PIN_RST, PIN_BUSY, SPI);

// Mismos valores por defecto que lcfg en el S3-OS - cambialos igual alla si los tocas aca
constexpr float    FREQ_MHZ = 915.0;
constexpr float    BW_KHZ   = 125.0;
constexpr uint8_t  SF       = 9;
constexpr uint8_t  CR       = 5;      // 4/5
constexpr int8_t   POWER    = 22;     // dBm al arrancar (el SX1262 del Heltec V3 llega a +22dBm)

// Prueba en mesa: con los equipos a menos de ~1 m, 22 dBm del Heltec llegan al E22 con unos 0 dBm
// y satura su LNA (el manual del E22 da +10 dBm como maximo absoluto a la entrada). Mandando "p"
// por el monitor serie se cambia la potencia: -9 -> 0 -> 10 -> 22 -> -9 ...
const int8_t POWER_STEPS[4] = {-9, 0, 10, 22};
int8_t power = POWER;
constexpr uint8_t  SYNCW    = 0x12;   // privado
constexpr uint16_t PREAMBLE = 8;

uint32_t rxCount = 0, echoCount = 0, echoFail = 0, crcBad = 0;

// ---- ESP-NOW (mismo protocolo que S3-OS: "S3NH" hola, "S3NP"/"S3NR" ping, "S3NM" mensaje) ----
const uint8_t EN_BCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
uint32_t enPings = 0, enMsgs = 0, tHello = 0;

void enAddPeer(const uint8_t* mac) {
  if (esp_now_is_peer_exist(mac)) return;
  esp_now_peer_info_t p = {};
  memcpy(p.peer_addr, mac, 6);
  p.channel = 0;
  p.ifidx = WIFI_IF_STA;
  esp_now_add_peer(&p);
}

// Se contesta directo desde el callback: el loop pasa hasta 2 s esperando LoRa
void enRecv(const esp_now_recv_info_t* info, const uint8_t* data, int len) {
  if (len < 4 || memcmp(data, "S3N", 3) != 0) return;
  const uint8_t* mac = info->src_addr;
  if (data[3] == 'P' && len <= 16) {
    uint8_t r[16];
    memcpy(r, data, len);
    r[3] = 'R';
    enAddPeer(mac);
    esp_now_send(mac, r, len);
    enPings++;
  } else if (data[3] == 'M') {
    uint8_t r[250];
    memcpy(r, "S3NMeco: ", 9);
    int n = min(len - 4, (int)sizeof(r) - 9);
    memcpy(r + 9, data + 4, n);
    enAddPeer(mac);
    esp_now_send(mac, r, 9 + n);
    enMsgs++;
    Serial.printf("ESP-NOW mensaje: %.*s\n", len - 4, (const char*)data + 4);
  }
}

void enSetup() {
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE);
  if (esp_now_init() != ESP_OK) { Serial.println("ESP-NOW no inicio"); return; }
  esp_now_register_recv_cb(enRecv);
  enAddPeer(EN_BCAST);
  Serial.printf("ESP-NOW listo en canal 1, MAC %s\n", WiFi.macAddress().c_str());
}

void enHello() {
  if (millis() - tHello < 2000) return;
  tHello = millis();
  const char msg[] = "S3NHHeltec";
  esp_now_send(EN_BCAST, (const uint8_t*)msg, sizeof(msg) - 1);
}

void setup() {
  Serial.begin(115200);
  delay(300);

  pinMode(PIN_VEXT, OUTPUT);
  digitalWrite(PIN_VEXT, LOW);     // enciende el riel Vext (OLED y perifericos), no afecta al LoRa pero no cuesta nada
  delay(100);

  SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI, PIN_NSS);

  // SX126x::begin(...) explicito: en RadioLib 7.7+ el begin(ConfigLoRa_t) de SX1262 tapa
  // al heredado de 3 parametros (misma razon que en el S3-OS) - si tu version es mas vieja
  // y esto da error, usa simplemente radio.begin(CR, SYNCW, PREAMBLE).
  // El Heltec V3 alimenta su TCXO por DIO3 a 1.8V (RadioLib usa 1.6V por defecto)
  radio.tcxoVoltage = RadioLibTCXOVoltage_t::Voltage1V8;
  int16_t st = radio.SX126x::begin(CR, SYNCW, PREAMBLE);
  if (st != RADIOLIB_ERR_NONE) {
    Serial.printf("SX1262 no respondio, codigo %d. Revisa que sea V3 (SX1262) y no V2 (SX1276).\n", st);
    while (true) delay(1000);
  }
  // RadioLib 8: frecuencia y ancho de banda en Hz enteros (antes MHz/kHz con decimales)
  if (radio.setFrequency((uint32_t)(FREQ_MHZ * 1000000.0f)) != RADIOLIB_ERR_NONE) Serial.println("ERROR: frecuencia invalida");
  if (radio.setBandwidth((uint32_t)(BW_KHZ * 1000.0f)) != RADIOLIB_ERR_NONE) Serial.println("ERROR: ancho de banda invalido"); 
  radio.setSpreadingFactor(SF);
  radio.setOutputPower(power);
  radio.setCRC(2);

  Serial.printf("Heltec listo: %.1fMHz SF%u BW%.0fkHz %+ddBm sync=0x%02X\n",
                FREQ_MHZ, SF, BW_KHZ, power, SYNCW);
  Serial.println("Esperando paquetes del S3-OS para hacer eco...");
  Serial.println("Comandos (con Enter): p = cambiar potencia | m <texto> = mensaje LoRa");
  enSetup();
}

// ---- Mensajeria LoRa (mismo protocolo que S3-OS > LoRa E22 > Mensajes) ----
//   "S3LM" + seq(2) + largo nombre + nombre + texto  -> se muestra y se contesta "S3LA" (ACK)
//   En el monitor serie: "m hola" manda un mensaje (3 intentos esperando ACK)
const char LM_NAME[] = "Heltec";
uint16_t lmSeq = 0;

size_t lmBuild(uint8_t* b, char type, uint16_t seq, const char* text) {
  memcpy(b, "S3L", 3);
  b[3] = type;
  memcpy(b + 4, &seq, 2);
  b[6] = sizeof(LM_NAME) - 1;
  memcpy(b + 7, LM_NAME, sizeof(LM_NAME) - 1);
  size_t n = 7 + sizeof(LM_NAME) - 1;
  if (text) { size_t tl = min(strlen(text), (size_t)200); memcpy(b + n, text, tl); n += tl; }
  return n;
}

// true si el paquete era de la mensajeria (ya atendido: no se hace eco)
bool lmHandle(const uint8_t* p, size_t len) {
  if (len < 7 || memcmp(p, "S3L", 3) != 0) return false;
  uint16_t seq;
  memcpy(&seq, p + 4, 2);
  uint8_t nl = p[6];
  if (p[3] == 'M' && 7 + nl <= len) {
    Serial.printf("[MENSAJE de %.*s] %.*s  (RSSI %.0f dBm)\n", nl, (const char*)p + 7,
                  (int)(len - 7 - nl), (const char*)p + 7 + nl, radio.getRSSI());
    uint8_t ack[32];
    radio.transmit(ack, lmBuild(ack, 'A', seq, nullptr));
  }
  return true;
}

void lmSend(const char* text) {
  uint8_t b[256];
  lmSeq++;
  size_t n = lmBuild(b, 'M', lmSeq, text);
  for (uint8_t t = 1; t <= 3; t++) {
    radio.transmit(b, n);
    uint32_t t0 = millis();
    while (millis() - t0 < 1500) {
      uint8_t r[64];
      if (radio.receive(r, 0, 300) == RADIOLIB_ERR_NONE) {
        size_t len = min(radio.getPacketLength(), (size_t)63);
        uint16_t seq;
        memcpy(&seq, r + 4, 2);
        if (len >= 7 && memcmp(r, "S3LA", 4) == 0 && seq == lmSeq) {
          Serial.printf("  -> entregado (intento %u, RSSI %.0f dBm)\n", t, radio.getRSSI());
          return;
        }
        lmHandle(r, len);
      }
    }
  }
  Serial.println("  -> sin confirmacion (3 intentos)");
}

// Comandos por el monitor serie (terminar con Enter): "p" cambia potencia, "m texto" manda mensaje
void serialCmd() {
  static char line[120];
  static uint8_t n = 0;
  while (Serial.available()) {
    char c = Serial.read();
    if (c != '\r' && c != '\n') { if (n < sizeof(line) - 1) line[n++] = c; continue; }
    line[n] = 0;
    n = 0;
    if (strcmp(line, "p") == 0) {
      uint8_t i = 0;
      while (i < 4 && POWER_STEPS[i] != power) i++;
      power = POWER_STEPS[(i + 1) % 4];
      radio.setOutputPower(power);
      Serial.printf("Potencia: %+d dBm\n", power);
    } else if (strncmp(line, "m ", 2) == 0 && line[2]) {
      Serial.printf("Enviando: %s\n", line + 2);
      lmSend(line + 2);
    } else if (line[0]) {
      Serial.println("Comandos: p (potencia) | m <texto> (mensaje LoRa)");
    }
  }
}

void loop() {
  enHello();
  serialCmd();
  uint8_t buf[256];
  int16_t st = radio.receive(buf, 0, 500);
  if (st == RADIOLIB_ERR_CRC_MISMATCH) {
    // La IDA (S3 -> Heltec) llego danada y el CRC lo detecto: no se hace eco (el S3 lo vera como perdido)
    crcBad++;
    Serial.printf("[CRC MAL #%lu] %u bytes  RSSI %.0fdBm  SNR %.1fdB  ferr %ldHz -> sin eco\n",
                  (unsigned long)crcBad, (unsigned)radio.getPacketLength(), radio.getRSSI(), radio.getSNR(),
                  (long)radio.getFrequencyError());
    return;
  }
  if (st == RADIOLIB_ERR_NONE) {
    size_t len = radio.getPacketLength();
    if (len > 255) len = 255;
    if (lmHandle(buf, len)) return;              // mensajeria: no se hace eco
    buf[len] = 0;
    rxCount++;
    // Si el S3 manda sin CRC, aqui puede llegar basura que igual se devuelve: el hex permite
    // compararlo con el "tx:" que imprime el S3 en el mismo numero de secuencia (#NNN)
    Serial.printf("[%lu] RX %u bytes  RSSI %.0fdBm  SNR %.1fdB  ferr %ldHz  \"%.60s\"\n",
                  (unsigned long)rxCount, (unsigned)len, radio.getRSSI(), radio.getSNR(),
                  (long)radio.getFrequencyError(), (char*)buf);
    Serial.print("    hex: ");
    for (size_t i = 0; i < len && i < 64; i++) Serial.printf("%02X", buf[i]);
    Serial.println();

    int16_t ts = radio.transmit(buf, len);
    if (ts == RADIOLIB_ERR_NONE) { echoCount++; Serial.println("  -> eco enviado"); }
    else { echoFail++; Serial.printf("  -> fallo el eco, codigo %d\n", ts); }
  }
}
