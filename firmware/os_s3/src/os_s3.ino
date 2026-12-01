/*
  ======================================================================
   S3-OS v0.3  -  interfaz base + WiFi + NTP + OTA + nRF24 (fase 3a)
   ESP32-S3-WROOM-1U-N16R8 (16 MB flash, 8 MB PSRAM octal)

   Arduino IDE (menu Herramientas):
     Board: ESP32S3 Dev Module | Flash Size: 16MB | PSRAM: OPI PSRAM
     Partition Scheme: "Default 16MB with spiffs (6.25MB APP/3.43MB SPIFFS)"
        (o deja el archivo partitions.csv junto a este .ino: el IDE lo usa solo)
     Primera vez: "Erase All Flash Before Sketch Upload" = Enabled
     Librerias: U8g2 y RF24 (autor TMRh20, instalar desde el Gestor de librerias);
     WiFi, HTTPClient y Update vienen con el core

   OTA: el equipo lee un manifest.json por HTTPS (menu Red > Servidor OTA):
     {"version":"0.2.1","url":"https://.../os_s3.bin","sha256":"<64 hex>","size":123456,"notes":"..."}
   Usa make_manifest.py para generarlo a partir del .bin exportado
   (Sketch > Export Compiled Binary).

   Comandos por el monitor serie (115200, "Nueva linea"):
     help | status | url <https://.../manifest.json> | wifi <ssid>|<clave>
  ======================================================================

  CONEXIONES IMPORTANTES (segun el esquematico)

  Programacion / arranque
    UART0:  TXD0 = GPIO43 -> RXD0 del CP2102 | RXD0 = GPIO44 <- TXD0 del CP2102
            (ambas lineas pasan por resistencias de 0 ohm)
    BOOT = GPIO0 | EN = pin EN (pull-up 10k R19 + 1uF C20)
    Despertar de deep sleep: ENTER (GPIO18). Solo los GPIO 0-21 son RTC.

  Puerto USB nativo (OTG)
    D- = GPIO19 | D+ = GPIO20 | CC1/CC2 con 5.1k a GND (modo dispositivo)
    CONTROL_USB_HOST = GPIO4 (load switch del VBUS_HOST)

  Botones (activos en LOW: pull-up 10k a 3.3V + 300R serie + 0.1uF)
    UP = GPIO17 | DOWN = GPIO38 | ENTER = GPIO18 | BACK = GPIO21

  Bus SPI compartido (OLED, NRF24 x2, E22)
    SCK = GPIO12 (via R43 22-33R) | MOSI = GPIO11 (via R44 22-33R) | MISO = GPIO13
    (los NRF24 llevan ademas 22-33R en serie en MISO: R46 y R47)

  OLED 2.42" SSD1309 128x64 (SPI de 4 hilos)
    CS = GPIO39 (red "ce_03") | DC = GPIO40 | RES = GPIO41

  NRF24L01 #1: CSN = GPIO6  | CE = GPIO7  | IRQ sin conectar | alimentacion: GPIO1
  NRF24L01 #2: CSN = GPIO14 | CE = GPIO10 | IRQ sin conectar | alimentacion: GPIO2
    (CSN con pull-up 10k, CE con pull-down 100k)

  E22-900M30S (SX1262, LoRa 30 dBm)
    NSS = GPIO15 | NRST = GPIO16 | DIO1 = GPIO3 | BUSY = GPIO42
    TXEN = GPIO47 | RXEN = GPIO48 | alimentacion: GPIO5

  I2C: SDA = GPIO8 | SCL = GPIO9

  Load switches AP22804 (pin EN, todos con pull-up 10k a 3.3V)
    GPIO1 = NRF24 #1 | GPIO2 = NRF24 #2 | GPIO4 = USB host | GPIO5 = E22
    En la placa se observo que enciende con EN = HIGH (ver tabla "items").

  Pines reservados / especiales
    GPIO35, 36, 37 = PSRAM octal (sin conectar) | GPIO45, 46 = strapping (sin conectar)
    GPIO0 = BOOT | GPIO3 = strapping JTAG (lo usa DIO1 del E22: no forzarlo al arrancar)

  nRF24 (fase 3a): Radio > nRF24 #1/#2 = canal 0-125, potencia MIN/LOW/HIGH/MAX, velocidad,
    Auto-ACK, CRC y direcciones por radio. Sin limites en el menu: la potencia es la que da el chip
    (con el modulo PA+LNA, MAX es el maximo del amplificador).

  RED (fase 2)
    WiFi en modo estacion (STA). Redes guardadas (hasta 5) en NVS (namespace "wifi").
    Hora: NTP (pool.ntp.org, time.google.com) con zona horaria elegible; se ve en la barra de estado.

  CONTROLES DEL MENU (4 botones)
    Categorias: UP = izquierda, DOWN = derecha, ENTER = entrar
    Lista:      UP/DOWN = mover, ENTER = ejecutar, BACK = volver
    Teclado:    UP/DOWN = mover tecla, ENTER = escribir, BACK = borrar, BACK 1 s = cancelar
  ======================================================================
*/

#include "os_s3.h"                  // includes, tipos y declaraciones comunes (ver el header)

#define OS_NAME     "S3-OS"
#define OS_VERSION  "0.9.0"          // debe coincidir con "version" del manifest.json cuando publiques esta compilacion

// (La pila de 16 KB y el hook de rollback estan en ota_hooks.cpp, en esta misma carpeta)

// ======================= Tipos =======================
// Todos los tipos (struct/enum) estan en os_s3.h, compartido con os_s3_ble.ino y os_s3_wifitools.ino.

// ======================= Pines =======================
constexpr uint8_t PIN_SCK = 12, PIN_MISO = 13, PIN_MOSI = 11;
constexpr uint8_t OLED_CS = 39, OLED_DC = 40, OLED_RES = 41;
constexpr uint8_t PIN_SDA = 8, PIN_SCL = 9;
constexpr uint8_t PIN_CSN_1 = 6, PIN_CSN_2 = 14, PIN_NSS_E22 = 15;
constexpr uint8_t PIN_CE_1 = 7, PIN_CE_2 = 10;
constexpr uint8_t PIN_E22_BUSY = 42;
constexpr uint8_t PIN_E22_NRST = 16, PIN_E22_DIO1 = 3, PIN_E22_RXEN = 48, PIN_E22_TXEN = 47;

U8G2_SSD1309_128X64_NONAME0_F_4W_HW_SPI u8g2(U8G2_R0, OLED_CS, OLED_DC, OLED_RES);

// ======================= Load switches =======================
// activeLow = false: el switch enciende con EN = HIGH (asi se comporta la placa).
// Si alguno enciende al reves, cambia su ultimo campo a true.
Item items[] = {
  {"NRF24L #1",   1, false, false},    // CONTROL_NRF24L_01
  {"NRF24L #2",   2, false, false},    // CONTROL_NRF24L_02
  {"USB Host",    4, false, false},    // CONTROL_USB_HOST
  {"E22-900M30S", 5, false, false},    // CONTROL_E22-900M30S
};
constexpr uint8_t N_ITEMS = sizeof(items) / sizeof(items[0]);

// Nivel del pin EN para encender (on = true) o apagar (on = false) el switch i
uint8_t swLevel(uint8_t i, bool on) {
  return (on != items[i].activeLow) ? HIGH : LOW;
}

// ======================= Botones =======================
constexpr uint32_t DEBOUNCE_MS = 30, LONG_MS = 1000, REPEAT_DELAY_MS = 400, REPEAT_MS = 90;
Button btn[N_BTN] = {{17}, {38}, {18}, {21}};   // UP, DOWN, ENTER, BACK

uint32_t lastActivity = 0;

void updateButton(Button &b) {
  b.evPress = b.evLong = b.evStep = false;
  bool raw = (digitalRead(b.pin) == LOW);
  uint32_t now = millis();
  if (raw != b.lastRaw) { b.lastRaw = raw; b.tRaw = now; }
  if (raw != b.state && now - b.tRaw >= DEBOUNCE_MS) {
    b.state = raw;
    if (raw) {
      b.tDown = now;
      b.tRepeat = now + REPEAT_DELAY_MS;
      b.longDone = false;
      b.evPress = true;
      b.evStep = true;
    }
  }
  if (b.state) {
    if (!b.longDone && now - b.tDown >= LONG_MS) { b.longDone = true; b.evLong = true; }
    if ((int32_t)(now - b.tRepeat) >= 0) { b.tRepeat = now + REPEAT_MS; b.evStep = true; }
  }
}

// Botones virtuales: la pantalla remota del portal web "aprieta" botones desde el navegador.
// Se guardan como bits y pollButtons() los entrega como si fueran pulsaciones reales.
std::atomic<uint8_t> vBtnPress{0}, vBtnLong{0};

void remoteButton(uint8_t k, bool longPress) {
  if (k >= N_BTN) return;
  if (longPress) vBtnLong |= (1 << k); else vBtnPress |= (1 << k);
}

void pollButtons() {
  for (uint8_t i = 0; i < N_BTN; i++) updateButton(btn[i]);
  uint8_t vp = vBtnPress.exchange(0), vl = vBtnLong.exchange(0);
  for (uint8_t i = 0; i < N_BTN; i++) {
    if (vp & (1 << i)) { btn[i].evPress = btn[i].evStep = true; }
    if (vl & (1 << i)) { btn[i].evPress = btn[i].evLong = true; }
    if (btn[i].evPress) lastActivity = millis();
  }
}

void waitRelease(uint8_t pin, uint32_t timeoutMs) {
  uint32_t t0 = millis();
  while (digitalRead(pin) == LOW && millis() - t0 < timeoutMs) delay(10);
}

// ======================= Configuracion (persistente) =======================
// Zonas horarias (cadena POSIX). Chile: UTC-4 en invierno, UTC-3 en verano; el cambio es
// el primer sabado de septiembre y el primer sabado de abril, a las 24:00.
// (Magallanes y la Isla de Pascua tienen otras reglas; si las necesitas agrega una fila.)
const TzPreset TZS[] = {
  {"Chile",  "<-04>4<-03>,M9.1.6/24,M4.1.6/24"},
  {"UTC",    "UTC0"},
  {"Arg",    "<-03>3"},
  {"Peru",   "<-05>5"},
  {"Mex",    "CST6"},
  {"Espana", "CET-1CEST,M3.5.0,M10.5.0/3"},
};
constexpr uint8_t N_TZ = sizeof(TZS) / sizeof(TZS[0]);

constexpr Config DEFAULT_CFG = {2, 0, false, 0, true, PWR_NORMAL};
Config cfg = DEFAULT_CFG;
char devName[17] = OS_NAME;
char otaUrl[128] = "";                 // URL del manifest.json (se edita en Red > Servidor OTA)

// Certificado RAIZ (PEM) de tu servidor OTA. Si esta vacio, HTTPS NO se valida y solo queda el SHA-256.
// Para obtenerlo: openssl s_client -showcerts -connect host:443 </dev/null   (copia el ultimo certificado)
// Formato: una linea de texto entre comillas por cada linea del PEM, terminada en \n
const char OTA_ROOT_CA[] = "";

const uint8_t  BRIGHT_LVL[5]     = {20, 70, 130, 190, 255};
const uint32_t AUTO_SLEEP_MS[4]  = {0, 30000, 60000, 300000};
const char*    AUTO_SLEEP_LBL[4] = {"Nunca", "30 s", "1 min", "5 min"};
Preferences prefs;

void loadCfg() {
  prefs.begin("cfg", false);
  cfg.bright    = prefs.getUChar("br", DEFAULT_CFG.bright);
  cfg.autoSleep = prefs.getUChar("as", DEFAULT_CFG.autoSleep);
  cfg.flip      = prefs.getBool("fl", DEFAULT_CFG.flip);
  cfg.tz        = prefs.getUChar("tz", DEFAULT_CFG.tz);
  cfg.wifiAuto  = prefs.getBool("wa", DEFAULT_CFG.wifiAuto);
  cfg.power     = prefs.getUChar("pw", DEFAULT_CFG.power);
  String nm     = prefs.getString("nm", OS_NAME);
  String ou     = prefs.getString("ou", "");
  prefs.end();
  if (cfg.bright > 4) cfg.bright = DEFAULT_CFG.bright;
  if (cfg.autoSleep > 3) cfg.autoSleep = DEFAULT_CFG.autoSleep;
  if (cfg.tz >= N_TZ) cfg.tz = DEFAULT_CFG.tz;
  strncpy(otaUrl, ou.c_str(), sizeof(otaUrl) - 1);
  otaUrl[sizeof(otaUrl) - 1] = 0;
  strncpy(devName, nm.c_str(), sizeof(devName) - 1);
  devName[sizeof(devName) - 1] = 0;
  if (devName[0] == 0) strcpy(devName, OS_NAME);
}

void saveCfg() {
  prefs.begin("cfg", false);
  prefs.putUChar("br", cfg.bright);
  prefs.putUChar("as", cfg.autoSleep);
  prefs.putBool("fl", cfg.flip);
  prefs.putString("nm", devName);
  prefs.putUChar("tz", cfg.tz);
  prefs.putBool("wa", cfg.wifiAuto);
  prefs.putUChar("pw", cfg.power);
  prefs.putString("ou", otaUrl);
  prefs.end();
}

void applyTz() {
  setenv("TZ", TZS[cfg.tz].posix, 1);
  tzset();
}

void applyCfg() {
  u8g2.setContrast(BRIGHT_LVL[cfg.bright]);
  u8g2.setFlipMode(cfg.flip ? 1 : 0);
  applyTz();
}

// Hay hora valida (despues de sincronizar con NTP el reloj queda corriendo aunque se apague el WiFi)
bool timeValid() { return time(nullptr) > 1700000000L; }

// ======================= Estado de la interfaz =======================
Screen   screen = SCR_HOME;
Focus    focus = FOCUS_CAT;
uint8_t  cat = 0;
uint8_t  listSel[8] = {0};
bool     needRedraw = true;
uint32_t tInfo = 0, tStatus = 0;
bool     nrfReady[2] = {false, false};        // radio nRF24 k ya inicializado con RF24::begin() desde que se encendio su switch
uint8_t  lastMask = 0xFF;
int      statusTemp = 0;

// ======================= Widgets =======================
// Barra de estado: titulo a la izquierda, temperatura (opcional) y estado de los 4 switches a la derecha
void drawStatusBar(const char* title, bool showTemp) {
  u8g2.drawBox(0, 0, 128, 11);                       // barra superior solida (estilo "header" invertido)
  u8g2.setDrawColor(0);
  u8g2.setFont(u8g2_font_6x10_tr);
  if (!showTemp) u8g2.drawStr(2, 8, title);
  if (showTemp) {                                    // hora si esta sincronizada, si no la temperatura
    char t[8];
    int tx;
    if (timeValid()) {
      struct tm tmv;
      time_t nowT = time(nullptr);
      localtime_r(&nowT, &tmv);
      snprintf(t, sizeof t, "%02d:%02d", tmv.tm_hour, tmv.tm_min);
      u8g2.setFont(u8g2_font_5x7_tr);
      tx = 96 - u8g2.getStrWidth(t);
      u8g2.drawStr(tx, 8, t);
      u8g2.setFont(u8g2_font_6x10_tr);
    } else {
      snprintf(t, sizeof t, "%dC", statusTemp);
      tx = 96 - u8g2.getStrWidth(t);
      u8g2.drawStr(tx, 8, t);
    }
    // indicadores a la izquierda de la hora: WiFi (barras segun RSSI) y "M" si MQTT esta conectado
    if (WiFi.status() == WL_CONNECTED) {
      int r = WiFi.RSSI();
      uint8_t lv = r > -60 ? 3 : r > -72 ? 2 : 1;
      int x = tx - 10;
      for (uint8_t i = 0; i < 3; i++) {
        int h = 2 + i * 2;
        if (i < lv) u8g2.drawBox(x + i * 3, 8 - h, 2, h); else u8g2.drawPixel(x + i * 3, 7);
      }
      if (mqttConnected()) { u8g2.setFont(u8g2_font_4x6_tr); u8g2.drawStr(x - 6, 8, "M"); u8g2.setFont(u8g2_font_6x10_tr); }
      tx = x - (mqttConnected() ? 6 : 0);
    }
    u8g2.setFont(u8g2_font_4x6_tr);
    if (portalActive()) { tx -= 6; u8g2.drawStr(tx, 8, "P"); }   // portal web encendido
    uint8_t unread = notifyUnread();
    if (unread) {                                    // sobre + cantidad de mensajes sin leer
      char nb[4];
      snprintf(nb, sizeof nb, "%u", unread > 9 ? 9 : unread);
      tx -= 14;
      u8g2.drawFrame(tx, 2, 8, 6);
      u8g2.drawLine(tx, 2, tx + 3, 5);
      u8g2.drawLine(tx + 7, 2, tx + 4, 5);
      u8g2.drawStr(tx + 10, 8, nb);
    }
    u8g2.setFont(u8g2_font_6x10_tr);
    u8g2.setClipWindow(0, 0, tx - 2, 11);           // el titulo se corta antes de los indicadores
    u8g2.drawStr(2, 8, title);
    u8g2.setMaxClipWindow();
  }
  for (uint8_t i = 0; i < N_ITEMS; i++) {             // un punto por switch: relleno = encendido
    int x = 104 + i * 6, y = 5;
    if (items[i].on) u8g2.drawDisc(x, y, 2); else u8g2.drawCircle(x, y, 2);
  }
  u8g2.setDrawColor(1);
  u8g2.drawHLine(0, 11, 128);
}

// Barra de progreso (pct de 0 a 100)
void drawProgress(int x, int y, int w, int h, uint8_t pct) {
  if (pct > 100) pct = 100;
  u8g2.drawFrame(x, y, w, h);
  int fill = (w - 4) * pct / 100;
  if (fill > 0) u8g2.drawBox(x + 2, y + 2, fill, h - 4);
}

// Cuadro de dialogo centrado, dibujado sobre lo que haya en pantalla (textos de hasta 19 caracteres)
void drawDialog(const char* l1, const char* l2, const char* foot) {
  u8g2.setDrawColor(0);
  u8g2.drawBox(4, 13, 120, 40);
  u8g2.setDrawColor(1);
  u8g2.drawFrame(4, 13, 120, 40);
  u8g2.setFont(u8g2_font_6x10_tr);
  u8g2.drawStr(8, 26, l1);
  u8g2.drawStr(8, 37, l2);
  u8g2.drawStr(8, 48, foot);
  u8g2.sendBuffer();
}

// Aviso: se cierra con ENTER o BACK (o por tiempo si ms > 0)
void popup(const char* l1, const char* l2, uint32_t ms) {
  drawDialog(l1, l2, "ENTER: ok");
  uint32_t t0 = millis();
  while (true) {
    pollButtons();
    if (btn[B_ENTER].evPress || btn[B_BACK].evPress) break;
    if (ms && millis() - t0 > ms) break;
    delay(5);
  }
  needRedraw = true;
}

// Confirmacion: ENTER = true, BACK = false
bool confirm(const char* l1, const char* l2) {
  drawDialog(l1, l2, "ENTER=Si  BACK=No");
  while (true) {
    pollButtons();
    if (btn[B_ENTER].evPress) { needRedraw = true; return true; }
    if (btn[B_BACK].evPress)  { needRedraw = true; return false; }
    delay(5);
  }
}

// ---- Pantalla de inicio de un modo: leyenda de botones mientras arranca ----
// keys: textos "TECLA|que hace" (hasta 4). La tecla sale en un recuadro invertido.
// Se muestra al menos minMs mientras el modo inicializa de fondo (escaneos asincronos, etc.).
// ENTER la salta; BACK cancela y devuelve false (el modo no debe seguir).
void drawModeIntro(const char* title, const char* const* keys, uint8_t n, uint8_t pct, const char* status) {
  u8g2.clearBuffer();
  drawStatusBar(title, false);
  u8g2.setFont(u8g2_font_5x7_tr);
  for (uint8_t i = 0; i < n && i < 4; i++) {
    const char* sep = strchr(keys[i], '|');
    char k[10];
    size_t kl = sep ? min((size_t)(sep - keys[i]), sizeof(k) - 1) : 0;
    memcpy(k, keys[i], kl);
    k[kl] = 0;
    int y = 21 + i * 8;
    u8g2.drawRBox(1, y - 7, 32, 8, 1);
    u8g2.setDrawColor(0);
    u8g2.drawStr(1 + (32 - u8g2.getStrWidth(k)) / 2, y - 1, k);
    u8g2.setDrawColor(1);
    u8g2.drawStr(37, y - 1, sep ? sep + 1 : keys[i]);
  }
  drawProgress(1, 53, 126, 4, pct);
  uint8_t nd = (millis() / 300) % 4;
  char s[28];
  snprintf(s, sizeof s, "%s%.*s", status, nd, "...");
  u8g2.drawStr(1, 64, s);
  u8g2.sendBuffer();
}

bool modeIntro(const char* title, const char* const* keys, uint8_t n, uint32_t minMs, const char* status) {
  uint32_t t0 = millis();
  while (millis() - t0 < minMs) {
    pollButtons();
    if (btn[B_BACK].evPress)  { needRedraw = true; return false; }
    if (btn[B_ENTER].evPress) break;
    drawModeIntro(title, keys, n, (uint8_t)((millis() - t0) * 100 / minMs), status);
    delay(30);
  }
  waitRelease(btn[B_ENTER].pin, 1000);         // que el ENTER que la salto no llegue al modo
  pollButtons();
  return true;
}

// ---- Teclado en pantalla ----
const char* const KB_SETS[3]    = {"abcdefghijklmnopqrstuvwxyz0123456789 ",
                                   "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 ",
                                   ".,:;!?-_/\\@#$%&*()+=<>[]{}'~^|`"};
const char* const KB_SET_LBL[3] = {"ab", "AB", "#+"};

void drawKeyboard(const char* title, const char* text, uint8_t maxLen, uint8_t set, uint8_t idx) {
  uint8_t nChars = strlen(KB_SETS[set]);
  uint8_t nKeys = nChars + 3;                       // + tecla de juego, borrar y OK
  u8g2.clearBuffer();
  u8g2.setFont(u8g2_font_6x10_tr);
  u8g2.drawStr(2, 8, title);
  char cnt[8];
  snprintf(cnt, sizeof cnt, "%u/%u", (unsigned)strlen(text), (unsigned)maxLen);
  u8g2.drawStr(126 - u8g2.getStrWidth(cnt), 8, cnt);

  u8g2.drawFrame(0, 11, 128, 12);
  uint8_t len = strlen(text);
  const char* shown = (len > 19) ? text + (len - 19) : text;
  char line[24];
  snprintf(line, sizeof line, "%s_", shown);
  u8g2.drawStr(3, 20, line);

  for (uint8_t i = 0; i < nKeys; i++) {
    int x = 4 + (i % 10) * 12;
    int y = 33 + (i / 10) * 10;
    char one[2] = {0, 0};
    const char* lbl = one;
    if (i < nChars) {
      char c = KB_SETS[set][i];
      if (c == ' ') lbl = "sp"; else one[0] = c;
    } else if (i == nChars)     lbl = KB_SET_LBL[(set + 1) % 3];
    else if (i == nChars + 1)   lbl = "<-";
    else                        lbl = "OK";
    int w = u8g2.getStrWidth(lbl);
    if (i == idx) { u8g2.drawRBox(x, y - 9, 12, 10, 2); u8g2.setDrawColor(0); }
    u8g2.drawStr(x + (12 - w) / 2, y, lbl);
    u8g2.setDrawColor(1);
  }
  u8g2.sendBuffer();
}

// Pide un texto (maxLen <= 96; buf debe tener maxLen + 1 bytes). true = aceptado con OK, false = cancelado (BACK 1 s)
bool textInput(const char* title, char* buf, uint8_t maxLen) {
  if (maxLen > 96) maxLen = 96;
  char tmp[97];
  strncpy(tmp, buf, maxLen);
  tmp[maxLen] = 0;
  uint8_t len = strlen(tmp);
  uint8_t set = 0, idx = 0;
  bool redraw = true;

  while (true) {
    pollButtons();
    uint8_t nChars = strlen(KB_SETS[set]);
    uint8_t nKeys = nChars + 3;
    if (btn[B_UP].evStep)   { idx = (idx + nKeys - 1) % nKeys; redraw = true; }
    if (btn[B_DOWN].evStep) { idx = (idx + 1) % nKeys;         redraw = true; }
    if (btn[B_ENTER].evPress) {
      if (idx < nChars) {
        if (len < maxLen) { tmp[len++] = KB_SETS[set][idx]; tmp[len] = 0; }
      } else if (idx == nChars) {                    // cambiar de juego (minusculas, mayusculas, simbolos)
        set = (set + 1) % 3;
        idx = strlen(KB_SETS[set]);                  // queda sobre la misma tecla de cambio
      } else if (idx == nChars + 1) {                // borrar
        if (len) tmp[--len] = 0;
      } else {                                       // OK
        strncpy(buf, tmp, maxLen);
        buf[maxLen] = 0;
        needRedraw = true;
        return true;
      }
      redraw = true;
    }
    if (btn[B_BACK].evPress) { if (len) tmp[--len] = 0; redraw = true; }
    if (btn[B_BACK].evLong)  { needRedraw = true; return false; }
    if (redraw) { drawKeyboard(title, tmp, maxLen, set, idx); redraw = false; }
    delay(5);
  }
}

// ======================= Acciones =======================
void setSwitch(uint8_t i, bool on) {
  if (items[i].on == on) return;
  items[i].on = on;
  if (!on && i < 2) nrfReady[i] = false;
  digitalWrite(items[i].pin, swLevel(i, on));
  logEvent("Switch %s -> %s", items[i].name, on ? "ON" : "OFF");
  char tp[8], pl[4];
  snprintf(tp, sizeof tp, "sw/%u", i + 1);
  strcpy(pl, on ? "ON" : "OFF");
  mqttPublishEvent(tp, pl);                    // si MQTT esta conectado, avisa el cambio
}

// ---- Escaner I2C ----
uint8_t i2cFound[16];
uint8_t i2cCount = 0;

void i2cScan() {
  i2cCount = 0;
  Wire.begin(PIN_SDA, PIN_SCL, 100000);
  for (uint8_t a = 0x08; a < 0x78 && i2cCount < 16; a++) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) i2cFound[i2cCount++] = a;
  }
  Wire.end();
}

// ---- NRF24L: lectura de registros por SPI ----
char nrfMsg[2][24] = {"", ""};

uint8_t nrfReadReg(uint8_t csn, uint8_t reg) {
  SPI.beginTransaction(SPISettings(1000000, MSBFIRST, SPI_MODE0));
  digitalWrite(csn, LOW);
  SPI.transfer(reg & 0x1F);           // comando R_REGISTER
  uint8_t v = SPI.transfer(0xFF);
  digitalWrite(csn, HIGH);
  SPI.endTransaction();
  return v;
}

bool nrfAwOk(uint8_t v) { return v >= 1 && v <= 3; }

void nrfTest() {
  const uint8_t csn[2] = {PIN_CSN_1, PIN_CSN_2};
  for (uint8_t k = 0; k < 2; k++) {
    if (!items[k].on) {
      strcpy(nrfMsg[k], "Switch OFF");
      continue;
    }
    uint8_t own   = nrfReadReg(csn[k], 0x03);       // CSN que se supone del modulo
    uint8_t other = nrfReadReg(csn[1 - k], 0x03);   // el otro CSN, por si estan cruzados
    if (nrfAwOk(own))        snprintf(nrfMsg[k], sizeof(nrfMsg[k]), "OK CSN=G%u (0x%02X)", csn[k], own);
    else if (nrfAwOk(other)) snprintf(nrfMsg[k], sizeof(nrfMsg[k]), "Solo G%u responde", csn[1 - k]);
    else                     snprintf(nrfMsg[k], sizeof(nrfMsg[k]), "Nada G%u=%02X G%u=%02X", csn[k], own, csn[1 - k], other);
  }
}

// ---- Diagnostico SPI: OLED, NRF24L x2 y E22-900M30S (pantalla + monitor serie) ----
char spiMsg[4][24] = {"", "", "", ""};

// SX1262 (E22): comando GetStatus (0xC0). Espera BUSY en bajo antes de hablarle.
bool e22Status(uint8_t &a, uint8_t &b) {
  uint32_t t0 = millis();
  while (digitalRead(PIN_E22_BUSY) && millis() - t0 < 50) delay(1);
  if (digitalRead(PIN_E22_BUSY)) return false;            // BUSY atascado en alto
  SPI.beginTransaction(SPISettings(1000000, MSBFIRST, SPI_MODE0));
  digitalWrite(PIN_NSS_E22, LOW);
  SPI.transfer(0xC0);
  a = SPI.transfer(0x00);
  b = SPI.transfer(0x00);
  digitalWrite(PIN_NSS_E22, HIGH);
  SPI.endTransaction();
  return true;
}

bool e22StatusOk(uint8_t st) {
  uint8_t mode = (st >> 4) & 7;                           // 2=STBY_RC ... 6=TX
  return st != 0xFF && mode >= 2 && mode <= 6;
}

void spiDiag() {
  Serial.println();
  Serial.println("=== DIAGNOSTICO SPI ===");
  Serial.printf("Bus: SCK=%u MISO=%u MOSI=%u\n", PIN_SCK, PIN_MISO, PIN_MOSI);

  // OLED: solo escritura. Si la pantalla se ve, el bus y el OLED funcionan.
  snprintf(spiMsg[0], sizeof spiMsg[0], "OLED: OK (CS G%u)", OLED_CS);
  Serial.printf("OLED SSD1309 CS=%u DC=%u RES=%u: solo escritura, pantalla activa -> OK\n", OLED_CS, OLED_DC, OLED_RES);

  const uint8_t csn[2] = {PIN_CSN_1, PIN_CSN_2};
  const uint8_t ce[2]  = {PIN_CE_1, PIN_CE_2};
  for (uint8_t k = 0; k < 2; k++) {
    char* msg = spiMsg[1 + k];
    if (!items[k].on) {
      snprintf(msg, 24, "NRF%u: switch OFF", k + 1);
      Serial.printf("NRF24L #%u CSN=%u CE=%u: switch OFF, no se prueba\n", k + 1, csn[k], ce[k]);
      continue;
    }
    uint8_t conf = nrfReadReg(csn[k], 0x00);
    uint8_t aw   = nrfReadReg(csn[k], 0x03);
    uint8_t ch   = nrfReadReg(csn[k], 0x05);
    uint8_t st   = nrfReadReg(csn[k], 0x07);
    bool ok = nrfAwOk(aw);
    if (ok) snprintf(msg, 24, "NRF%u: OK AW=%02X", k + 1, aw);
    else    snprintf(msg, 24, "NRF%u: FALLA AW=%02X", k + 1, aw);
    Serial.printf("NRF24L #%u CSN=%u CE=%u: CONFIG=0x%02X SETUP_AW=0x%02X RF_CH=0x%02X STATUS=0x%02X -> %s\n",
                  k + 1, csn[k], ce[k], conf, aw, ch, st, ok ? "OK" : "FALLA");
    if (!ok) Serial.println("  Pista: 0xFF = MISO flotando o sin alimentacion; 0x00 = MISO a GND o sin alimentacion");
  }

  char* msg = spiMsg[3];
  if (!items[3].on) {
    strcpy(msg, "E22: switch OFF");
    Serial.println("E22-900M30S: switch OFF, no se prueba");
  } else {
    uint8_t a = 0, b = 0;
    if (!e22Status(a, b)) {
      strcpy(msg, "E22: BUSY atascado");
      Serial.printf("E22-900M30S NSS=%u BUSY=%u: BUSY queda en alto -> FALLA\n", PIN_NSS_E22, PIN_E22_BUSY);
    } else if (e22StatusOk(a) || e22StatusOk(b)) {
      snprintf(msg, 24, "E22: OK ST=%02X", e22StatusOk(a) ? a : b);
      Serial.printf("E22-900M30S NSS=%u BUSY=%u: GetStatus=0x%02X 0x%02X -> OK\n", PIN_NSS_E22, PIN_E22_BUSY, a, b);
    } else {
      snprintf(msg, 24, "E22: FALLA %02X %02X", a, b);
      Serial.printf("E22-900M30S NSS=%u BUSY=%u: GetStatus=0x%02X 0x%02X -> FALLA\n", PIN_NSS_E22, PIN_E22_BUSY, a, b);
    }
  }
  Serial.println("=======================");
}

const char* resetReason() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON:   return "Encendido";
    case ESP_RST_SW:        return "Software";
    case ESP_RST_PANIC:     return "Panic";
    case ESP_RST_DEEPSLEEP: return "Deep sleep";
    case ESP_RST_BROWNOUT:  return "BROWNOUT";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:       return "Watchdog";
    default:                return "Otro";
  }
}

// ======================= Fase 2: selector de lista (modal) =======================
// Muestra hasta 5 filas con scroll. Devuelve el indice elegido (ENTER) o -1 (BACK).
// Las etiquetas son de hasta 27 caracteres; en pantalla caben 21.
int pickMenu(const char* title, char (*labels)[28], uint8_t n, uint8_t sel) {
  if (n == 0) return -1;
  if (sel >= n) sel = 0;
  bool redraw = true;
  while (true) {
    pollButtons();
    if (btn[B_UP].evStep)     { sel = (sel + n - 1) % n; redraw = true; }
    if (btn[B_DOWN].evStep)   { sel = (sel + 1) % n;     redraw = true; }
    if (btn[B_ENTER].evPress) { needRedraw = true; return sel; }
    if (btn[B_BACK].evPress)  { needRedraw = true; return -1; }
    if (redraw) {
      redraw = false;
      u8g2.clearBuffer();
      drawStatusBar(title, false);
      // posicion "3/8" en la barra superior (si entra al lado del titulo)
      {
        char pos[8];
        snprintf(pos, sizeof pos, "%u/%u", sel + 1, n);
        u8g2.setFont(u8g2_font_6x10_tr);
        int tw = u8g2.getStrWidth(title);
        u8g2.setFont(u8g2_font_4x6_tr);
        int pw = u8g2.getStrWidth(pos);
        if (2 + tw + 4 < 99 - pw) { u8g2.setDrawColor(0); u8g2.drawStr(99 - pw, 8, pos); u8g2.setDrawColor(1); }
      }
      u8g2.setFont(u8g2_font_6x10_tr);
      uint8_t top = (sel >= 5) ? sel - 4 : 0;
      bool scroll = n > 5;
      for (uint8_t r = 0; r < 5 && top + r < n; r++) {
        uint8_t i = top + r;
        int y = 13 + r * 10;
        if (i == sel) { u8g2.drawRBox(0, y, scroll ? 124 : 128, 10, 2); u8g2.setDrawColor(0); }
        u8g2.drawStr(2, y + 8, labels[i]);
        u8g2.setDrawColor(1);
      }
      if (scroll) {
        u8g2.drawVLine(127, 13, 50);
        int h = 50 * 5 / n;
        if (h < 5) h = 5;
        int y = 13 + (50 - h) * sel / (n - 1);
        u8g2.drawBox(125, y, 3, h);
      }
      u8g2.sendBuffer();
    }
    delay(5);
  }
}

// ======================= Fase 2: WiFi =======================
SavedNet saved[5];
uint8_t  savedCount = 0;
ScanNet  scanList[16];
uint8_t  scanCount = 0;
char     wifiErr[24] = "";
bool     ntpOn = false;
bool     wifiUserOff = false;                 // el usuario desconecto a mano: no reconectar solo
uint8_t  autoState = 0;                       // 0 espera, 1 escaneando, 2 conectando
uint32_t autoT = 0;

void savedLoad() {
  prefs.begin("wifi", true);
  savedCount = prefs.getUChar("n", 0);
  if (savedCount > 5) savedCount = 0;
  for (uint8_t i = 0; i < savedCount; i++) {
    char k[4];
    snprintf(k, sizeof k, "s%u", i);
    String a = prefs.getString(k, "");
    snprintf(k, sizeof k, "p%u", i);
    String b = prefs.getString(k, "");
    strncpy(saved[i].ssid, a.c_str(), sizeof(saved[i].ssid) - 1);
    saved[i].ssid[sizeof(saved[i].ssid) - 1] = 0;
    strncpy(saved[i].pass, b.c_str(), sizeof(saved[i].pass) - 1);
    saved[i].pass[sizeof(saved[i].pass) - 1] = 0;
  }
  prefs.end();
}

void savedSave() {
  prefs.begin("wifi", false);
  prefs.putUChar("n", savedCount);
  for (uint8_t i = 0; i < savedCount; i++) {
    char k[4];
    snprintf(k, sizeof k, "s%u", i);
    prefs.putString(k, saved[i].ssid);
    snprintf(k, sizeof k, "p%u", i);
    prefs.putString(k, saved[i].pass);
  }
  prefs.end();
}

int savedFind(const char* ssid) {
  for (uint8_t i = 0; i < savedCount; i++) if (strcmp(saved[i].ssid, ssid) == 0) return i;
  return -1;
}

void savedAdd(const char* ssid, const char* pass) {
  int i = savedFind(ssid);
  if (i < 0) {
    if (savedCount == 5) {                         // lleno: se descarta la mas antigua
      for (uint8_t k = 1; k < 5; k++) saved[k - 1] = saved[k];
      savedCount = 4;
    }
    i = savedCount++;
    strncpy(saved[i].ssid, ssid, sizeof(saved[i].ssid) - 1);
    saved[i].ssid[sizeof(saved[i].ssid) - 1] = 0;
  }
  strncpy(saved[i].pass, pass, sizeof(saved[i].pass) - 1);
  saved[i].pass[sizeof(saved[i].pass) - 1] = 0;
  savedSave();
}

void savedDel(uint8_t i) {
  if (i >= savedCount) return;
  for (uint8_t k = i + 1; k < savedCount; k++) saved[k - 1] = saved[k];
  savedCount--;
  savedSave();
}

// ---- NTP ----
void ntpStart() {
  applyTz();
  configTzTime(TZS[cfg.tz].posix, "pool.ntp.org", "time.google.com", "time.cloudflare.com");
  ntpOn = true;
  Serial.println("NTP iniciado");
  applyPowerWifi();                            // perfil de energia: ahorro del modem segun el perfil
}

void autoAbort() {
  if (autoState == 1) WiFi.scanDelete();
  autoState = 0;
  autoT = millis();
}

// Conexion modal con barra de espera. BACK cancela. true = conectado.
bool wifiConnect(const char* ssid, const char* pass) {
  autoAbort();
  wifiUserOff = false;
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.disconnect(false);
  delay(100);
  if (pass[0]) WiFi.begin(ssid, pass); else WiFi.begin(ssid);

  const uint32_t TIMEOUT = 20000;
  uint32_t t0 = millis(), tDraw = 0;
  wifiErr[0] = 0;
  while (true) {
    pollButtons();
    wl_status_t st = WiFi.status();
    uint32_t el = millis() - t0;
    if (st == WL_CONNECTED) { wifiErr[0] = 0; break; }
    if (el > 4000 && st == WL_NO_SSID_AVAIL)  { strcpy(wifiErr, "Red no encontrada"); break; }
    if (el > 4000 && st == WL_CONNECT_FAILED) { strcpy(wifiErr, "Clave incorrecta?"); break; }
    if (el > TIMEOUT)                         { strcpy(wifiErr, "Tiempo agotado"); break; }
    if (btn[B_BACK].evPress)                  { strcpy(wifiErr, "Cancelado"); break; }
    if (millis() - tDraw > 100) {
      tDraw = millis();
      u8g2.clearBuffer();
      drawStatusBar("WIFI", false);
      u8g2.setFont(u8g2_font_6x10_tr);
      char b[24];
      u8g2.drawStr(2, 25, "Conectando a:");
      snprintf(b, sizeof b, "%.21s", ssid);
      u8g2.drawStr(2, 36, b);
      drawProgress(4, 42, 120, 10, (uint8_t)(el * 100 / TIMEOUT));
      u8g2.drawStr(2, 62, "BACK: cancelar");
      u8g2.sendBuffer();
    }
    delay(5);
  }
  needRedraw = true;
  if (wifiErr[0]) {
    WiFi.disconnect(false);
    Serial.printf("WiFi '%s': %s\n", ssid, wifiErr);
    return false;
  }
  Serial.printf("WiFi '%s' conectado, IP %s\n", ssid, WiFi.localIP().toString().c_str());
  ntpStart();
  return true;
}

// Conectar a una red: usa la clave guardada o la pide con el teclado; guarda la red si conecta
void wifiJoin(const char* ssid, bool needPass) {
  char pass[64] = "";
  int si = savedFind(ssid);
  if (si >= 0) {
    strcpy(pass, saved[si].pass);
  } else if (needPass) {
    if (!textInput("Clave de la red", pass, 63)) return;
  }
  while (true) {
    if (wifiConnect(ssid, pass)) {
      savedAdd(ssid, pass);
      popup("Conectado", WiFi.localIP().toString().c_str(), 2500);
      return;
    }
    popup("No conecto", wifiErr, 0);
    if (!needPass) return;
    if (!confirm("Reintentar?", "Con otra clave")) return;
    if (!textInput("Clave de la red", pass, 63)) return;
  }
}

void wifiScan() {
  autoAbort();
  drawDialog("Buscando redes...", "Unos segundos", "");
  WiFi.mode(WIFI_STA);
  int n = WiFi.scanNetworks(false, false);
  scanCount = 0;
  for (int i = 0; i < n; i++) {
    String name = WiFi.SSID(i);
    if (name.length() == 0 || name.length() > 32) continue;
    int dup = -1;
    for (uint8_t k = 0; k < scanCount; k++) if (name == scanList[k].ssid) { dup = k; break; }
    if (dup >= 0) {                                         // misma red en varios APs: queda la mas fuerte
      if (WiFi.RSSI(i) > scanList[dup].rssi) { scanList[dup].rssi = WiFi.RSSI(i); scanList[dup].ch = WiFi.channel(i); }
      continue;
    }
    if (scanCount >= 16) break;
    ScanNet &r = scanList[scanCount++];
    strncpy(r.ssid, name.c_str(), sizeof(r.ssid) - 1);
    r.ssid[sizeof(r.ssid) - 1] = 0;
    r.rssi = WiFi.RSSI(i);
    r.auth = WiFi.encryptionType(i);
    r.ch   = WiFi.channel(i);
  }
  WiFi.scanDelete();
  for (uint8_t i = 1; i < scanCount; i++) {                 // orden por senal (mas fuerte primero)
    ScanNet t = scanList[i];
    int k = i - 1;
    while (k >= 0 && scanList[k].rssi < t.rssi) { scanList[k + 1] = scanList[k]; k--; }
    scanList[k + 1] = t;
  }
  Serial.printf("Escaneo WiFi: %u redes\n", scanCount);
  for (uint8_t i = 0; i < scanCount; i++)
    Serial.printf("  %-32s %4d dBm  ch%u  %s\n", scanList[i].ssid, scanList[i].rssi, scanList[i].ch,
                  scanList[i].auth == WIFI_AUTH_OPEN ? "abierta" : "cerrada");
}

void wifiScanMenu() {
  wifiScan();
  if (scanCount == 0) { popup("Sin redes", "Nada a la vista", 0); return; }
  static char labels[16][28];
  for (uint8_t i = 0; i < scanCount; i++)
    snprintf(labels[i], sizeof labels[i], "%-13.13s %c%d", scanList[i].ssid,
             scanList[i].auth == WIFI_AUTH_OPEN ? ' ' : '*', scanList[i].rssi);
  uint8_t sel = 0;
  while (true) {
    int r = pickMenu("REDES WIFI", labels, scanCount, sel);
    if (r < 0) return;
    sel = r;
    wifiJoin(scanList[r].ssid, scanList[r].auth != WIFI_AUTH_OPEN);
  }
}

void wifiSavedMenu() {
  static char labels[5][28];
  static char acts[3][28] = {"Conectar", "Cambiar clave", "Olvidar"};
  while (true) {
    if (savedCount == 0) { popup("Sin redes", "guardadas", 0); return; }
    for (uint8_t i = 0; i < savedCount; i++) snprintf(labels[i], sizeof labels[i], "%.21s", saved[i].ssid);
    int r = pickMenu("GUARDADAS", labels, savedCount, 0);
    if (r < 0) return;
    char name[33];
    strcpy(name, saved[r].ssid);
    int a = pickMenu("OPCIONES", acts, 3, 0);
    if (a == 0) {
      wifiJoin(name, true);
    } else if (a == 1) {
      char np[64] = "";
      if (textInput("Nueva clave", np, 63)) { savedAdd(name, np); wifiJoin(name, true); }
    } else if (a == 2) {
      char l2[20];
      snprintf(l2, sizeof l2, "%.19s", name);
      if (confirm("Olvidar red?", l2)) savedDel(r);
    }
  }
}

void wifiManual() {
  char ssid[33] = "";
  if (!textInput("Nombre de la red", ssid, 32) || !ssid[0]) return;
  wifiJoin(ssid, true);
}

void wifiDisconnect() {
  autoAbort();
  wifiUserOff = true;
  ntpOn = false;
  WiFi.disconnect(true, false);
  WiFi.mode(WIFI_OFF);
}

// Reconexion automatica no bloqueante: escanea, elige la guardada con mejor senal y se conecta
void wifiAutoTick() {
  if (!cfg.wifiAuto || wifiUserOff || savedCount == 0) return;
  uint32_t now = millis();
  if (WiFi.status() == WL_CONNECTED) {
    if (!ntpOn) ntpStart();
    if (autoState != 0) autoState = 0;
    autoT = now;
    return;
  }
  switch (autoState) {
    case 0:
      if (now - autoT >= 60000) {
        WiFi.mode(WIFI_STA);
        WiFi.scanNetworks(true, false);
        autoState = 1;
        autoT = now;
      }
      break;
    case 1: {
      int n = WiFi.scanComplete();
      if (n == WIFI_SCAN_RUNNING) {
        if (now - autoT > 15000) autoAbort();
        break;
      }
      int best = -1, bestRssi = -127;
      for (int i = 0; i < n; i++) {
        int k = savedFind(WiFi.SSID(i).c_str());
        if (k >= 0 && WiFi.RSSI(i) > bestRssi) { best = k; bestRssi = WiFi.RSSI(i); }
      }
      WiFi.scanDelete();
      if (best >= 0) {
        WiFi.setAutoReconnect(true);
        if (saved[best].pass[0]) WiFi.begin(saved[best].ssid, saved[best].pass); else WiFi.begin(saved[best].ssid);
        Serial.printf("Auto-WiFi: conectando a '%s'\n", saved[best].ssid);
        autoState = 2;
      } else {
        autoState = 0;
      }
      autoT = now;
      break;
    }
    case 2:
      if (now - autoT > 20000) { WiFi.disconnect(false); autoState = 0; autoT = now; }
      break;
  }
}

// ======================= Fase 2: OTA =======================
OtaInfo  ota;
OtaState otaState = OTA_NONE;
char     otaMsg[28] = "";
bool     otaPending = false;                  // la imagen actual es nueva y aun no se valido
uint32_t otaPendingSince = 0;

// Compara versiones "a.b.c": >0 si a es mayor, 0 si iguales, <0 si menor
int verCmp(const char* a, const char* b) {
  int x[3] = {0, 0, 0}, y[3] = {0, 0, 0};
  sscanf(a, "%d.%d.%d", &x[0], &x[1], &x[2]);
  sscanf(b, "%d.%d.%d", &y[0], &y[1], &y[2]);
  for (int i = 0; i < 3; i++) if (x[i] != y[i]) return x[i] - y[i];
  return 0;
}

// Extrae el valor de "key" (texto entre comillas o numero) de un JSON plano
bool jsonGet(const String &js, const char* key, char* out, size_t n) {
  String k = String("\"") + key + "\"";
  int i = js.indexOf(k);
  if (i < 0) return false;
  i = js.indexOf(':', i + k.length());
  if (i < 0) return false;
  i++;
  int len = js.length();
  while (i < len && (js[i] == ' ' || js[i] == '\t' || js[i] == '\r' || js[i] == '\n')) i++;
  size_t o = 0;
  if (i < len && js[i] == '"') {
    i++;
    while (i < len && js[i] != '"' && o < n - 1) {
      if (js[i] == '\\' && i + 1 < len) i++;
      out[o++] = js[i++];
    }
  } else {
    while (i < len && o < n - 1 && (isdigit((unsigned char)js[i]) || js[i] == '.' || js[i] == '-')) out[o++] = js[i++];
  }
  out[o] = 0;
  return o > 0;
}

bool otaTlsStrict() { return strlen(OTA_ROOT_CA) > 100; }

bool httpOpen(HTTPClient &http, WiFiClientSecure &sec, WiFiClient &plain, const char* url) {
  bool ok;
  if (strncmp(url, "https://", 8) == 0) {
    if (otaTlsStrict()) sec.setCACert(OTA_ROOT_CA); else sec.setInsecure();
    ok = http.begin(sec, url);
  } else if (strncmp(url, "http://", 7) == 0) {
    ok = http.begin(plain, url);
  } else {
    return false;
  }
  if (!ok) return false;
  http.setReuse(false);                // sin keep-alive: end() cierra el socket de verdad
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setTimeout(15000);
  http.setUserAgent("S3-OS/" OS_VERSION);
  return true;
}

bool otaFail(const char* msg) {
  strncpy(otaMsg, msg, sizeof otaMsg - 1);
  otaMsg[sizeof otaMsg - 1] = 0;
  otaState = OTA_ERR;
  Serial.printf("OTA: %s\n", otaMsg);
  return false;
}

// Descarga y lee el manifest. Deja el resultado en ota / otaState / otaMsg.
void otaCheck() {
  memset(&ota, 0, sizeof ota);
  otaMsg[0] = 0;
  otaState = OTA_NONE;
  if (WiFi.status() != WL_CONNECTED) { otaFail("Sin WiFi"); return; }
  if (!otaUrl[0])                    { otaFail("Falta URL (Red)"); return; }
  if (otaTlsStrict() && !timeValid()) { otaFail("Sin hora NTP aun"); return; }

  drawDialog("Buscando update...", "Consultando", "");
  // Los clientes se declaran ANTES que HTTPClient: se destruyen en orden inverso, y el destructor
  // de HTTPClient todavia llama a _client->stop(). Al reves, usaba un cliente ya destruido
  // (crash "assert failed: pbuf_free ... p->ref > 0" en lwIP).
  WiFiClientSecure sec;
  WiFiClient plain;
  HTTPClient http;
  if (!httpOpen(http, sec, plain, otaUrl)) { otaFail("URL invalida"); return; }
  int code = http.GET();
  if (code != 200) {
    char m[28];
    if (code < 0) snprintf(m, sizeof m, "Error red %d", code); else snprintf(m, sizeof m, "HTTP %d", code);
    http.end();
    otaFail(m);
    return;
  }
  if (http.getSize() > 4096) { http.end(); otaFail("Manifest muy grande"); return; }
  String body = http.getString();
  http.end();

  char size[12] = "";
  bool ok = jsonGet(body, "version", ota.ver, sizeof ota.ver) &&
            jsonGet(body, "url", ota.url, sizeof ota.url) &&
            jsonGet(body, "sha256", ota.sha, sizeof ota.sha) &&
            jsonGet(body, "size", size, sizeof size);
  jsonGet(body, "notes", ota.notes, sizeof ota.notes);
  if (!ok) { otaFail("Manifest incompleto"); return; }
  ota.size = strtoul(size, nullptr, 10);
  if (strlen(ota.sha) != 64) { otaFail("SHA-256 invalido"); return; }
  if (ota.size < 100000UL)   { otaFail("Tamano invalido"); return; }
  if (strncmp(ota.url, "http", 4) != 0) { otaFail("URL .bin invalida"); return; }

  int c = verCmp(ota.ver, OS_VERSION);
  otaState = (c > 0) ? OTA_NEW : (c == 0 ? OTA_SAME : OTA_OLDER);
  Serial.printf("OTA: actual %s, disponible %s (%lu bytes)\n", OS_VERSION, ota.ver, (unsigned long)ota.size);
}

void drawOtaProgress(const char* phase, uint32_t got, uint32_t total) {
  uint8_t pct = total ? (uint8_t)((uint64_t)got * 100 / total) : 0;
  char b[28];
  u8g2.clearBuffer();
  drawStatusBar("OTA EN CURSO", false);
  u8g2.setFont(u8g2_font_6x10_tr);
  snprintf(b, sizeof b, "%s v%s", phase, ota.ver);
  u8g2.drawStr(2, 25, b);
  drawProgress(4, 31, 120, 12, pct);
  snprintf(b, sizeof b, "%u%%  %lu/%lu KB", (unsigned)pct, (unsigned long)(got >> 10), (unsigned long)(total >> 10));
  u8g2.drawStr(2, 53, b);
  u8g2.drawStr(2, 63, "BACK 1s: cancelar");
  u8g2.sendBuffer();
}

// Descarga el .bin, calcula SHA-256 mientras escribe y solo confirma si coincide con el manifest.
// Si algo falla, Update.abort() deja la imagen actual intacta.
bool otaInstall() {
  const esp_partition_t* run = esp_ota_get_running_partition();
  WiFiClientSecure sec;                // antes que HTTPClient (ver otaCheck)
  WiFiClient plain;
  HTTPClient http;
  if (!httpOpen(http, sec, plain, ota.url)) return otaFail("URL .bin invalida");
  drawOtaProgress("Conectando", 0, ota.size);
  int code = http.GET();
  if (code != 200) {
    char m[28];
    if (code < 0) snprintf(m, sizeof m, "Error red %d", code); else snprintf(m, sizeof m, "HTTP %d", code);
    http.end();
    return otaFail(m);
  }
  int len = http.getSize();
  if (len > 0 && (uint32_t)len != ota.size) { http.end(); return otaFail("Tamano no coincide"); }
  uint32_t total = ota.size;

  if (!Update.begin(total, U_FLASH, -1, LOW, otaTargetLabel())) { http.end(); return otaFail("Sin espacio en slot"); }   // nunca en la particion de Meshtastic

  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  mbedtls_sha256_starts(&sha, 0);

  Stream* s = http.getStreamPtr();
  static uint8_t buf[1024];
  uint32_t got = 0, tLast = millis(), tDraw = 0;
  bool aborted = false;
  while (got < total) {
    pollButtons();
    if (btn[B_BACK].evLong) { aborted = true; break; }
    int av = s->available();
    if (av > 0) {
      size_t want = min((size_t)av, min((size_t)sizeof(buf), (size_t)(total - got)));
      size_t n = s->readBytes(buf, want);
      if (n == 0) continue;
      if (Update.write(buf, n) != n) {
        Update.abort(); mbedtls_sha256_free(&sha); http.end();
        return otaFail("Error al escribir");
      }
      mbedtls_sha256_update(&sha, buf, n);
      got += n;
      tLast = millis();
    } else {
      if (!http.connected() && s->available() == 0) break;
      if (millis() - tLast > 15000) break;
      delay(1);
    }
    if (millis() - tDraw > 150) { tDraw = millis(); drawOtaProgress("Descargando", got, total); }
  }
  http.end();

  if (aborted) { Update.abort(); mbedtls_sha256_free(&sha); return otaFail("Cancelado"); }
  if (got != total) { Update.abort(); mbedtls_sha256_free(&sha); return otaFail("Descarga incompleta"); }

  drawOtaProgress("Verificando", got, total);
  uint8_t h[32];
  mbedtls_sha256_finish(&sha, h);
  mbedtls_sha256_free(&sha);
  char hex[65];
  for (uint8_t i = 0; i < 32; i++) snprintf(hex + i * 2, 3, "%02x", h[i]);
  Serial.printf("OTA: SHA-256 calculado %s\n", hex);
  if (strcasecmp(hex, ota.sha) != 0) {
    Update.abort();
    return otaFail("SHA-256 no coincide");
  }
  if (!Update.end(true)) return otaFail("Imagen invalida");

  // Marca el arranque como "a prueba": si la nueva version no se valida, se vuelve a la anterior
  prefs.begin("ota", false);
  prefs.putBool("pend", true);
  prefs.putUChar("tries", 0);
  prefs.putString("prev", run ? run->label : "");
  prefs.end();
  otaState = OTA_SAME;
  Serial.println("OTA: imagen instalada y verificada");
  return true;
}

// ---- Rollback ----
// Capa 1 (bootloader): si CONFIG_APP_ROLLBACK_ENABLE esta activo, una imagen nueva arranca en estado
//   "pendiente de verificar"; un reinicio antes de validarla vuelve sola a la version anterior.
// Capa 2 (esta app): cuenta los arranques sin validar y, al tercero, vuelve a la particion anterior.
// El hook verifyRollbackLater() (para que el core no valide solo) esta en ota_hooks.cpp.

void otaGuardBoot() {
  prefs.begin("ota", false);
  bool sw = prefs.getBool("pend", false);
  if (sw) {
    uint8_t tries = prefs.getUChar("tries", 0) + 1;
    if (tries > 3) {                                   // 3 arranques sin validarse: volver atras
      String prev = prefs.getString("prev", "");
      prefs.putBool("pend", false);
      prefs.putUChar("tries", 0);
      prefs.end();
      const esp_partition_t* p = prev.length()
        ? esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, prev.c_str()) : nullptr;
      if (p && esp_ota_set_boot_partition(p) == ESP_OK) {
        Serial.printf("OTA: version nueva no valida, volviendo a %s\n", p->label);
        Serial.flush();
        delay(100);
        ESP.restart();
      }
      return;
    }
    prefs.putUChar("tries", tries);
  }
  prefs.end();
  otaPending = sw;
#ifdef CONFIG_APP_ROLLBACK_ENABLE
  esp_ota_img_states_t st;
  if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY)
    otaPending = true;
#endif
  otaPendingSince = millis();
  if (otaPending) Serial.println("OTA: version nueva en prueba, se valida a los 15 s de funcionar bien");
}

// Valida la imagen si lleva 15 s corriendo sin reiniciarse y con memoria sana
void otaValidateTick() {
  if (!otaPending || millis() - otaPendingSince < 15000) return;
  if (ESP.getFreeHeap() < 40000) return;
#ifdef CONFIG_APP_ROLLBACK_ENABLE
  esp_ota_mark_app_valid_cancel_rollback();
#endif
  prefs.begin("ota", false);
  prefs.putBool("pend", false);
  prefs.putUChar("tries", 0);
  prefs.end();
  otaPending = false;
  Serial.println("OTA: version validada");
}

// Volver a mano a la version de la otra particion
void otaRevert() {
  const esp_partition_t* other = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, otaTargetLabel());
  esp_app_desc_t d;
  if (!other || esp_ota_get_partition_description(other, &d) != ESP_OK) {
    popup("Sin version previa", "en el otro slot", 0);
    return;
  }
  char l2[20];
  snprintf(l2, sizeof l2, "%.11s %.5s", d.date, d.time);
  if (!confirm("Volver al build de", l2)) return;
  if (esp_ota_set_boot_partition(other) == ESP_OK) {
    drawDialog("Reiniciando...", "", "");
    delay(500);
    ESP.restart();
  } else {
    popup("No se pudo", "Imagen invalida", 0);
  }
}

// ======================= Fase 2: comandos por el monitor serie =======================
const char* osVersionStr() { return OS_VERSION; }
uint8_t tzCount() { return N_TZ; }
uint8_t itemsCount() { return N_ITEMS; }

// Ejecuta un comando de texto y escribe la respuesta en "out" (Serial o la consola BLE)
void cmdExec(const char* lineIn, Print &out) {
  char line[170];
  strncpy(line, lineIn, sizeof line - 1);
  line[sizeof line - 1] = 0;
  size_t L = strlen(line);
  while (L && (line[L - 1] == ' ' || line[L - 1] == '\r' || line[L - 1] == '\n')) line[--L] = 0;
  if (!L) return;

  if (strncmp(line, "url ", 4) == 0) {
    strncpy(otaUrl, line + 4, sizeof otaUrl - 1);
    otaUrl[sizeof otaUrl - 1] = 0;
    saveCfg();
    out.printf("URL OTA guardada: %s\n", otaUrl);
  } else if (strncmp(line, "wifi ", 5) == 0) {
    char* sep = strchr(line + 5, '|');
    if (sep) { *sep = 0; savedAdd(line + 5, sep + 1); out.printf("Red guardada: %s\n", line + 5); }
    else out.println("Formato: wifi <ssid>|<clave>");
  } else if (strcmp(line, "status") == 0) {
    const esp_partition_t* run = esp_ota_get_running_partition();
    out.printf("%s v%s | slot %s | pendiente=%d\n", OS_NAME, OS_VERSION, run ? run->label : "?", otaPending);
    out.printf("WiFi=%s | hora=%s | heap=%lu\n", WiFi.status() == WL_CONNECTED ? WiFi.SSID().c_str() : "sin red",
               timeValid() ? "ok" : "sin sincronizar", (unsigned long)ESP.getFreeHeap());
    out.printf("URL OTA: %s | redes guardadas: %u\n", otaUrl[0] ? otaUrl : "(vacia)", savedCount);
  } else if (strcmp(line, "ip") == 0) {
    if (WiFi.status() == WL_CONNECTED)
      out.printf("%s  IP %s  GW %s  RSSI %d  canal %d\n", WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(),
                 WiFi.gatewayIP().toString().c_str(), WiFi.RSSI(), WiFi.channel());
    else out.println("Sin WiFi");
  } else if (strcmp(line, "scan") == 0) {
    out.println("Escaneando WiFi...");
    int n = WiFi.scanNetworks(false, false);
    for (int i = 0; i < n && i < 20; i++)
      out.printf("%4d c%-2d %s%s\n", WiFi.RSSI(i), WiFi.channel(i), WiFi.SSID(i).c_str(),
                 WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? " (abierta)" : "");
    WiFi.scanDelete();
    out.printf("%d redes\n", n < 0 ? 0 : n);
  } else if (strncmp(line, "name ", 5) == 0 && line[5]) {
    strncpy(devName, line + 5, sizeof devName - 1);
    devName[sizeof devName - 1] = 0;
    saveCfg();
    out.printf("Nombre: %s (el anuncio BLE lo usa al reiniciar el modo)\n", devName);
  } else if (strncmp(line, "sw ", 3) == 0) {
    int k = atoi(line + 3);
    if (k >= 1 && k <= N_ITEMS) { setSwitch(k - 1, !items[k - 1].on); out.printf("%s -> %s\n", items[k - 1].name, items[k - 1].on ? "ON" : "OFF"); }
    else out.printf("sw 1..%u (1 NRF#1, 2 NRF#2, 3 USB, 4 E22)\n", N_ITEMS);
  } else if (strcmp(line, "log") == 0) {
    String lg = logTail(2500);
    out.print(lg.length() ? lg : String("(registro vacio)\n"));
  } else if (strcmp(line, "reboot") == 0) {
    out.println("Reiniciando...");
    if (&out != &Serial) bleNusFlush();
    delay(300);
    ESP.restart();
  } else if (strcmp(line, "help") == 0) {
    out.println("Comandos:");
    out.println(" status | ip | scan | log | reboot");
    out.println(" name <nombre>");
    out.println(" sw <1-4>  (encender/apagar switch)");
    out.println(" url <https://.../manifest.json>");
    out.println(" wifi <ssid>|<clave>");
  } else {
    out.printf("? '%s' (help = lista)\n", line);
  }
}

void serialCmd() {
  static char line[170];
  static uint8_t n = 0;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\r') continue;
    if (c != '\n') { if (n < sizeof line - 1) line[n++] = c; continue; }
    line[n] = 0;
    n = 0;
    cmdExec(line, Serial);
  }
}

// ======================= Fase 3a: nRF24 (libreria RF24 de TMRh20) =======================
// Sin limites en el menu: cada parametro llega hasta donde lo permite el chip (potencia MIN..MAX).
RF24  radioA(PIN_CE_1, PIN_CSN_1, 2000000);
RF24  radioB(PIN_CE_2, PIN_CSN_2, 2000000);
RF24* NR[2] = {&radioA, &radioB};

const char* const PA_LBL[4]   = {"MIN", "LOW", "HIGH", "MAX"};
const rf24_pa_dbm_e PA_VAL[4] = {RF24_PA_MIN, RF24_PA_LOW, RF24_PA_HIGH, RF24_PA_MAX};
const char* const RATE_LBL[3] = {"250kbps", "1Mbps", "2Mbps"};
const rf24_datarate_e RATE_VAL[3] = {RF24_250KBPS, RF24_1MBPS, RF24_2MBPS};
const char* const CRC_LBL[3]  = {"Off", "8 bit", "16 bit"};
const rf24_crclength_e CRC_VAL[3] = {RF24_CRC_DISABLED, RF24_CRC_8, RF24_CRC_16};

NrfCfg ncfg[2];

void nrfDefaults() {
  for (uint8_t k = 0; k < 2; k++) {
    ncfg[k].ver = 1; ncfg[k].ch = 76; ncfg[k].pa = 2; ncfg[k].rate = 1; ncfg[k].ack = true; ncfg[k].crc = 2;
    strcpy(ncfg[k].tx, k == 0 ? "NODE2" : "NODE1");     // lo que envia #1 lo recibe #2 y al reves
    strcpy(ncfg[k].rx, k == 0 ? "NODE1" : "NODE2");
  }
}

void nrfLoad() {
  nrfDefaults();
  prefs.begin("nrf", true);
  for (uint8_t k = 0; k < 2; k++) {
    char key[3] = {'c', (char)('0' + k), 0};
    NrfCfg t;
    if (prefs.getBytesLength(key) == sizeof(NrfCfg)) {
      prefs.getBytes(key, &t, sizeof t);
      if (t.ver == 1 && t.ch <= 125 && t.pa < 4 && t.rate < 3 && t.crc < 3) {
        t.tx[5] = 0; t.rx[5] = 0;
        ncfg[k] = t;
      }
    }
  }
  prefs.end();
}

void nrfSave() {
  prefs.begin("nrf", false);
  for (uint8_t k = 0; k < 2; k++) {
    char key[3] = {'c', (char)('0' + k), 0};
    prefs.putBytes(key, &ncfg[k], sizeof(NrfCfg));
  }
  prefs.end();
}

// Aplica la configuracion guardada al radio k
void nrfApply(uint8_t k) {
  RF24 &r = *NR[k];
  NrfCfg &c = ncfg[k];
  r.stopListening();
  r.setAddressWidth(5);
  r.setChannel(c.ch);
  r.setPALevel(PA_VAL[c.pa]);
  r.setDataRate(RATE_VAL[c.rate]);
  if (c.crc == 0) r.disableCRC(); else r.setCRCLength(CRC_VAL[c.crc]);
  r.enableDynamicPayloads();
  r.setAutoAck(c.ack);
  r.setRetries(5, 15);
  r.openWritingPipe((const uint8_t*)c.tx);
  r.openReadingPipe(1, (const uint8_t*)c.rx);
}

// Enciende el switch si hace falta, inicializa el radio y aplica su configuracion.
// Conveniencia normal: Espectro/Sniffer/Repetidor/Config la usan asi, sin tener
// que acordarse de prender el switch en Inicio cada vez.
bool nrfUp(uint8_t k) {
  if (!items[k].on) { setSwitch(k, true); delay(300); nrfReady[k] = false; }
  if (!nrfReady[k]) {
    if (!NR[k]->begin() || !NR[k]->isChipConnected()) {
      char l1[24];
      snprintf(l1, sizeof l1, "nRF24 #%u sin resp.", k + 1);
      popup(l1, "Revisa alimentacion", 0);
      return false;
    }
    nrfReady[k] = true;
  }
  nrfApply(k);
  return true;
}

// Como nrfUp(), pero NO enciende el switch por ti: si lo apagaste a proposito
// (para probar que pasa con un radio realmente sin alimentacion), se respeta esa
// decision y se avisa en vez de forzarlo. Solo la usa Enlace, el unico lugar
// donde un test de "radio apagado" tiene sentido.
bool nrfUpManual(uint8_t k) {
  if (!items[k].on) {
    char l1[24];
    snprintf(l1, sizeof l1, "nRF24 #%u apagado", k + 1);
    popup(l1, "Enciendelo en Inicio", 0);
    return false;
  }
  return nrfUp(k);
}

// Ajuste numerico con UP/DOWN (mantener > 1,5 s salta de 5 en 5). ENTER acepta, BACK cancela.
bool numAdjust(const char* title, uint8_t* val, uint8_t lo, uint8_t hi, bool mhz) {
  int v = *val;
  bool redraw = true;
  while (true) {
    pollButtons();
    if (btn[B_UP].evStep)   { int st = (millis() - btn[B_UP].tDown > 1500) ? 5 : 1;   v = min((int)hi, v + st); redraw = true; }
    if (btn[B_DOWN].evStep) { int st = (millis() - btn[B_DOWN].tDown > 1500) ? 5 : 1; v = max((int)lo, v - st); redraw = true; }
    if (btn[B_ENTER].evPress) { *val = v; needRedraw = true; return true; }
    if (btn[B_BACK].evPress)  { needRedraw = true; return false; }
    if (redraw) {
      redraw = false;
      char b[16];
      u8g2.clearBuffer();
      drawStatusBar(title, false);
      u8g2.setFont(u8g2_font_helvB14_tr);
      snprintf(b, sizeof b, "%d", v);
      u8g2.drawStr((128 - u8g2.getStrWidth(b)) / 2, 38, b);
      u8g2.setFont(u8g2_font_6x10_tr);
      if (mhz) {
        snprintf(b, sizeof b, "%d MHz", 2400 + v);
        u8g2.drawStr((128 - u8g2.getStrWidth(b)) / 2, 51, b);
      }
      u8g2.drawStr(2, 63, "UP/DOWN  ENTER ok");
      u8g2.sendBuffer();
    }
    delay(5);
  }
}

// Escribe la configuracion y la vuelve a leer del chip para comprobar que quedo
void nrfCheckCfg(uint8_t k) {
  if (!nrfUp(k)) return;
  RF24 &r = *NR[k];
  NrfCfg &c = ncfg[k];
  bool chOk = r.getChannel() == c.ch;
  bool paOk = r.getPALevel() == (uint8_t)PA_VAL[c.pa];
  bool drOk = r.getDataRate() == RATE_VAL[c.rate];
  char l2[24];
  snprintf(l2, sizeof l2, "%s %s %s", chOk ? "Ch ok" : "Ch X", paOk ? "PA ok" : "PA X", drOk ? "Vel ok" : "Vel X");
  Serial.printf("nRF24 #%u: canal %u/%u PA %u/%u vel %d/%d %s\n", k + 1, r.getChannel(), c.ch,
                r.getPALevel(), (uint8_t)PA_VAL[c.pa], (int)r.getDataRate(), (int)RATE_VAL[c.rate],
                r.isPVariant() ? "(variante +)" : "(sin +)");
  popup(chOk && paOk && drOk ? "Config OK" : "Algo no coincide", l2, 0);
  if (!drOk && c.rate == 0 && !r.isPVariant()) popup("250kbps no existe", "en nRF24L01 sin +", 0);
}

// Submenu de configuracion de un radio
void nrfConfigMenu(uint8_t k) {
  static char labels[8][28];
  char title[16];
  snprintf(title, sizeof title, "NRF24 #%u", k + 1);
  uint8_t sel = 0;
  while (true) {
    NrfCfg &c = ncfg[k];
    snprintf(labels[0], 28, "Canal: %u (%uMHz)", c.ch, 2400 + c.ch);
    snprintf(labels[1], 28, "Potencia: %s", PA_LBL[c.pa]);
    snprintf(labels[2], 28, "Velocidad: %s", RATE_LBL[c.rate]);
    snprintf(labels[3], 28, "Auto-ACK: %s", c.ack ? "Si" : "No");
    snprintf(labels[4], 28, "CRC: %s", CRC_LBL[c.crc]);
    snprintf(labels[5], 28, "Dir TX: %s", c.tx);
    snprintf(labels[6], 28, "Dir RX: %s", c.rx);
    snprintf(labels[7], 28, "Aplicar y comprobar");
    int r = pickMenu(title, labels, 8, sel);
    if (r < 0) { nrfSave(); return; }
    sel = r;
    switch (r) {
      case 0: numAdjust("CANAL", &c.ch, 0, 125, true); break;
      case 1: c.pa = (c.pa + 1) % 4; break;
      case 2: c.rate = (c.rate + 1) % 3; break;
      case 3: c.ack = !c.ack; break;
      case 4: c.crc = (c.crc + 1) % 3; break;
      case 5:
      case 6: {
        char* a = (r == 5) ? c.tx : c.rx;
        char t[6];
        strcpy(t, a);
        if (textInput(r == 5 ? "Direccion TX (5)" : "Direccion RX (5)", t, 5)) {
          while (strlen(t) < 5) strcat(t, "0");               // la direccion debe tener 5 caracteres
          strcpy(a, t);
        }
        break;
      }
      case 7: nrfSave(); nrfCheckCfg(k); break;
    }
  }
}

// ---- Analizador de espectro 2,4 GHz: barrido dual con RPD (deteccion de portadora > -64 dBm) ----
// Tecnica del scanner clasico de nRF24 (y de renderGraph() en los ejemplos de jammers que se usan de
// referencia para esto): por cada canal se hacen REPS sondeos seguidos y se cuenta cuantos detectan
// portadora. La barra sale de ese conteo (0..REPS), no de un solo sondeo con suavizado: un canal con
// trafico intermitente (como WiFi) se ve estable en vez de parpadear.
constexpr uint8_t SPEC_REPS = 20;

void nrfSpectrum() {
  bool use[2] = {nrfUp(0), nrfUp(1)};
  if (!use[0] && !use[1]) return;
  for (uint8_t k = 0; k < 2; k++) {
    if (!use[k]) continue;
    RF24 &r = *NR[k];
    r.stopListening();
    r.setAutoAck(false);
    r.disableCRC();
    r.disableDynamicPayloads();
    r.setDataRate(RF24_1MBPS);
    r.setAddressWidth(3);
    r.openReadingPipe(1, (const uint8_t*)"SCN");
  }
  static uint8_t lvl[126], peak[126];
  memset(lvl, 0, sizeof lvl);
  memset(peak, 0, sizeof peak);
  bool paused = false;
  uint32_t sweeps = 0;

  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress)  break;
    if (btn[B_ENTER].evPress) paused = !paused;
    if (btn[B_UP].evPress)    { memset(lvl, 0, sizeof lvl); memset(peak, 0, sizeof peak); }

    if (!paused) {
      bool dual = use[0] && use[1];
      uint8_t span = dual ? 63 : 126;
      uint8_t mk = use[0] ? 0 : 1;
      bool stopNow = false;
      for (uint8_t i = 0; i < span && !stopNow; i++) {
        pollButtons();                              // asi BACK corta el barrido sin esperar a que termine
        if (btn[B_BACK].evPress) { stopNow = true; break; }
        uint8_t c0 = i, c1 = 63 + i;
        uint8_t hit0 = 0, hit1 = 0;
        // Importante: la escucha (CE) se deja prendida TODO el canal y se muestrea varias veces adentro.
        // Apagarla y prenderla en cada sondeo (como hacia antes) obliga al PLL a resincronizar cada vez
        // y casi no queda tiempo real escuchando: por eso casi no subian las barras.
        if (dual) {
          NR[0]->setChannel(c0); NR[1]->setChannel(c1);
          NR[0]->startListening(); NR[1]->startListening();
          delayMicroseconds(130);                   // asentado del PLL tras prender la escucha (una sola vez)
          for (uint8_t n = 0; n < SPEC_REPS; n++) {
            if (NR[0]->testCarrier() || NR[0]->testRPD()) hit0++;
            if (NR[1]->testCarrier() || NR[1]->testRPD()) hit1++;
            delayMicroseconds(40);
          }
          NR[0]->stopListening(); NR[1]->stopListening();
          lvl[c0] = (uint16_t)hit0 * 255 / SPEC_REPS;
          lvl[c1] = (uint16_t)hit1 * 255 / SPEC_REPS;
        } else {
          NR[mk]->setChannel(c0);
          NR[mk]->startListening();
          delayMicroseconds(130);
          for (uint8_t n = 0; n < SPEC_REPS; n++) {
            if (NR[mk]->testCarrier() || NR[mk]->testRPD()) hit0++;
            delayMicroseconds(40);
          }
          NR[mk]->stopListening();
          lvl[c0] = (uint16_t)hit0 * 255 / SPEC_REPS;
        }
      }
      if (stopNow) break;
      for (uint8_t c = 0; c < 126; c++) if (lvl[c] > peak[c]) peak[c] = lvl[c];
      sweeps++;
    }

    {
      uint8_t top = 0;
      for (uint8_t c = 1; c < 126; c++) if (lvl[c] > lvl[top]) top = c;
      char t[16];
      if (lvl[top] > 8) snprintf(t, sizeof t, "ESP ch%u %s", top, paused ? "II" : ""); else snprintf(t, sizeof t, "ESPECTRO %s", paused ? "II" : "");
      u8g2.clearBuffer();
      drawStatusBar(t, false);
      for (uint8_t c = 0; c < 126; c++) {
        int h = lvl[c] * 40 / 255;
        if (h > 0) u8g2.drawVLine(1 + c, 55 - h, h);
        int ph = peak[c] * 40 / 255;
        if (ph > 0) u8g2.drawPixel(1 + c, 55 - ph);
      }
      u8g2.drawHLine(0, 56, 128);
      u8g2.setFont(u8g2_font_5x7_tr);
      u8g2.drawStr(0, 63, "2400");
      u8g2.drawStr(58, 63, "2460");
      u8g2.drawStr(104, 63, "2525");
      u8g2.sendBuffer();
    }
    delay(1);
  }
  Serial.printf("Espectro: %lu barridos\n", (unsigned long)sweeps);
  for (uint8_t k = 0; k < 2; k++) if (use[k]) { NR[k]->stopListening(); nrfApply(k); }
  needRedraw = true;
}

// ---- Prueba de enlace #1 <-> #2 con ACK y perdida de paquetes (usa canal/velocidad/CRC del radio #1) ----
// Envia 100 veces un mensaje de texto que tu escribes (en vez de un contador), y en cada paquete recibido
// compara el contenido contra lo enviado: si no calza exactamente, cuenta como "corrupto" ademas de perdido.
static char linkMsg[29] = "Hola S3-OS";

void nrfLink() {
  if (!nrfUpManual(0) || !nrfUpManual(1)) return;
  if (!textInput("Mensaje a enviar", linkMsg, 28) || !linkMsg[0]) return;
  uint8_t mlen = strlen(linkMsg);
  const uint8_t N = 100;
  uint8_t ackN[2] = {0, 0}, rxN[2] = {0, 0}, badN[2] = {0, 0};
  uint32_t arcSum[2] = {0, 0};
  char lastRx[2][29] = {"", ""};
  char lines[2][24] = {"", ""};
  bool done = false;

  while (true) {
    if (!done) {
      for (uint8_t d = 0; d < 2; d++) {                         // d=0: #1 -> #2, d=1: #2 -> #1
        uint8_t t = d, r = 1 - d;
        RF24 &T = *NR[t], &Rr = *NR[r];
        for (uint8_t k = 0; k < 2; k++) {
          NR[k]->stopListening();
          NR[k]->setChannel(ncfg[0].ch);
          NR[k]->setDataRate(RATE_VAL[ncfg[0].rate]);
          if (ncfg[0].crc == 0) NR[k]->disableCRC(); else NR[k]->setCRCLength(CRC_VAL[ncfg[0].crc]);
          NR[k]->setAutoAck(ncfg[0].ack);
        }
        T.openWritingPipe((const uint8_t*)ncfg[t].tx);  // la Dir TX que configuraste, no la calculada sola
        Rr.openReadingPipe(1, (const uint8_t*)ncfg[r].rx);
        Rr.startListening();
        T.stopListening();
        ackN[d] = 0; rxN[d] = 0; arcSum[d] = 0; badN[d] = 0;
        for (uint8_t n = 0; n < N; n++) {
          pollButtons();
          if (btn[B_BACK].evPress) { Rr.stopListening(); nrfApply(0); nrfApply(1); needRedraw = true; return; }
          if (T.write(linkMsg, mlen)) ackN[d]++;
          arcSum[d] += T.getARC();
          delay(3);
          while (Rr.available()) {
            uint8_t len = Rr.getDynamicPayloadSize();
            if (len > 28) len = 28;
            char buf[29];
            Rr.read(buf, len);
            buf[len] = 0;
            rxN[d]++;
            if (strcmp(buf, linkMsg) != 0) badN[d]++;           // llego pero el contenido no calza: corrupcion
            strcpy(lastRx[d], buf);
          }
          if (n % 5 == 0) {
            u8g2.clearBuffer();
            drawStatusBar("ENLACE #1<>#2", false);
            u8g2.setFont(u8g2_font_6x10_tr);
            u8g2.drawStr(2, 24, d == 0 ? "#1 -> #2" : "#2 -> #1");
            drawProgress(4, 30, 120, 10, (uint8_t)((d * N + n) * 100 / (2 * N)));
            u8g2.drawStr(2, 62, "BACK: cancelar");
            u8g2.sendBuffer();
          }
        }
        Rr.stopListening();
        snprintf(lines[d], sizeof lines[d], "%u>%u ACK%u RX%u R%lu%s", t + 1, r + 1, ackN[d], rxN[d],
                 (unsigned long)(arcSum[d] / N), badN[d] ? "!" : "");
        Serial.printf("Enlace #%u->#%u: ACK %u/%u, recibidos %u/%u, corruptos %u, reintentos prom %.1f, ultimo: \"%s\"\n",
                      t + 1, r + 1, ackN[d], N, rxN[d], N, badN[d], arcSum[d] / (float)N, lastRx[d]);
      }
      nrfApply(0); nrfApply(1);
      done = true;
      needRedraw = true;
    }
    pollButtons();
    if (btn[B_BACK].evPress) { needRedraw = true; return; }
    if (btn[B_ENTER].evPress) { done = false; continue; }
    u8g2.clearBuffer();
    drawStatusBar("ENLACE #1<>#2", false);
    u8g2.setFont(u8g2_font_6x10_tr);
    char b[28];
    snprintf(b, sizeof b, "Msg: %.18s", linkMsg);
    u8g2.drawStr(2, 23, b);
    u8g2.drawStr(2, 34, lines[0]);
    u8g2.drawStr(2, 44, lines[1]);
    int lossA = 100 - rxN[0] * 100 / N, lossB = 100 - rxN[1] * 100 / N;
    snprintf(b, sizeof b, "Perdida %d%% / %d%%", lossA, lossB);
    u8g2.drawStr(2, 54, b);
    u8g2.drawStr(2, 63, "ENTER:repetir BACK");
    u8g2.sendBuffer();
    delay(20);
  }
}

// ---- Sniffer: modo dirigido (escucha una direccion) o promiscuo experimental (truco de direccion de 2 bytes) ----
void nrfSniffSetup(uint8_t k, uint8_t ch, bool promisc) {
  RF24 &r = *NR[k];
  r.stopListening();
  r.setChannel(ch);
  r.setAutoAck(false);                           // pasivo: nunca contesta ACK
  r.setDataRate(RATE_VAL[ncfg[k].rate]);
  if (!promisc) {
    r.setAddressWidth(5);
    if (ncfg[k].crc == 0) r.disableCRC(); else r.setCRCLength(CRC_VAL[ncfg[k].crc]);
    r.enableDynamicPayloads();
    r.openReadingPipe(1, (const uint8_t*)ncfg[k].rx);
  } else {
    r.setAddressWidth(2);
    r.disableCRC();                              // sin CRC llegan tramas parciales/ruido: hay que filtrar a ojo
    r.disableDynamicPayloads();
    r.setPayloadSize(32);
    const uint8_t a0[2] = {0xAA, 0xAA}, a1[2] = {0x55, 0x55};
    r.openReadingPipe(0, a0);
    r.openReadingPipe(1, a1);
  }
  r.startListening();
}

void nrfSniffer() {
  uint8_t k = nrfUp(0) ? 0 : (nrfUp(1) ? 1 : 2);
  if (k == 2) return;
  uint8_t ch = ncfg[k].ch;
  bool promisc = false;
  nrfSniffSetup(k, ch, promisc);
  RF24 &r = *NR[k];
  char hist[3][24] = {"", "", ""};
  uint32_t count = 0, perSec = 0, cntSec = 0, tSec = millis(), tDraw = 0;

  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress) break;
    if (btn[B_UP].evStep)   { ch = (ch + 1) % 126;   nrfSniffSetup(k, ch, promisc); }
    if (btn[B_DOWN].evStep) { ch = (ch + 125) % 126; nrfSniffSetup(k, ch, promisc); }
    if (btn[B_ENTER].evPress) { promisc = !promisc; nrfSniffSetup(k, ch, promisc); }

    uint8_t pipe;
    while (r.available(&pipe)) {
      uint8_t len = promisc ? 32 : r.getDynamicPayloadSize();
      if (len < 1 || len > 32) { r.flush_rx(); break; }
      uint8_t b[32];
      r.read(b, len);
      count++; cntSec++;
      char hx[70];
      for (uint8_t i = 0; i < len && i < 32; i++) snprintf(hx + i * 2, 3, "%02X", b[i]);
      Serial.printf("[nRF24 ch%u %s p%u len%u] %s\n", ch, promisc ? "promisc" : "dirigido", pipe, len, hx);
      memcpy(hist[2], hist[1], sizeof hist[2]);
      memcpy(hist[1], hist[0], sizeof hist[1]);
      snprintf(hist[0], sizeof hist[0], "%2u %.16s", len, hx);
    }
    if (millis() - tSec >= 1000) { tSec = millis(); perSec = cntSec; cntSec = 0; }
    if (millis() - tDraw > 150) {
      tDraw = millis();
      char b[28];
      snprintf(b, sizeof b, "SNIFFER ch%u", ch);
      u8g2.clearBuffer();
      drawStatusBar(b, false);
      u8g2.setFont(u8g2_font_6x10_tr);
      snprintf(b, sizeof b, "%s #%u", promisc ? "Promisc.(exp)" : "Dirigido", k + 1);
      u8g2.drawStr(2, 22, b);
      snprintf(b, sizeof b, "Total %lu  %lu/s", (unsigned long)count, (unsigned long)perSec);
      u8g2.drawStr(2, 32, b);
      for (uint8_t i = 0; i < 3; i++) u8g2.drawStr(2, 43 + i * 9, hist[i]);
      u8g2.sendBuffer();
    }
    delay(1);
  }
  r.stopListening();
  nrfApply(k);
  needRedraw = true;
}

// ---- Repetidor bidireccional: lo que llega al RX del radio #1 sale por el #2 y viceversa ----
// Cada radio trabaja en su propio canal (el configurado en su menu), asi los dos no se pisan.
void nrfRepeater() {
  if (!nrfUp(0) || !nrfUp(1)) return;
  if (ncfg[0].ch == ncfg[1].ch && !confirm("Mismo canal en ambos", "Seguir igual?")) return;
  uint32_t fwd[2] = {0, 0}, fail[2] = {0, 0}, tDraw = 0;
  for (uint8_t k = 0; k < 2; k++) NR[k]->startListening();

  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress) break;
    if (btn[B_ENTER].evPress) { fwd[0] = fwd[1] = fail[0] = fail[1] = 0; }
    for (uint8_t src = 0; src < 2; src++) {
      uint8_t dst = 1 - src;
      while (NR[src]->available()) {
        uint8_t len = NR[src]->getDynamicPayloadSize();
        if (len < 1 || len > 32) { NR[src]->flush_rx(); break; }
        uint8_t b[32];
        NR[src]->read(b, len);
        NR[dst]->stopListening();
        NR[dst]->openWritingPipe((const uint8_t*)ncfg[dst].tx);
        if (NR[dst]->write(b, len)) fwd[src]++; else fail[src]++;
        NR[dst]->startListening();
      }
    }
    if (millis() - tDraw > 200) {
      tDraw = millis();
      char b[28];
      u8g2.clearBuffer();
      drawStatusBar("REPETIDOR", false);
      u8g2.setFont(u8g2_font_6x10_tr);
      snprintf(b, sizeof b, "A ch%u <> B ch%u", ncfg[0].ch, ncfg[1].ch);
      u8g2.drawStr(2, 23, b);
      snprintf(b, sizeof b, "A>B ok %lu  x%lu", (unsigned long)fwd[0], (unsigned long)fail[0]);
      u8g2.drawStr(2, 35, b);
      snprintf(b, sizeof b, "B>A ok %lu  x%lu", (unsigned long)fwd[1], (unsigned long)fail[1]);
      u8g2.drawStr(2, 46, b);
      u8g2.drawStr(2, 63, "ENTER:reset BACK");
      u8g2.sendBuffer();
    }
    delay(1);
  }
  for (uint8_t k = 0; k < 2; k++) { NR[k]->stopListening(); nrfApply(k); }
  needRedraw = true;
}

// ======================= Transmision continua (debug de RF) =======================
// Para medir con analizador de espectro / SDR, buscar el canal con otro equipo, probar la
// antena o la alimentacion bajo carga. Dos modos:
//   Portadora (CW)  tono puro sin modular en la frecuencia/canal elegido
//   Paquetes        paquetes uno detras de otro (con contador), modulacion real
// Siempre pide confirmar que hay antena (transmitir sin carga puede quemar el PA) y se corta
// solo al terminar el tiempo elegido. Respeta la regulacion de tu pais en la banda ISM.

// Pide el tiempo maximo de transmision. Devuelve ms (0 = sin limite) o -1 si se cancela.
int32_t txAskTimeout() {
  static char lb[5][28] = {"30 segundos", "1 minuto", "5 minutos", "10 minutos", "Sin limite (BACK corta)"};
  const int32_t MS[5] = {30000, 60000, 300000, 600000, 0};
  int r = pickMenu("CORTE AUTOMATICO", lb, 5, 1);
  return r < 0 ? -1 : MS[r];
}

bool txConfirmAntenna() { return confirm("Antena conectada?", "TX continuo"); }

// Pantalla comun de los modos de TX continuo
void txDraw(const char* title, const char* l1, const char* l2, const char* l3, bool txOn, uint32_t t0, int32_t limitMs) {
  char b[28];
  u8g2.clearBuffer();
  drawStatusBar(title, false);
  u8g2.setFont(u8g2_font_6x10_tr);
  u8g2.drawStr(2, 23, l1);
  u8g2.drawStr(2, 34, l2);
  u8g2.setFont(u8g2_font_5x7_tr);
  u8g2.drawStr(2, 43, l3);
  // indicador "TX" grande que parpadea mientras transmite
  if (txOn && (millis() / 400) % 2) { u8g2.drawRBox(96, 15, 31, 16, 3); u8g2.setDrawColor(0); }
  else u8g2.drawRFrame(96, 15, 31, 16, 3);
  u8g2.setFont(u8g2_font_helvB10_tr);
  u8g2.drawStr(txOn ? 101 : 99, 28, txOn ? "TX" : "||");
  u8g2.setDrawColor(1);
  u8g2.setFont(u8g2_font_5x7_tr);
  uint32_t s = (millis() - t0) / 1000;
  if (limitMs > 0) {
    uint32_t left = (uint32_t)limitMs / 1000 > s ? (uint32_t)limitMs / 1000 - s : 0;
    snprintf(b, sizeof b, "Corta en %lu:%02lu", (unsigned long)(left / 60), (unsigned long)(left % 60));
    drawProgress(2, 46, 124, 5, (uint8_t)(s * 100000UL / (uint32_t)limitMs));
  } else {
    snprintf(b, sizeof b, "Sin limite %lu:%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60));
  }
  u8g2.drawStr(2, 57, b);
  u8g2.drawStr(2, 64, "ENTER pausa  UP/DN frec  BACK");
  u8g2.sendBuffer();
}

// ---- nRF24: portadora o paquetes continuos ----
void nrfContTx() {
  static char lr[2][28] = {"nRF24 #1", "nRF24 #2"};
  int k = pickMenu("TX CONTINUO nRF24", lr, 2, 0);
  if (k < 0) return;
  static char lm[2][28] = {"Portadora (CW)", "Paquetes continuos"};
  int mode = pickMenu("MODO", lm, 2, 0);
  if (mode < 0) return;
  int32_t limit = txAskTimeout();
  if (limit < 0 || !txConfirmAntenna()) return;
  if (!nrfUp(k)) return;
  RF24 &r = *NR[k];
  NrfCfg &c = ncfg[k];
  uint8_t ch = c.ch;
  bool txOn = true;
  uint32_t t0 = millis(), tDraw = 0, pkts = 0, pktsSec = 0, tSec = millis(), rate = 0;
  uint8_t buf[32];
  memset(buf, 0x55, sizeof buf);
  auto startTx = [&]() {
    if (mode == 0) r.startConstCarrier(PA_VAL[c.pa], ch);
    else { r.stopListening(); r.setAutoAck(false); r.setChannel(ch); }
  };
  auto stopTx = [&]() {
    if (mode == 0) r.stopConstCarrier();
    else r.txStandBy(50);
  };
  startTx();
  logEvent("TX continuo nRF24 #%u %s canal %u %s", k + 1, mode ? "paquetes" : "CW", ch, PA_LBL[c.pa]);
  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress) break;
    if (limit > 0 && millis() - t0 >= (uint32_t)limit) { popup("Tiempo cumplido", "TX detenido", 1500); break; }
    if (btn[B_ENTER].evPress) { if (txOn) stopTx(); else startTx(); txOn = !txOn; tDraw = 0; }
    int dir = btn[B_UP].evStep ? 1 : btn[B_DOWN].evStep ? -1 : 0;
    if (dir) {
      ch = (uint8_t)constrain((int)ch + dir, 0, 125);
      if (txOn) { stopTx(); startTx(); }
      tDraw = 0;
    }
    if (txOn && mode == 1) {                   // tanda de paquetes sin ACK (writeFast espera si la FIFO esta llena)
      for (uint8_t i = 0; i < 16; i++) {
        memcpy(buf, &pkts, 4);
        if (r.writeFast(buf, sizeof buf)) { pkts++; pktsSec++; }
      }
    }
    if (millis() - tSec >= 1000) { rate = pktsSec; pktsSec = 0; tSec = millis(); }
    if (tDraw == 0 || millis() - tDraw > 250) {
      tDraw = millis();
      char l1[26], l2[26], l3[30];
      snprintf(l1, sizeof l1, "Canal %u  %u MHz", ch, 2400 + ch);
      snprintf(l2, sizeof l2, "%s  %s", mode ? "Paquetes" : "Portadora", PA_LBL[c.pa]);
      if (mode) snprintf(l3, sizeof l3, "%lu paq  %lu/s  %s", (unsigned long)pkts, (unsigned long)rate, RATE_LBL[c.rate]);
      else      snprintf(l3, sizeof l3, "Tono puro sin modular");
      char t[20];
      snprintf(t, sizeof t, "TX nRF24 #%u", k + 1);
      txDraw(t, l1, l2, l3, txOn, t0, limit);
    }
    if (mode == 0 || !txOn) delay(5);
  }
  if (txOn) stopTx();
  nrfReady[k] = false;                         // la portadora toca registros internos: re-iniciar la proxima vez
  nrfUp(k);
  logEvent("TX continuo nRF24 #%u detenido (%lu paquetes)", k + 1, (unsigned long)pkts);
  needRedraw = true;
}

// ---- Submenu dedicado: Radio > nRF24 (agrupa configuracion y modos de los 2 modulos) ----
void go(uint8_t s);                      // definida mas abajo; el IDE la prototipa solo, esto es solo para el chequeo
void nrfMenu() {
  static char labels[9][28];
  uint8_t sel = 0;
  while (true) {
    snprintf(labels[0], 28, "Config #1 (Ch%u)", ncfg[0].ch);
    snprintf(labels[1], 28, "Config #2 (Ch%u)", ncfg[1].ch);
    strcpy(labels[2], "Espectro 2.4GHz");
    strcpy(labels[3], "Enlace #1<>#2");
    strcpy(labels[4], "Sniffer");
    strcpy(labels[5], "Repetidor");
    strcpy(labels[6], "TX continuo (debug)");
    strcpy(labels[7], "Test NRF24L (clasico)");
    strcpy(labels[8], "Diagnostico SPI");
    int r = pickMenu("RADIO: nRF24", labels, 9, sel);
    if (r < 0) return;
    sel = r;
    switch (r) {
      case 0: nrfConfigMenu(0); break;
      case 1: nrfConfigMenu(1); break;
      case 2: nrfSpectrum(); break;
      case 3: nrfLink(); break;
      case 4: nrfSniffer(); break;
      case 5: nrfRepeater(); break;
      case 6: nrfContTx(); break;
      case 7: go(SCR_NRF); return;        // pantallas "clasicas": se muestran al salir de este submenu
      case 8: go(SCR_SPI); return;
    }
  }
}

// ======================= Fase 3b: LoRa E22-900M30S (SX1262, libreria RadioLib) =======================
// Igual que con el nRF24: sin limites artificiales de potencia/frecuencia, solo hasta donde el chip
// realmente llega (-9 a +22 dBm en el SX1262; el E22 amplifica eso con su PA interno hasta su tope
// de fabrica, unos 30 dBm segun su datasheet).
//
// A diferencia del nRF24 (2 radios en la misma placa), aca hay un solo E22 a bordo: el "otro lado"
// de las pruebas de enlace es un dispositivo de verdad y separado (tu Heltec), con el sketch
// heltec_e22_echo.ino corriendo ahi. Eso evita el problema de acoplamiento por proximidad que
// tuvimos con el nRF24 - al estar en equipos distintos, la distancia real si se nota.

SX1262 e22 = new Module(PIN_NSS_E22, PIN_E22_DIO1, PIN_E22_NRST, PIN_E22_BUSY, SPI);
bool loraReady = false;

// struct LoraCfg: en os_s3.h (lo usa tambien el portal web)
LoraCfg lcfg;

const float   LORA_BW_VAL[10] = {7.8, 10.4, 15.6, 20.8, 31.25, 41.7, 62.5, 125.0, 250.0, 500.0};
const char* const LORA_BW_LBL[10] = {"7.8kHz", "10.4kHz", "15.6kHz", "20.8kHz", "31.25kHz",
                                     "41.7kHz", "62.5kHz", "125kHz", "250kHz", "500kHz"};
constexpr uint8_t N_LORA_BW = 10;
constexpr uint32_t LORA_FREQ_LO = 850000000UL, LORA_FREQ_HI = 930000000UL;  // rango sintonizable tipico "900M"

void loraDefaults() {
  lcfg.ver = 1; lcfg.freq = 915000000UL; lcfg.bwIdx = 7; lcfg.sf = 9; lcfg.cr = 5;
  lcfg.power = 20; lcfg.sync = 0;      // 20 dBm en el SX1262 = ~30 dBm a la salida del E22 (su maximo) lcfg.crc = 1; lcfg.preamble = 8;
}

void loraLoad() {
  loraDefaults();
  prefs.begin("lora", true);
  LoraCfg t;
  if (prefs.getBytesLength("c") == sizeof(LoraCfg)) {
    prefs.getBytes("c", &t, sizeof t);
    if (t.ver == 1 && t.bwIdx < N_LORA_BW && t.sf >= 5 && t.sf <= 12 && t.cr >= 5 && t.cr <= 8 &&
        t.freq >= LORA_FREQ_LO && t.freq <= LORA_FREQ_HI) lcfg = t;
  }
  prefs.end();
}

void loraSave() {
  prefs.begin("lora", false);
  prefs.putBytes("c", &lcfg, sizeof(LoraCfg));
  prefs.end();
}

// OJO: desde RadioLib 8.0, setFrequency() y setBandwidth() reciben Hz ENTEROS (antes MHz/kHz con
// decimales). Pasarles 915.0 o 125.0 los convertia en 915 Hz / 125 Hz: RadioLib lo rechazaba y el
// chip se quedaba en su frecuencia y ancho de banda por defecto sin avisar.
const uint32_t LORA_BW_HZ[10] = {7800, 10400, 15600, 20800, 31250, 41700, 62500, 125000, 250000, 500000};

// Aplica la configuracion guardada al chip ya inicializado. Si algun parametro falla, lo avisa.
void loraApply() {
  struct { const char* n; int16_t st; } r[] = {
    {"frecuencia", e22.setFrequency(lcfg.freq)},
    {"ancho de banda", e22.setBandwidth(LORA_BW_HZ[lcfg.bwIdx])},
    {"SF", e22.setSpreadingFactor(lcfg.sf)},
    {"CR", e22.setCodingRate(lcfg.cr)},
    {"potencia", e22.setOutputPower(lcfg.power)},
    {"sync word", e22.setSyncWord(lcfg.sync == 0 ? 0x12 : 0x34)},
    {"CRC", e22.setCRC(lcfg.crc ? 2 : 0)},
    {"preambulo", e22.setPreambleLength(lcfg.preamble)},
  };
  for (auto &x : r) if (x.st != RADIOLIB_ERR_NONE) logEvent("E22: no se pudo aplicar %s (codigo %d)", x.n, x.st);
}

// Enciende el switch si hace falta, inicializa el chip (begin() solo la primera vez) y aplica config.
// Igual que nrfUp(): conveniencia normal, enciende el switch E22 solo si lo encuentra apagado.
bool loraUp() {
  if (!items[3].on) { setSwitch(3, true); delay(300); loraReady = false; }
  if (!loraReady) {
    e22.setRfSwitchPins(PIN_E22_RXEN, PIN_E22_TXEN);   // el E22 necesita estos 2 pines para su switch RF interno
    // TCXO de 32MHz del E22 alimentado por DIO3 a 2.2V (manual E22-900M30S v1.5, sec. 4.2:
    // "DIO3 configurable output 2.2V"). RadioLib usa 1.6V por defecto: el oscilador queda
    // subalimentado y la frecuencia puede correrse, lo que empeora CRC/SNR contra el otro equipo.
    e22.tcxoVoltage = RadioLibTCXOVoltage_t::Voltage2V2;
    // SX126x::begin(cr, sync, preambulo) explicito: tu version de RadioLib agrego un begin(ConfigLoRa_t)
    // en SX1262 que tapa al heredado de SX126x (mismo nombre en la clase hija oculta al de la base en C++).
    // loraApply() de todas formas aplica freq/bw/sf/potencia despues, asi que este begin() solo necesita
    // dejar el chip andando con algo valido.
    int16_t st = e22.SX126x::begin(lcfg.cr, lcfg.sync == 0 ? 0x12 : 0x34, lcfg.preamble);
    if (st != RADIOLIB_ERR_NONE) {
      char l2[24];
      snprintf(l2, sizeof l2, "codigo %d", st);
      popup("E22 sin resp.", l2, 0);
      return false;
    }
    loraReady = true;
  }
  loraApply();
  return true;
}

// Ajuste de frecuencia en pasos de 100kHz (mantener > 1,5s salta de 1MHz en 1MHz). ENTER acepta, BACK cancela.
bool freqAdjust(uint32_t* val) {
  uint32_t v = *val;
  bool redraw = true;
  while (true) {
    pollButtons();
    if (btn[B_UP].evStep)   { uint32_t st = (millis() - btn[B_UP].tDown > 1500) ? 1000000UL : 100000UL;
                              v = min(LORA_FREQ_HI, v + st); redraw = true; }
    if (btn[B_DOWN].evStep) { uint32_t st = (millis() - btn[B_DOWN].tDown > 1500) ? 1000000UL : 100000UL;
                              v = (v > LORA_FREQ_LO + st) ? v - st : LORA_FREQ_LO; redraw = true; }
    if (btn[B_ENTER].evPress) { *val = v; needRedraw = true; return true; }
    if (btn[B_BACK].evPress)  { needRedraw = true; return false; }
    if (redraw) {
      redraw = false;
      char b[16];
      u8g2.clearBuffer();
      drawStatusBar("FRECUENCIA", false);
      u8g2.setFont(u8g2_font_helvB14_tr);
      snprintf(b, sizeof b, "%.1f", v / 1000000.0f);
      u8g2.drawStr((128 - u8g2.getStrWidth(b)) / 2, 38, b);
      u8g2.setFont(u8g2_font_6x10_tr);
      u8g2.drawStr((128 - u8g2.getStrWidth("MHz")) / 2, 51, "MHz");
      u8g2.drawStr(2, 63, "UP/DOWN  ENTER ok");
      u8g2.sendBuffer();
    }
    delay(5);
  }
}

// Potencia real a la salida del E22 segun la tabla 2 del manual (v1.5): el PA suma ~10 dB a lo que
// entrega el SX1262. Con 20 dBm ya da ~30.3 dBm (tope de fabrica 29.5-31); por encima el PA se satura:
// no sube la potencia, solo distorsiona (mas armonicos y bits erroneos en el receptor).
// La tabla se midio a 433MHz, asi que es solo referencia.
float e22OutDbm(int set) {
  static const int8_t  in[8]  = {-1, 2, 5, 8, 11, 14, 17, 20};
  static const float   out[8] = {9.87, 12.83, 15.58, 18.73, 21.68, 24.69, 27.95, 30.31};
  if (set <= in[0]) return out[0] + (set - in[0]);           // por debajo: ~1 dB por dB
  if (set >= in[7]) return out[7];                           // por encima: PA saturado
  for (uint8_t i = 1; i < 8; i++)
    if (set <= in[i]) return out[i - 1] + (out[i] - out[i - 1]) * (set - in[i - 1]) / (float)(in[i] - in[i - 1]);
  return out[7];
}

// Ajuste de potencia con signo, -9..22 dBm (todo lo que da el SX1262, sin recortarlo)
bool powerAdjust(int8_t* val) {
  int v = *val;
  bool redraw = true;
  while (true) {
    pollButtons();
    if (btn[B_UP].evStep)   { v = min(22, v + 1); redraw = true; }
    if (btn[B_DOWN].evStep) { v = max(-9, v - 1); redraw = true; }
    if (btn[B_ENTER].evPress) { *val = (int8_t)v; needRedraw = true; return true; }
    if (btn[B_BACK].evPress)  { needRedraw = true; return false; }
    if (redraw) {
      redraw = false;
      char b[16];
      u8g2.clearBuffer();
      drawStatusBar("POTENCIA SX1262", false);
      u8g2.setFont(u8g2_font_helvB14_tr);
      snprintf(b, sizeof b, "%+d dBm", v);
      u8g2.drawStr((128 - u8g2.getStrWidth(b)) / 2, 34, b);
      u8g2.setFont(u8g2_font_6x10_tr);
      if (v > 20) snprintf(b, sizeof b, "PA saturado ~31dBm");
      else        snprintf(b, sizeof b, "Salida E22 ~%.1fdBm", e22OutDbm(v));
      u8g2.drawStr((128 - u8g2.getStrWidth(b)) / 2, 50, b);
      u8g2.drawStr(2, 63, "UP/DOWN  ENTER ok");
      u8g2.sendBuffer();
    }
    delay(5);
  }
}

void loraCheckCfg() {
  LoraFg _fg;                                  // toma el E22: pausa la escucha de fondo mientras dura
  if (!loraUp()) return;
  char l1[24], l2[24];
  snprintf(l1, sizeof l1, "E22 iniciado OK");
  snprintf(l2, sizeof l2, "%.1fMHz SF%u %s", lcfg.freq / 1000000.0f, lcfg.sf, LORA_BW_LBL[lcfg.bwIdx]);
  popup(l1, l2, 0);
}

// Submenu de configuracion del E22
void loraConfigMenu() {
  static char labels[9][28];
  uint8_t sel = 0;
  while (true) {
    snprintf(labels[0], 28, "Frecuencia: %.1fMHz", lcfg.freq / 1000000.0f);
    snprintf(labels[1], 28, "Ancho banda: %s", LORA_BW_LBL[lcfg.bwIdx]);
    snprintf(labels[2], 28, "Spread.Factor: SF%u", lcfg.sf);
    snprintf(labels[3], 28, "Coding Rate: 4/%u", lcfg.cr);
    snprintf(labels[4], 28, "Potencia: %+d ~%.0fdBm", lcfg.power, e22OutDbm(lcfg.power));
    snprintf(labels[5], 28, "Sync word: %s", lcfg.sync == 0 ? "Privado" : "Publico");
    snprintf(labels[6], 28, "CRC: %s", lcfg.crc ? "On" : "Off");
    snprintf(labels[7], 28, "Preambulo: %u simb.", lcfg.preamble);
    strcpy(labels[8], "Aplicar y comprobar");
    int r = pickMenu("LORA E22", labels, 9, sel);
    if (r < 0) { loraSave(); return; }
    sel = r;
    switch (r) {
      case 0: freqAdjust(&lcfg.freq); break;
      case 1: lcfg.bwIdx = (lcfg.bwIdx + 1) % N_LORA_BW; break;
      case 2: { uint8_t sf = lcfg.sf; numAdjust("SPREADING FACTOR", &sf, 5, 12, false); lcfg.sf = sf; break; }
      case 3: { uint8_t cr = lcfg.cr; numAdjust("CODING RATE 4/x", &cr, 5, 8, false); lcfg.cr = cr; break; }
      case 4: powerAdjust(&lcfg.power); break;
      case 5: lcfg.sync = !lcfg.sync; break;
      case 6: lcfg.crc = !lcfg.crc; break;
      case 7: { uint8_t p = lcfg.preamble; numAdjust("PREAMBULO (simb.)", &p, 4, 255, false); lcfg.preamble = p; break; }
      case 8: loraSave(); loraCheckCfg(); break;
    }
  }
}

// ---- Analizador de canal 850-930MHz: barrido con CAD (Channel Activity Detection) ----
// Igual tecnica que el analizador del nRF24 (varios sondeos por paso, la barra sale del conteo),
// pero usando CAD en vez de RPD porque el SX1262 no tiene un bit de portadora como el nRF24.
// Se escanea con SF7/BW500 fijo (el mas rapido) para no demorar una eternidad, sin importar lo
// que tengas configurado en Config - igual que nrfSpectrum() fuerza 1Mbps para escanear.
constexpr uint8_t LORA_SCAN_STEPS = 41;             // pasos de 2MHz entre 850 y 930
constexpr uint8_t LORA_SCAN_REPS = 4;               // CAD es mucho mas lento que el RPD del nRF24

void loraSpectrum() {
  LoraFg _fg;                                  // toma el E22: pausa la escucha de fondo mientras dura
  if (!loraUp()) return;
  e22.setBandwidth(500000);                  // Hz (RadioLib 8)
  e22.setSpreadingFactor(7);
  static uint8_t lvl[LORA_SCAN_STEPS], peak[LORA_SCAN_STEPS];
  memset(lvl, 0, sizeof lvl);
  memset(peak, 0, sizeof peak);
  bool paused = false;
  uint32_t sweeps = 0;

  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress)  break;
    if (btn[B_ENTER].evPress) paused = !paused;
    if (btn[B_UP].evPress)    { memset(lvl, 0, sizeof lvl); memset(peak, 0, sizeof peak); }

    if (!paused) {
      bool stopNow = false;
      for (uint8_t i = 0; i < LORA_SCAN_STEPS && !stopNow; i++) {
        pollButtons();
        if (btn[B_BACK].evPress) { stopNow = true; break; }
        uint32_t f = LORA_FREQ_LO + (uint32_t)i * 2000000UL;
        e22.setFrequency(f);                       // Hz (RadioLib 8)
        uint8_t hit = 0;
        for (uint8_t n = 0; n < LORA_SCAN_REPS; n++) if (e22.scanChannel() == RADIOLIB_LORA_DETECTED) hit++;
        lvl[i] = (uint16_t)hit * 255 / LORA_SCAN_REPS;
      }
      if (stopNow) break;
      for (uint8_t c = 0; c < LORA_SCAN_STEPS; c++) if (lvl[c] > peak[c]) peak[c] = lvl[c];
      sweeps++;
    }

    {
      uint8_t top = 0;
      for (uint8_t c = 1; c < LORA_SCAN_STEPS; c++) if (lvl[c] > lvl[top]) top = c;
      char t[20];
      uint32_t topF = LORA_FREQ_LO + (uint32_t)top * 2000000UL;
      if (lvl[top] > 64) snprintf(t, sizeof t, "LORA %.0fMHz %s", topF / 1000000.0f, paused ? "II" : "");
      else snprintf(t, sizeof t, "ESPECTRO LORA %s", paused ? "II" : "");
      u8g2.clearBuffer();
      drawStatusBar(t, false);
      uint8_t barW = 128 / LORA_SCAN_STEPS;
      for (uint8_t c = 0; c < LORA_SCAN_STEPS; c++) {
        int h = lvl[c] * 40 / 255;
        if (h > 0) u8g2.drawBox(1 + c * barW, 55 - h, barW > 1 ? barW - 1 : 1, h);
        int ph = peak[c] * 40 / 255;
        if (ph > 0) u8g2.drawPixel(1 + c * barW, 55 - ph);
      }
      u8g2.drawHLine(0, 56, 128);
      u8g2.setFont(u8g2_font_5x7_tr);
      u8g2.drawStr(0, 63, "850");
      u8g2.drawStr(58, 63, "890");
      u8g2.drawStr(110, 63, "930");
      u8g2.sendBuffer();
    }
    delay(1);
  }
  Serial.printf("Espectro LoRa: %lu barridos\n", (unsigned long)sweeps);
  loraApply();
  needRedraw = true;
}

// ---- Enlace: manda un texto, espera el eco del otro equipo (Heltec con heltec_e22_echo.ino) ----
// El SX1262 no tiene ACK por hardware como el nRF24, asi que la prueba es a nivel de aplicacion:
// el otro lado debe devolver exactamente lo que recibio. RSSI/SNR son del eco recibido de vuelta.
//
// Diagnostico de corruptos: cada paquete lleva "#NNN " delante (numero de secuencia), asi un eco
// que llega tarde (de la vuelta anterior) se cuenta como "atrasado" y no como corrupto. Cada vuelta
// se clasifica en:
//   OK        eco identico al enviado
//   CRC       llego algo pero el CRC de radio fallo -> la corrupcion fue en la VUELTA (Heltec -> S3),
//             porque el Heltec siempre manda con CRC
//   Corrupto  CRC de radio bien pero contenido distinto -> la corrupcion fue en la IDA (S3 -> Heltec)
//             y el Heltec la devolvio tal cual. Solo puede pasar si la IDA va sin CRC (Config > CRC Off)
//             o si el Heltec la recibio mal por otro motivo; el detalle byte a byte sale por el serie
//   Atrasado  eco valido pero de una secuencia anterior (el Heltec contesto fuera de tiempo)
//   Perdido   no llego nada en 2 s
// Tambien se promedia el error de frecuencia del eco (Hz): si se acerca a BW/4 el TCXO de alguno
// de los dos equipos esta corrido y empiezan los fallos de CRC.
static char loraMsg[61] = "Hola S3-OS LoRa";

static uint8_t bitsDiff(uint8_t a, uint8_t b) { return __builtin_popcount((uint8_t)(a ^ b)); }

// Imprime por serie la comparacion byte a byte de un eco corrupto
static void loraDumpCorrupt(const uint8_t* tx, size_t txLen, const uint8_t* rx, size_t rxLen, uint16_t* bitErr) {
  size_t n = max(txLen, rxLen);
  int first = -1;
  uint16_t bytes = 0, bits = 0;
  for (size_t i = 0; i < n; i++) {
    uint8_t a = i < txLen ? tx[i] : 0, b = i < rxLen ? rx[i] : 0;
    if (a != b || i >= txLen || i >= rxLen) { if (first < 0) first = i; bytes++; bits += bitsDiff(a, b); }
  }
  *bitErr += bits;
  Serial.printf("    largo tx=%u rx=%u | primer byte distinto en %d | %u bytes y %u bits distintos\n",
                (unsigned)txLen, (unsigned)rxLen, first, bytes, bits);
  Serial.print("    tx: ");
  for (size_t i = 0; i < txLen; i++) Serial.printf("%02X", tx[i]);
  Serial.print("\n    rx: ");
  for (size_t i = 0; i < rxLen; i++) Serial.printf("%02X", rx[i]);
  Serial.print("\n    ^^: ");
  for (size_t i = 0; i < n; i++) {
    bool d = (i >= txLen || i >= rxLen || tx[i] != rx[i]);
    Serial.print(d ? "^^" : "  ");
  }
  Serial.println();
}

// Una ronda de N vueltas. Devuelve false si se cancelo con BACK.
static bool loraLinkRound(LoraLinkStats &s, uint8_t N, uint16_t &seq, char* lastRx, size_t lastRxSz) {
  memset(&s, 0, sizeof s);
  s.ferrMin = INT32_MAX; s.ferrMax = INT32_MIN;
  const float bwHz = LORA_BW_VAL[lcfg.bwIdx] * 1000.0f;
  Serial.printf("\n=== ENLACE LORA: %.3fMHz SF%u %s CR4/%u %+ddBm sync=%s CRC=%s, %u vueltas ===\n",
                lcfg.freq / 1000000.0f, lcfg.sf, LORA_BW_LBL[lcfg.bwIdx], lcfg.cr, lcfg.power,
                lcfg.sync == 0 ? "0x12" : "0x34", lcfg.crc ? "on" : "OFF", N);

  for (uint8_t n = 0; n < N; n++) {
    pollButtons();
    if (btn[B_BACK].evPress) return false;

    seq = (seq + 1) % 1000;
    char tx[72];
    int txLen = snprintf(tx, sizeof tx, "#%03u %s", seq, loraMsg);
    if (txLen > 64) txLen = 64;                       // mantiene el paquete corto (y el eco)

    int16_t ts = e22.transmit((uint8_t*)tx, txLen);
    uint8_t buf[256];                                 // RadioLib copia el paquete entero (hasta 255 bytes)
    int16_t st = (ts == RADIOLIB_ERR_NONE) ? e22.receive(buf, 0, 2000) : ts;
    size_t len = 0;

    if (st == RADIOLIB_ERR_NONE || st == RADIOLIB_ERR_CRC_MISMATCH) {
      len = e22.getPacketLength();
      if (len > 255) len = 255;
      float rssi = e22.getRSSI(), snr = e22.getSNR();
      int32_t ferr = e22.getFrequencyError();
      s.rssiSum += rssi; s.snrSum += snr;
      s.ferrSum += ferr; s.ferrN++;
      if (ferr < s.ferrMin) s.ferrMin = ferr;
      if (ferr > s.ferrMax) s.ferrMax = ferr;

      if (st == RADIOLIB_ERR_CRC_MISMATCH) {
        s.crc++;
        Serial.printf("#%03u CRC MAL (vuelta)   len=%u RSSI=%.0f SNR=%.1f ferr=%ldHz\n",
                      seq, (unsigned)len, rssi, snr, (long)ferr);
      } else if (len == (size_t)txLen && memcmp(buf, tx, txLen) == 0) {
        s.ok++;
        Serial.printf("#%03u OK                 RSSI=%.0f SNR=%.1f ferr=%ldHz\n", seq, rssi, snr, (long)ferr);
      } else {
        // Es el eco de una vuelta anterior? (misma forma "#NNN mensaje" pero otro numero)
        unsigned rseq = 0;
        bool late = false;
        if (len == (size_t)txLen && buf[0] == '#' && memcmp(buf + 4, tx + 4, txLen - 4) == 0) {
          char num[4] = {(char)buf[1], (char)buf[2], (char)buf[3], 0};
          rseq = strtoul(num, nullptr, 10);
          late = (rseq != seq);
        }
        if (late) {
          s.late++;
          Serial.printf("#%03u ATRASADO (llego el #%03u) RSSI=%.0f SNR=%.1f\n", seq, rseq, rssi, snr);
        } else {
          s.corrupt++;
          Serial.printf("#%03u CORRUPTO (ida)     RSSI=%.0f SNR=%.1f ferr=%ldHz\n", seq, rssi, snr, (long)ferr);
          loraDumpCorrupt((uint8_t*)tx, txLen, buf, len, &s.bitErr);
        }
      }
      size_t c = min(len, lastRxSz - 1);
      for (size_t i = 0; i < c; i++) lastRx[i] = (buf[i] >= 32 && buf[i] < 127) ? buf[i] : '.';
      lastRx[c] = 0;
    } else {
      s.lost++;
      if (ts != RADIOLIB_ERR_NONE) Serial.printf("#%03u fallo TX, codigo %d\n", seq, ts);
      else                         Serial.printf("#%03u PERDIDO (sin eco en 2s, codigo %d)\n", seq, st);
    }

    u8g2.clearBuffer();
    drawStatusBar("ENLACE LORA", false);
    u8g2.setFont(u8g2_font_6x10_tr);
    char b[28];
    snprintf(b, sizeof b, "#%03u  %u/%u", seq, n + 1, N);
    u8g2.drawStr(2, 24, b);
    drawProgress(4, 30, 120, 10, (uint8_t)((n + 1) * 100 / N));
    snprintf(b, sizeof b, "OK%u C%u X%u A%u P%u", s.ok, s.crc, s.corrupt, s.late, s.lost);
    u8g2.drawStr(2, 52, b);
    u8g2.drawStr(2, 62, "BACK: cancelar");
    u8g2.sendBuffer();
  }

  uint8_t rx = s.ok + s.crc + s.corrupt + s.late;
  Serial.printf("--- Resumen: OK %u | CRC(vuelta) %u | Corrupto(ida) %u | Atrasado %u | Perdido %u\n",
                s.ok, s.crc, s.corrupt, s.late, s.lost);
  if (rx) Serial.printf("    RSSI %.1fdBm  SNR %.1fdB  error de frecuencia %ld Hz (min %ld, max %ld; limite ~%ld)\n",
                        s.rssiSum / rx, s.snrSum / rx, (long)(s.ferrSum / max<int>(1, s.ferrN)),
                        (long)s.ferrMin, (long)s.ferrMax, (long)(bwHz / 4));
  if (s.corrupt) Serial.printf("    %u bits distintos en total en los corruptos\n", s.bitErr);
  if (s.corrupt && !lcfg.crc) Serial.println("    PISTA: la IDA va sin CRC (Config > CRC Off): el Heltec no puede descartar lo que llega mal");
  if (lcfg.power > 20) Serial.println("    PISTA: potencia > 20 dBm: el PA del E22 va saturado (distorsiona sin dar mas potencia). Usa 20 o menos");
  if (rx && s.rssiSum / rx > -30) Serial.println("    PISTA: RSSI muy alto (> -30 dBm): receptor saturado por cercania. En mesa usa potencia minima en los dos equipos");
  if (s.ferrN && labs(s.ferrSum / s.ferrN) > (long)(bwHz / 8)) Serial.println("    PISTA: error de frecuencia alto: revisa el TCXO (1.8V) en los dos equipos");
  return true;
}

void loraLink() {
  LoraFg _fg;                                  // toma el E22: pausa la escucha de fondo mientras dura
  if (!loraUp()) return;
  if (!textInput("Mensaje a enviar", loraMsg, 60) || !loraMsg[0]) return;
  if (!lcfg.crc && !confirm("CRC esta en Off", "Seguir igual?")) return;
  const uint8_t N = 20;             // menos que el del nRF24: cada vuelta tarda bastante mas en LoRa
  static uint16_t seq = 0;
  LoraLinkStats s;
  char lastRx[22] = "";
  bool done = false;

  while (true) {
    if (!done) {
      lastRx[0] = 0;
      if (!loraLinkRound(s, N, seq, lastRx, sizeof lastRx)) { needRedraw = true; return; }
      done = true;
      needRedraw = true;
    }
    pollButtons();
    if (btn[B_BACK].evPress) { needRedraw = true; return; }
    if (btn[B_ENTER].evPress) { done = false; continue; }

    uint8_t rx = s.ok + s.crc + s.corrupt + s.late;
    char b[28];
    u8g2.clearBuffer();
    drawStatusBar("ENLACE LORA", false);
    u8g2.setFont(u8g2_font_5x7_tr);
    snprintf(b, sizeof b, "OK %u  CRC %u  Corr %u", s.ok, s.crc, s.corrupt);
    u8g2.drawStr(2, 20, b);
    snprintf(b, sizeof b, "Atras %u  Perd %u (%d%%)", s.late, s.lost, s.lost * 100 / N);
    u8g2.drawStr(2, 28, b);
    if (rx) {
      snprintf(b, sizeof b, "RSSI %.0fdBm SNR %.1fdB", s.rssiSum / rx, s.snrSum / rx);
      u8g2.drawStr(2, 37, b);
      snprintf(b, sizeof b, "Err.frec %ldHz", (long)(s.ferrSum / max<int>(1, s.ferrN)));
      u8g2.drawStr(2, 45, b);
    } else {
      u8g2.drawStr(2, 37, "Sin respuesta del Heltec");
    }
    snprintf(b, sizeof b, "Ult: %.20s", lastRx[0] ? lastRx : "-");
    u8g2.drawStr(2, 54, b);
    u8g2.drawStr(2, 63, "ENTER:repetir BACK:salir");   // el detalle completo sale por el serie
    u8g2.sendBuffer();
    delay(20);
  }
}

// ---- Sniffer pasivo: escucha en la config actual y muestra lo que llegue (RSSI/SNR/hex) ----
void loraSniffer() {
  LoraFg _fg;                                  // toma el E22: pausa la escucha de fondo mientras dura
  if (!loraUp()) return;
  char hist[3][26] = {"", "", ""};
  uint32_t count = 0, perSec = 0, cntSec = 0, tSec = millis(), tDraw = 0;

  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress) break;

    uint8_t buf[256];
    int16_t st = e22.receive(buf, 0, 20);
    if (st == RADIOLIB_ERR_NONE) {
      size_t len = e22.getPacketLength();
      if (len > 28) len = 28;
      count++; cntSec++;
      char hx[60];
      for (uint8_t i = 0; i < len && i < 28; i++) snprintf(hx + i * 2, 3, "%02X", buf[i]);
      Serial.printf("[LoRa %.1fMHz SF%u len%u RSSI%.0f SNR%.1f] %s\n",
                    lcfg.freq / 1000000.0f, lcfg.sf, (unsigned)len, e22.getRSSI(), e22.getSNR(), hx);
      memcpy(hist[2], hist[1], sizeof hist[2]);
      memcpy(hist[1], hist[0], sizeof hist[1]);
      snprintf(hist[0], sizeof hist[0], "%2u %.1fdB %.14s", (unsigned)len, e22.getSNR(), hx);
    }
    if (millis() - tSec >= 1000) { tSec = millis(); perSec = cntSec; cntSec = 0; }
    if (millis() - tDraw > 150) {
      tDraw = millis();
      char b[28];
      u8g2.clearBuffer();
      snprintf(b, sizeof b, "SNIFFER %.1fMHz", lcfg.freq / 1000000.0f);
      drawStatusBar(b, false);
      u8g2.setFont(u8g2_font_6x10_tr);
      snprintf(b, sizeof b, "Total %lu  %lu/s", (unsigned long)count, (unsigned long)perSec);
      u8g2.drawStr(2, 22, b);
      for (uint8_t i = 0; i < 3; i++) u8g2.drawStr(2, 33 + i * 9, hist[i]);
      u8g2.sendBuffer();
    }
  }
  loraApply();
  needRedraw = true;
}

// ---- Repetidor: escucha en la config actual y reenvia igual en otra frecuencia (half-duplex) ----
// Solo hay un E22 a bordo (a diferencia del nRF24), asi que no puede escuchar y hablar a la vez:
// reenvia apenas le llega algo, no simultaneo. La frecuencia de salida se pide cada vez (no se guarda).
void loraRepeater() {
  LoraFg _fg;                                  // toma el E22: pausa la escucha de fondo mientras dura
  if (!loraUp()) return;
  uint32_t fOut = lcfg.freq + 5000000UL;
  if (fOut > LORA_FREQ_HI) fOut = LORA_FREQ_HI;
  if (!freqAdjust(&fOut)) return;
  uint32_t fwd = 0, fail = 0, tDraw = 0;

  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress) break;
    if (btn[B_ENTER].evPress) fwd = fail = 0;

    uint8_t buf[256];
    int16_t st = e22.receive(buf, 0, 300);
    if (st == RADIOLIB_ERR_NONE) {
      size_t len = e22.getPacketLength();
      e22.setFrequency(fOut);
      int16_t ts = e22.transmit(buf, len);
      if (ts == RADIOLIB_ERR_NONE) fwd++; else fail++;
      e22.setFrequency(lcfg.freq);
    }
    if (millis() - tDraw > 200) {
      tDraw = millis();
      char b[28];
      u8g2.clearBuffer();
      drawStatusBar("REPETIDOR LORA", false);
      u8g2.setFont(u8g2_font_6x10_tr);
      snprintf(b, sizeof b, "%.1f -> %.1f MHz", lcfg.freq / 1000000.0f, fOut / 1000000.0f);
      u8g2.drawStr(2, 23, b);
      snprintf(b, sizeof b, "Reenviados %lu  x%lu", (unsigned long)fwd, (unsigned long)fail);
      u8g2.drawStr(2, 35, b);
      u8g2.drawStr(2, 63, "ENTER:reset BACK");
      u8g2.sendBuffer();
    }
  }
  loraApply();
  needRedraw = true;
}

// ---- Mensajeria LoRa entre nodos (chat con confirmacion de entrega) ----
// Paquetes propios (usan la config actual del E22: frecuencia, SF, BW, sync...):
//   "S3LM" + seq(2) + largo nombre(1) + nombre + texto     mensaje
//   "S3LA" + seq(2) + largo nombre(1) + nombre             confirmacion (ACK)
// Cada mensaje se reintenta hasta 3 veces esperando su ACK 1,5 s. Compatible con
// heltec_e22_echo.ino (contesta los ACK y manda mensajes escritos en su monitor serie: "m hola").
// Recepcion sin bloquear: startReceive() + bandera DIO1 (asi los botones responden siempre).
constexpr uint8_t LM_MAX = 7;
char     lmLines[LM_MAX][26];
uint8_t  lmCount = 0;
uint16_t lmSeq = 0, lmPending = 0;
bool     lmAcked = false;
int8_t   lmAckRssi = 0;

void lmAdd(const char* s) {
  if (lmCount == LM_MAX) { for (uint8_t i = 1; i < LM_MAX; i++) memcpy(lmLines[i - 1], lmLines[i], sizeof lmLines[0]); lmCount--; }
  snprintf(lmLines[lmCount++], sizeof lmLines[0], "%s", s);
}

size_t lmBuild(uint8_t* b, char type, uint16_t seq, const char* text) {
  memcpy(b, "S3L", 3);
  b[3] = type;
  memcpy(b + 4, &seq, 2);
  uint8_t nl = min<size_t>(strlen(devName), 16);
  b[6] = nl;
  memcpy(b + 7, devName, nl);
  size_t n = 7 + nl;
  if (text) { size_t tl = min<size_t>(strlen(text), 200); memcpy(b + n, text, tl); n += tl; }
  return n;
}

// Procesa un paquete recibido: guarda mensajes (y contesta el ACK) o marca el ACK esperado
void lmHandle(const uint8_t* p, size_t len, float rssi) {
  if (len < 7 || memcmp(p, "S3L", 3) != 0) return;
  uint16_t seq;
  memcpy(&seq, p + 4, 2);
  uint8_t nl = p[6];
  if (7 + nl > len) return;
  char from[17];
  snprintf(from, sizeof from, "%.*s", nl, (const char*)p + 7);
  if (p[3] == 'M') {
    char text[201];
    snprintf(text, sizeof text, "%.*s", (int)(len - 7 - nl), (const char*)p + 7 + nl);
    uint8_t ack[32];
    size_t an = lmBuild(ack, 'A', seq, nullptr);
    e22.transmit(ack, an);
    char l[64];
    snprintf(l, sizeof l, "%.8s: %s", from, text);
    lmAdd(l);
    logEvent("LoRa msg de %s (%.0f dBm): %s", from, rssi, text);
    notifyPush("LoRa", l);
  } else if (p[3] == 'A' && seq == lmPending) {
    lmAcked = true;
    lmAckRssi = (int8_t)rssi;
  }
}

// Si llego algo (DIO1 en alto), lo lee, lo procesa y vuelve a escuchar
void lmPoll() {
  if (!digitalRead(PIN_E22_DIO1)) return;
  uint8_t buf[256];
  int16_t st = e22.readData(buf, 0);
  size_t len = e22.getPacketLength();
  float rssi = e22.getRSSI();
  if (st == RADIOLIB_ERR_NONE) lmHandle(buf, min<size_t>(len, 255), rssi);
  e22.startReceive();
}

bool lmSend(const char* text, uint8_t* tries) {
  uint8_t b[256];
  lmSeq++;
  lmPending = lmSeq;
  size_t n = lmBuild(b, 'M', lmSeq, text);
  lmAcked = false;
  for (uint8_t t = 1; t <= 3; t++) {
    *tries = t;
    drawDialog("Enviando...", t > 1 ? "Reintentando" : "", "");
    e22.transmit(b, n);
    e22.startReceive();
    uint32_t t0 = millis();
    while (millis() - t0 < 1500 && !lmAcked) { lmPoll(); delay(2); }
    if (lmAcked) return true;
  }
  return false;
}

void loraMessenger() {
  LoraFg _fg;                                  // toma el E22: pausa la escucha de fondo mientras dura
  if (!loraUp()) return;
  static const char* const KEYS[] = {"ENTER|escribir y enviar", "BACK|salir", "v|= entregado (ACK)",
                                     "x|= sin confirmar"};
  e22.startReceive();
  if (!modeIntro("MENSAJES LORA", KEYS, 4, 1500, "Escuchando")) { e22.standby(); return; }
  static char txt[61] = "";
  uint32_t tDraw = 0;
  uint8_t lastCount = 255;
  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress) break;
    lmPoll();
    if (btn[B_ENTER].evPress) {
      if (textInput("Mensaje LoRa", txt, 60) && txt[0]) {
        uint8_t tries = 0;
        bool ok = lmSend(txt, &tries);
        char l[64];
        if (ok) snprintf(l, sizeof l, "yo: %s v%d", txt, lmAckRssi);
        else    snprintf(l, sizeof l, "yo: %s x", txt);
        lmAdd(l);
        logEvent("LoRa msg enviado (%s, %u intentos): %s", ok ? "entregado" : "sin ACK", tries, txt);
        txt[0] = 0;
      }
      e22.startReceive();
      tDraw = 0;
    }
    if (tDraw == 0 || lastCount != lmCount || millis() - tDraw > 1000) {
      tDraw = millis();
      lastCount = lmCount;
      char b[28];
      u8g2.clearBuffer();
      snprintf(b, sizeof b, "MENSAJES %.1fMHz", lcfg.freq / 1e6f);
      drawStatusBar(b, false);
      u8g2.setFont(u8g2_font_5x7_tr);
      if (!lmCount) {
        u8g2.drawStr(1, 26, "Sin mensajes todavia");
        u8g2.drawStr(1, 36, "ENTER para escribir");
      }
      for (uint8_t i = 0; i < lmCount; i++) u8g2.drawStr(1, 19 + i * 7, lmLines[i]);
      u8g2.sendBuffer();
    }
    delay(2);
  }
  e22.standby();
  loraApply();
  needRedraw = true;
}

// ---- E22: portadora o paquetes LoRa continuos ----
void loraContTx() {
  LoraFg _fg;                                  // toma el E22: pausa la escucha de fondo mientras dura
  static char lm[2][28] = {"Portadora (CW)", "Paquetes LoRa seguidos"};
  int mode = pickMenu("TX CONTINUO E22", lm, 2, 0);
  if (mode < 0) return;
  uint8_t len = 16;
  if (mode == 1 && !numAdjust("BYTES POR PAQUETE", &len, 1, 255, false)) return;
  int32_t limit = txAskTimeout();
  if (limit < 0 || !txConfirmAntenna()) return;
  if (!loraUp()) return;
  uint32_t freq = lcfg.freq;
  bool txOn = true;
  uint32_t t0 = millis(), tDraw = 0, pkts = 0, fails = 0;
  uint8_t buf[255];
  for (uint16_t i = 0; i < sizeof buf; i++) buf[i] = 'A' + i % 26;
  float toaMs = e22.getTimeOnAir(len) / 1000.0f;
  auto startTx = [&]() {
    e22.setFrequency(freq);                  // Hz (RadioLib 8)
    if (mode == 0) e22.transmitDirect();
  };
  auto stopTx = [&]() { e22.standby(); };
  startTx();
  logEvent("TX continuo E22 %s %.1fMHz %+ddBm", mode ? "paquetes" : "CW", freq / 1e6f, lcfg.power);
  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress) break;
    if (limit > 0 && millis() - t0 >= (uint32_t)limit) { popup("Tiempo cumplido", "TX detenido", 1500); break; }
    if (btn[B_ENTER].evPress) { if (txOn) stopTx(); else startTx(); txOn = !txOn; tDraw = 0; }
    int dir = btn[B_UP].evStep ? 1 : btn[B_DOWN].evStep ? -1 : 0;
    if (dir) {                                 // +-100 kHz (1 MHz si se mantiene)
      uint32_t st = (millis() - btn[dir > 0 ? B_UP : B_DOWN].tDown > 1500) ? 1000000UL : 100000UL;
      freq = constrain((int64_t)freq + dir * (int64_t)st, (int64_t)LORA_FREQ_LO, (int64_t)LORA_FREQ_HI);
      if (txOn) { stopTx(); startTx(); }
      tDraw = 0;
    }
    if (txOn && mode == 1) {                   // un paquete por vuelta (transmit bloquea el tiempo en aire)
      memcpy(buf, &pkts, 4);
      if (e22.transmit(buf, len) == RADIOLIB_ERR_NONE) pkts++; else fails++;
    }
    if (tDraw == 0 || millis() - tDraw > 250) {
      tDraw = millis();
      char l1[26], l2[26], l3[30];
      snprintf(l1, sizeof l1, "%.1f MHz", freq / 1e6f);
      snprintf(l2, sizeof l2, "%+ddBm ~%.0fdBm %s", lcfg.power, e22OutDbm(lcfg.power), mode ? "" : "CW");
      if (mode) snprintf(l3, sizeof l3, "%lu paq x%lu  %ub %.0fms", (unsigned long)pkts, (unsigned long)fails, len, toaMs);
      else      snprintf(l3, sizeof l3, "SF%u %s (no aplica a CW)", lcfg.sf, LORA_BW_LBL[lcfg.bwIdx]);
      txDraw("TX CONTINUO E22", l1, l2, l3, txOn, t0, limit);
    }
    if (mode == 0 || !txOn) delay(5);
  }
  stopTx();
  loraApply();                                 // vuelve a la frecuencia/config guardada
  logEvent("TX continuo E22 detenido (%lu paquetes)", (unsigned long)pkts);
  needRedraw = true;
}

// ---- Submenu dedicado: Radio > LoRa E22 ----
void loraMenu() {
  static char labels[8][28];
  uint8_t sel = 0;
  while (true) {
    snprintf(labels[0], 28, "Config (%.1fMHz)", lcfg.freq / 1000000.0f);
    strcpy(labels[1], "Espectro 850-930MHz");
    strcpy(labels[2], "Enlace (con Heltec)");
    strcpy(labels[3], "Sniffer");
    strcpy(labels[4], "Repetidor");
    strcpy(labels[5], "Mensajes (chat)");
    strcpy(labels[6], "TX continuo (debug)");
    strcpy(labels[7], "Diagnostico SPI");
    int r = pickMenu("RADIO: LoRa E22", labels, 8, sel);
    if (r < 0) return;
    sel = r;
    switch (r) {
      case 0: loraConfigMenu(); break;
      case 1: loraSpectrum(); break;
      case 2: loraLink(); break;
      case 3: loraSniffer(); break;
      case 4: loraRepeater(); break;
      case 5: loraMessenger(); break;
      case 6: loraContTx(); break;
      case 7: go(SCR_SPI); return;
    }
  }
}

void go(uint8_t s) {
  screen = (Screen)s;
  needRedraw = true;
  if (s == SCR_I2C) i2cScan();
  if (s == SCR_NRF) nrfTest();
  if (s == SCR_SPI) spiDiag();
  if (s == SCR_OTA) otaCheck();
}

// ---- Apagar: deep sleep, despierta con ENTER (GPIO18) ----
void goToSleep() {
  for (uint8_t i = 0; i < N_ITEMS; i++) setSwitch(i, false);

  u8g2.clearBuffer();
  u8g2.setFont(u8g2_font_6x12_tr);
  u8g2.drawStr(2, 24, "Durmiendo...");
  u8g2.setFont(u8g2_font_6x10_tr);
  u8g2.drawStr(2, 44, "ENTER para despertar");
  u8g2.sendBuffer();
  delay(1200);

  u8g2.setPowerSave(1);                       // apaga el panel OLED
  waitRelease(btn[B_ENTER].pin, 3000);        // si sigue apretado, despertaria al instante
  delay(50);

  // Mantener los load switches en OFF durante el sleep
  for (uint8_t i = 0; i < N_ITEMS; i++) gpio_hold_en((gpio_num_t)items[i].pin);
  gpio_deep_sleep_hold_en();

  esp_sleep_enable_ext0_wakeup((gpio_num_t)btn[B_ENTER].pin, 0);   // despierta con nivel bajo
  Serial.println("Deep sleep");
  Serial.flush();
  esp_deep_sleep_start();
}

// ---- Demo de los widgets (barra de progreso, confirmacion, teclado y aviso) ----
void uiDemo() {
  for (uint8_t p = 0; p <= 100; p += 5) {
    u8g2.clearBuffer();
    drawStatusBar("PRUEBA DE UI", false);
    u8g2.setFont(u8g2_font_6x10_tr);
    u8g2.drawStr(2, 28, "Barra de progreso");
    drawProgress(4, 34, 120, 12, p);
    char t[8];
    snprintf(t, sizeof t, "%u%%", (unsigned)p);
    u8g2.drawStr(64 - u8g2.getStrWidth(t) / 2, 60, t);
    u8g2.sendBuffer();
    delay(60);
  }
  if (confirm("Probar el teclado?", "")) {
    char tmp[17] = "";
    if (textInput("Escribe algo", tmp, 16)) popup("Escribiste:", tmp, 4000);
  }
  needRedraw = true;
}

// ======================= Iconos (bitmaps XBM) =======================
// Disenados pixel a pixel (16x16 las categorias, 8x8 las opciones) y convertidos a XBM.
// Se dibujan con drawXBMP en modo transparente (setBitmapMode(1) en setup), asi sirven sobre
// fondo normal o invertido (categoria seleccionada).
static const uint8_t ICO16_ENERGY[] PROGMEM = {0x00, 0x7F, 0x80, 0x3F, 0xC0, 0x1F, 0xE0, 0x0F, 0xF0, 0x07, 0xF8, 0x03, 0xFC, 0x3F, 0xFE, 0x1F, 0xC0, 0x0F, 0xE0, 0x07, 0xF0, 0x03, 0xF8, 0x00, 0x3C, 0x00, 0x0E, 0x00, 0x03, 0x00, 0x00, 0x00};
static const uint8_t ICO16_RADIO[] PROGMEM = {0x00, 0x00, 0x04, 0x20, 0x12, 0x48, 0x89, 0x91, 0xC9, 0x93, 0xC9, 0x93, 0x92, 0x49, 0x84, 0x21, 0x80, 0x01, 0xC0, 0x03, 0x40, 0x02, 0x60, 0x06, 0x20, 0x04, 0x30, 0x0C, 0x10, 0x08, 0xF8, 0x1F};
static const uint8_t ICO16_TOOLS[] PROGMEM = {0x00, 0x3C, 0x00, 0x66, 0x00, 0x63, 0x00, 0x71, 0x00, 0x19, 0x80, 0x09, 0xC0, 0x0D, 0xE0, 0x06, 0x70, 0x03, 0xB8, 0x01, 0xDC, 0x00, 0x6E, 0x00, 0x33, 0x00, 0x19, 0x00, 0x0D, 0x00, 0x06, 0x00};
static const uint8_t ICO16_NET[] PROGMEM = {0xE0, 0x07, 0x98, 0x19, 0x44, 0x22, 0x22, 0x44, 0x22, 0x44, 0xFF, 0xFF, 0x21, 0x84, 0x21, 0x84, 0x21, 0x84, 0xFF, 0xFF, 0x22, 0x44, 0x22, 0x44, 0x44, 0x22, 0x98, 0x19, 0xE0, 0x07, 0x00, 0x00};
static const uint8_t ICO16_SYSTEM[] PROGMEM = {0x80, 0x01, 0x98, 0x19, 0xF8, 0x1F, 0xF0, 0x0F, 0x3C, 0x3C, 0x1C, 0x38, 0x8F, 0xF1, 0xCF, 0xF3, 0xCF, 0xF3, 0x8F, 0xF1, 0x1C, 0x38, 0x3C, 0x3C, 0xF0, 0x0F, 0xF8, 0x1F, 0x98, 0x19, 0x80, 0x01};
static const uint8_t ICO8_POWER[] PROGMEM = {0x08, 0x2A, 0x49, 0x49, 0x41, 0x41, 0x22, 0x1C};
static const uint8_t ICO8_BOLT[] PROGMEM = {0x30, 0x18, 0x0C, 0x3E, 0x18, 0x0C, 0x06, 0x01};
static const uint8_t ICO8_TIMER[] PROGMEM = {0x1C, 0x08, 0x3E, 0x49, 0x59, 0x41, 0x3E, 0x00};
static const uint8_t ICO8_RADIO[] PROGMEM = {0x41, 0x55, 0x55, 0x1C, 0x08, 0x08, 0x14, 0x22};
static const uint8_t ICO8_LORA[] PROGMEM = {0x1C, 0x22, 0x5D, 0x22, 0x14, 0x08, 0x14, 0x3E};
static const uint8_t ICO8_BLE[] PROGMEM = {0x08, 0x18, 0x2A, 0x1C, 0x1C, 0x2A, 0x18, 0x08};
static const uint8_t ICO8_WIFI[] PROGMEM = {0x00, 0x3E, 0x41, 0x1C, 0x22, 0x08, 0x08, 0x00};
static const uint8_t ICO8_INFO[] PROGMEM = {0x1C, 0x22, 0x49, 0x41, 0x49, 0x49, 0x22, 0x1C};
static const uint8_t ICO8_BUTTON[] PROGMEM = {0x00, 0x3E, 0x41, 0x5D, 0x5D, 0x41, 0x3E, 0x00};
static const uint8_t ICO8_CHIP[] PROGMEM = {0x2A, 0x7F, 0x22, 0x63, 0x22, 0x7F, 0x2A, 0x00};
static const uint8_t ICO8_THERM[] PROGMEM = {0x0C, 0x2C, 0x0C, 0x2C, 0x0C, 0x1E, 0x1E, 0x0C};
static const uint8_t ICO8_PIN[] PROGMEM = {0x08, 0x08, 0x7F, 0x41, 0x55, 0x55, 0x55, 0xD5};
static const uint8_t ICO8_WAVE[] PROGMEM = {0x00, 0x77, 0x55, 0x55, 0x55, 0xDD, 0x00, 0x00};
static const uint8_t ICO8_METER[] PROGMEM = {0x1C, 0x22, 0x49, 0x51, 0x61, 0x7F, 0x00, 0x00};
static const uint8_t ICO8_EYE[] PROGMEM = {0x00, 0x1C, 0x22, 0x49, 0x5D, 0x22, 0x1C, 0x00};
static const uint8_t ICO8_LIST[] PROGMEM = {0x7B, 0x00, 0x7B, 0x00, 0x7B, 0x00, 0x7B, 0x00};
static const uint8_t ICO8_DOWN[] PROGMEM = {0x08, 0x08, 0x08, 0x49, 0x2A, 0x1C, 0x08, 0x7F};
static const uint8_t ICO8_KEY[] PROGMEM = {0x06, 0x09, 0xF9, 0xA6, 0x00, 0x00, 0x00, 0x00};
static const uint8_t ICO8_LOCK[] PROGMEM = {0x1C, 0x22, 0x22, 0x7F, 0x41, 0x49, 0x41, 0x7F};
static const uint8_t ICO8_WEB[] PROGMEM = {0x1C, 0x2A, 0x7F, 0x49, 0x7F, 0x2A, 0x1C, 0x00};
static const uint8_t ICO8_CLOCK[] PROGMEM = {0x1C, 0x2A, 0x49, 0x39, 0x41, 0x22, 0x1C, 0x00};
static const uint8_t ICO8_CLOUD[] PROGMEM = {0x00, 0x0C, 0x32, 0x41, 0x81, 0x7E, 0x00, 0x00};
static const uint8_t ICO8_GEAR[] PROGMEM = {0x14, 0x3E, 0x63, 0x2A, 0x63, 0x3E, 0x14, 0x00};
static const uint8_t ICO8_SUN[] PROGMEM = {0x49, 0x22, 0x1C, 0x5D, 0x1C, 0x22, 0x49, 0x00};
static const uint8_t ICO8_FLIP[] PROGMEM = {0x08, 0x1C, 0x2A, 0x08, 0x08, 0x2A, 0x1C, 0x08};
static const uint8_t ICO8_NAME[] PROGMEM = {0xFF, 0x81, 0xAD, 0x81, 0xBD, 0x81, 0xFF, 0x00};
static const uint8_t ICO8_RESET[] PROGMEM = {0x3C, 0x42, 0x01, 0x09, 0x1D, 0x09, 0x42, 0x3C};
static const uint8_t ICO8_MESH[] PROGMEM = {0x41, 0x22, 0x14, 0x08, 0x14, 0x22, 0x41, 0x00};
static const uint8_t ICO8_WARN[] PROGMEM = {0x08, 0x14, 0x14, 0x2A, 0x2A, 0x41, 0x49, 0x7F};
static const uint8_t ICO8_MOON[] PROGMEM = {0x1C, 0x06, 0x03, 0x03, 0x03, 0x06, 0x1C, 0x00};
static const uint8_t ICO8_UP[] PROGMEM = {0x08, 0x1C, 0x2A, 0x49, 0x08, 0x08, 0x08, 0x7F};
static const uint8_t ICO8_BACK[] PROGMEM = {0x04, 0x06, 0x7F, 0x46, 0x44, 0x40, 0x3C, 0x00};
static const uint8_t ICO8_PLUG[] PROGMEM = {0x12, 0x12, 0x3F, 0x3F, 0x1E, 0x0C, 0x0C, 0x0C};
static const uint8_t ICO8_MQTT[] PROGMEM = {0x01, 0x06, 0x08, 0x11, 0x22, 0x24, 0x49, 0x49};
static const uint8_t ICO8_MAIL[] PROGMEM = {0x00, 0x7F, 0x63, 0x55, 0x49, 0x41, 0x7F, 0x00};
static const uint8_t ICO8_SHIELD[] PROGMEM = {0x1C, 0x7F, 0x41, 0x49, 0x5D, 0x22, 0x14, 0x08};
static const uint8_t ICO8_SCREEN[] PROGMEM = {0x7F, 0x41, 0x41, 0x41, 0x7F, 0x08, 0x1C, 0x00};
static const uint8_t ICO8_FOLDER[] PROGMEM = {0x07, 0x79, 0x41, 0x41, 0x41, 0x41, 0x7F, 0x00};
static const uint8_t ICO8_BGRX[] PROGMEM = {0x1C, 0x22, 0x49, 0x08, 0x1C, 0x08, 0x08, 0x1C};
static const uint8_t ICO8_UPDATE[] PROGMEM = {0x08, 0x1C, 0x2A, 0x08, 0x08, 0x41, 0x41, 0x7F};

void iconEnergy(int x, int y) { u8g2.drawXBMP(x, y, 16, 16, ICO16_ENERGY); }   // rayo
void iconRadio(int x, int y)  { u8g2.drawXBMP(x, y, 16, 16, ICO16_RADIO); }    // antena con ondas
void iconTools(int x, int y)  { u8g2.drawXBMP(x, y, 16, 16, ICO16_TOOLS); }    // llave
void iconNet(int x, int y)    { u8g2.drawXBMP(x, y, 16, 16, ICO16_NET); }      // globo
void iconSystem(int x, int y) { u8g2.drawXBMP(x, y, 16, 16, ICO16_SYSTEM); }   // engranaje

// Icono de 8x8 de cada opcion del menu principal (nullptr = sin icono)
const uint8_t* itemIcon(uint8_t id) {
  switch (id) {
    case I_SW0: case I_SW1: case I_NRF_MENU: return ICO8_RADIO;
    case I_SW2:            return ICO8_PLUG;
    case I_SW3: case I_LORA_MENU: return ICO8_LORA;
    case I_SW_ALL:         return ICO8_POWER;
    case I_SWTIMER:        return ICO8_TIMER;
    case I_BLE_MENU:       return ICO8_BLE;
    case I_WIFITOOL_MENU: case I_WIFI_STAT: return ICO8_WIFI;
    case I_INFO: case I_ABOUT: return ICO8_INFO;
    case I_BTN_TEST:       return ICO8_BUTTON;
    case I_I2C:            return ICO8_CHIP;
    case I_I2C_SENS:       return ICO8_THERM;
    case I_GPIO:           return ICO8_PIN;
    case I_PWM:            return ICO8_WAVE;
    case I_FREQ:           return ICO8_METER;
    case I_UI_DEMO: case I_WIFI_SCAN: return ICO8_EYE;
    case I_OTA:            return ICO8_DOWN;
    case I_WIFI_SAVED: case I_LOG: return ICO8_LIST;
    case I_WIFI_MANUAL: case I_PIN: return ICO8_KEY;
    case I_WIFI_AUTO: case I_RESET_CFG: return ICO8_RESET;
    case I_TZ:             return ICO8_CLOCK;
    case I_OTA_URL: case I_PORTAL: return ICO8_WEB;
    case I_OTA_REVERT:     return ICO8_BACK;
    case I_CLOCK:          return ICO8_CLOUD;
    case I_MQTT:           return ICO8_MQTT;
    case I_BRIGHT:         return ICO8_SUN;
    case I_AUTOSLEEP:      return ICO8_MOON;
    case I_FLIP:           return ICO8_FLIP;
    case I_DEVNAME:        return ICO8_NAME;
    case I_POWER:          return ICO8_BOLT;
    case I_LOCK:           return ICO8_LOCK;
    case I_CRASH:          return ICO8_WARN;
    case I_MESH:           return ICO8_MESH;
    case I_POWEROFF:       return ICO8_POWER;
    case I_INBOX:          return ICO8_MAIL;
    case I_BGRX:           return ICO8_BGRX;
    case I_SUB_DISPLAY:    return ICO8_SCREEN;
    case I_SUB_SEC:        return ICO8_SHIELD;
    case I_SUB_UPDATE:     return ICO8_UPDATE;
    case I_SUB_DIAG:       return ICO8_FOLDER;
    default:               return nullptr;
  }
}

// ======================= Categorias y opciones =======================
const MenuItem MI_ENERGY[] = {{"NRF24L #1", I_SW0}, {"NRF24L #2", I_SW1}, {"USB Host", I_SW2},
                              {"E22-900M30S", I_SW3}, {"Todos OFF", I_SW_ALL}, {"Temporizadores", I_SWTIMER},
                              {"Perfil energia", I_POWER}, {"Apagar", I_POWEROFF}};
const MenuItem MI_RADIO[]  = {{"nRF24", I_NRF_MENU}, {"LoRa E22", I_LORA_MENU},     // cada uno abre su submenu
                              {"BLE", I_BLE_MENU}, {"WiFi 2.4GHz", I_WIFITOOL_MENU},
                              {"Bandeja", I_INBOX}, {"Segundo plano", I_BGRX}};
const MenuItem MI_TOOLS[]  = {{"Sensores I2C", I_I2C_SENS}, {"Escaneo I2C", I_I2C},
                              {"Probador GPIO", I_GPIO}, {"Generador PWM", I_PWM},
                              {"Frecuencimetro", I_FREQ}, {"Reloj y clima", I_CLOCK}};
const MenuItem MI_NET[]    = {{"Estado WiFi", I_WIFI_STAT}, {"Buscar redes", I_WIFI_SCAN},
                              {"Redes guardadas", I_WIFI_SAVED}, {"Red oculta", I_WIFI_MANUAL},
                              {"WiFi auto", I_WIFI_AUTO}, {"Portal web", I_PORTAL}, {"MQTT", I_MQTT}};
const MenuItem MI_SYSTEM[] = {{"Pantalla", I_SUB_DISPLAY}, {"Nombre equipo", I_DEVNAME}, {"Zona horaria", I_TZ},
                              {"Seguridad", I_SUB_SEC}, {"Actualizar", I_SUB_UPDATE}, {"Diagnostico", I_SUB_DIAG},
                              {"Restaurar", I_RESET_CFG}, {"Acerca de", I_ABOUT}};

// Submenus de Sistema (se abren con subMenu())
const MenuItem SUB_DISPLAY[] = {{"Brillo", I_BRIGHT}, {"Auto-sleep", I_AUTOSLEEP}, {"Girar 180", I_FLIP}};
const MenuItem SUB_SEC[]     = {{"PIN de bloqueo", I_PIN}, {"Bloquear ahora", I_LOCK}};
const MenuItem SUB_UPDATE[]  = {{"Buscar update", I_OTA}, {"Servidor OTA", I_OTA_URL}, {"Version previa", I_OTA_REVERT},
                                {"Arrancar Mesh", I_MESH}};
const MenuItem SUB_DIAG[]    = {{"Info sistema", I_INFO}, {"Registro", I_LOG}, {"Ultimo error", I_CRASH},
                                {"Test botones", I_BTN_TEST}, {"Prueba de UI", I_UI_DEMO}};
const Category CATS[] = {
  {"Energia",      MI_ENERGY, sizeof(MI_ENERGY) / sizeof(MI_ENERGY[0]), iconEnergy},
  {"Radio",        MI_RADIO,  sizeof(MI_RADIO)  / sizeof(MI_RADIO[0]),  iconRadio},
  {"Herramientas", MI_TOOLS,  sizeof(MI_TOOLS)  / sizeof(MI_TOOLS[0]),  iconTools},
  {"Red",          MI_NET,    sizeof(MI_NET)    / sizeof(MI_NET[0]),    iconNet},
  {"Sistema",      MI_SYSTEM, sizeof(MI_SYSTEM) / sizeof(MI_SYSTEM[0]), iconSystem},
};
constexpr uint8_t N_CATS = sizeof(CATS) / sizeof(CATS[0]);

// Texto de valor que se muestra a la derecha de cada opcion
void itemValue(uint8_t id, char* v) {
  v[0] = 0;
  if (id >= I_SW0 && id <= I_SW3) {            // "*" = tiene temporizador
    snprintf(v, 8, "%s%s", items[id - I_SW0].on ? "ON" : "OFF", swTimers[id - I_SW0].mode ? "*" : "");
    return;
  }
  switch (id) {
    case I_BRIGHT:    snprintf(v, 12, "%d/5", cfg.bright + 1); break;
    case I_AUTOSLEEP: strcpy(v, AUTO_SLEEP_LBL[cfg.autoSleep]); break;
    case I_FLIP:      strcpy(v, cfg.flip ? "Si" : "No"); break;
    case I_DEVNAME:   snprintf(v, 7, "%s", devName); break;     // se muestran 6 caracteres
    case I_WIFI_STAT:
      if (WiFi.status() == WL_CONNECTED) snprintf(v, 8, "%s", WiFi.SSID().c_str()); else strcpy(v, "Sin red");
      break;
    case I_WIFI_SAVED: snprintf(v, 8, "%u/5", savedCount); break;
    case I_WIFI_AUTO:  strcpy(v, cfg.wifiAuto ? "Si" : "No"); break;
    case I_TZ:         snprintf(v, 8, "%s", TZS[cfg.tz].name); break;
    case I_OTA_URL:    strcpy(v, otaUrl[0] ? "Ok" : "Falta"); break;
    case I_POWER:      { const char* const P[3] = {"Normal", "Ahorro", "Max"}; strcpy(v, P[cfg.power % 3]); break; }
    case I_PIN:        strcpy(v, pinIsSet() ? "Si" : "No"); break;
    case I_MESH:       strcpy(v, meshAvailable() ? "Inst." : "-"); break;
    case I_MQTT:       strcpy(v, !mqttCfg.en ? "Off" : mqttConnected() ? "On" : "..."); break;
    case I_INBOX:      if (notifyUnread()) snprintf(v, 8, "%u new", notifyUnread()); break;
    case I_BGRX:       strcpy(v, bgLoraOn && bgEspNowOn ? "L+E" : bgLoraOn ? "LoRa" : bgEspNowOn ? "ESPN" : "Off"); break;
    case I_PORTAL:     strcpy(v, portalActive() ? "On" : "Off"); break;
    case I_SUB_DISPLAY: case I_SUB_SEC: case I_SUB_UPDATE: case I_SUB_DIAG: strcpy(v, ">"); break;
    default: break;
  }
}

// ======================= Dibujo de pantallas =======================
void drawHome() {
  drawStatusBar(CATS[cat].name, true);

  // Franja de categorias (estilo PSP): la seleccionada va rellena si el foco esta en la franja
  for (uint8_t c = 0; c < N_CATS; c++) {
    int x = 8 + c * 23, y = 13;
    bool sel = (c == cat);
    if (sel && focus == FOCUS_CAT) {
      u8g2.drawRBox(x - 2, y - 1, 20, 18, 3);
      u8g2.setDrawColor(0);
    } else if (sel) {
      u8g2.drawRFrame(x - 2, y - 1, 20, 18, 3);
    }
    CATS[c].icon(x, y);
    u8g2.setDrawColor(1);
  }
  if (focus == FOCUS_CAT) {                            // flechas: UP/DOWN mueven entre categorias
    u8g2.drawTriangle(0, 21, 3, 17, 3, 25);
    u8g2.drawTriangle(127, 21, 124, 17, 124, 25);
  }

  // Lista de opciones de la categoria (3 filas visibles con scroll), cada una con su icono
  const Category &C = CATS[cat];
  uint8_t n = C.count;
  uint8_t s = listSel[cat];
  uint8_t top = (s >= 3) ? s - 2 : 0;
  bool scroll = n > 3;
  u8g2.setFont(u8g2_font_6x10_tr);
  for (uint8_t r = 0; r < 3 && top + r < n; r++) {
    uint8_t i = top + r;
    int by = 31 + r * 11;
    bool hl = (focus == FOCUS_LIST && i == s);
    if (hl) {
      u8g2.drawRBox(0, by, scroll ? 124 : 128, 11, 2);
      u8g2.setDrawColor(0);
    }
    const uint8_t* ic = itemIcon(C.items[i].id);
    if (ic) u8g2.drawXBMP(2, by + 2, 8, 8, ic);
    u8g2.drawStr(13, by + 9, C.items[i].label);
    char val[12];
    itemValue(C.items[i].id, val);
    if (val[0]) {
      u8g2.setFont(u8g2_font_5x7_tr);                 // valores en letra chica: mas espacio para el nombre
      u8g2.drawStr((scroll ? 122 : 125) - u8g2.getStrWidth(val), by + 8, val);
      u8g2.setFont(u8g2_font_6x10_tr);
    }
    u8g2.setDrawColor(1);
  }
  if (scroll) {                                       // barra de scroll
    u8g2.drawVLine(127, 31, 33);
    int h = 33 * 3 / n;
    if (h < 5) h = 5;
    int y = 31 + (33 - h) * s / (n - 1);
    u8g2.drawBox(125, y, 3, h);
  }
}

void drawInfo() {
  char b[28];
  drawStatusBar("INFO SISTEMA", false);
  u8g2.setFont(u8g2_font_6x10_tr);
  snprintf(b, sizeof b, "%s r%d %luMHz", ESP.getChipModel(), (int)ESP.getChipRevision(), (unsigned long)ESP.getCpuFreqMHz());
  u8g2.drawStr(0, 23, b);
  snprintf(b, sizeof b, "Flash %luMB PSRAM %luMB", (unsigned long)(ESP.getFlashChipSize() >> 20),
           (unsigned long)(ESP.getPsramSize() >> 20));
  u8g2.drawStr(0, 33, b);
  snprintf(b, sizeof b, "Heap %luKB Temp %.1fC", (unsigned long)(ESP.getFreeHeap() >> 10), temperatureRead());
  u8g2.drawStr(0, 43, b);
  snprintf(b, sizeof b, "Activo: %lu s", (unsigned long)(millis() / 1000));
  u8g2.drawStr(0, 53, b);
  snprintf(b, sizeof b, "Reset: %s", resetReason());
  u8g2.drawStr(0, 63, b);
}

void drawBtnTest() {
  const char* names[N_BTN] = {"UP", "DOWN", "ENTER", "BACK"};
  drawStatusBar("BOTONES: BACK 1s", false);
  u8g2.setFont(u8g2_font_6x12_tr);
  for (uint8_t i = 0; i < N_BTN; i++) {
    int y = 26 + i * 12;
    char b[16];
    const char* st = btn[i].state ? "PRES" : "---";
    snprintf(b, sizeof b, "%s (G%u)", names[i], btn[i].pin);
    if (btn[i].state) {
      u8g2.drawBox(0, y - 10, 128, 12);
      u8g2.setDrawColor(0);
    }
    u8g2.drawStr(2, y, b);
    u8g2.drawStr(126 - u8g2.getStrWidth(st), y, st);
    u8g2.setDrawColor(1);
  }
}

void drawI2C() {
  char b[28];
  drawStatusBar("ESCANEO I2C", false);
  u8g2.setFont(u8g2_font_6x10_tr);
  if (i2cCount == 0) u8g2.drawStr(2, 33, "Sin dispositivos");
  for (uint8_t i = 0; i < i2cCount; i++) {
    snprintf(b, sizeof b, "0x%02X", i2cFound[i]);
    u8g2.drawStr(2 + (i % 4) * 31, 23 + (i / 4) * 10, b);
  }
  u8g2.drawStr(2, 63, "ENTER: reescanear");
}

void drawNrf() {
  drawStatusBar("TEST NRF24L", false);
  u8g2.setFont(u8g2_font_6x10_tr);
  u8g2.drawStr(2, 23, "#1:");
  u8g2.drawStr(2, 33, nrfMsg[0]);
  u8g2.drawStr(2, 43, "#2:");
  u8g2.drawStr(2, 53, nrfMsg[1]);
  u8g2.drawStr(2, 63, "ENTER: repetir");
}

void drawSpi() {
  drawStatusBar("DIAGNOSTICO SPI", false);
  u8g2.setFont(u8g2_font_6x10_tr);
  for (uint8_t i = 0; i < 4; i++) u8g2.drawStr(2, 23 + i * 10, spiMsg[i]);
  u8g2.drawStr(2, 63, "ENTER: repetir");
}

void drawWifi() {
  char b[40];
  drawStatusBar("WIFI", false);
  u8g2.setFont(u8g2_font_6x10_tr);
  if (WiFi.status() == WL_CONNECTED) {
    snprintf(b, sizeof b, "%.21s", WiFi.SSID().c_str());
    u8g2.drawStr(0, 23, b);
    snprintf(b, sizeof b, "IP %s", WiFi.localIP().toString().c_str());
    u8g2.drawStr(0, 33, b);
    snprintf(b, sizeof b, "%ddBm  Canal %d", (int)WiFi.RSSI(), (int)WiFi.channel());
    u8g2.drawStr(0, 43, b);
    if (timeValid()) {
      struct tm tmv;
      time_t nowT = time(nullptr);
      localtime_r(&nowT, &tmv);
      snprintf(b, sizeof b, "%02d:%02d:%02d NTP %s", tmv.tm_hour, tmv.tm_min, tmv.tm_sec, TZS[cfg.tz].name);
    } else {
      strcpy(b, "Hora: sincronizando");
    }
    u8g2.drawStr(0, 53, b);
    u8g2.drawStr(0, 63, "ENTER: desconectar");
  } else {
    u8g2.drawStr(0, 23, "Sin conexion");
    snprintf(b, sizeof b, "Guardadas: %u", savedCount);
    u8g2.drawStr(0, 33, b);
    const char* a = wifiUserOff ? "WiFi apagado" : !cfg.wifiAuto ? "Auto: desactivado"
                  : savedCount == 0 ? "Sin redes guardadas"
                  : autoState == 1 ? "Buscando redes..." : autoState == 2 ? "Conectando..." : "Esperando reintento";
    u8g2.drawStr(0, 43, a);
    u8g2.drawStr(0, 63, "ENTER: conectar");
  }
}

void drawOta() {
  char b[40];
  drawStatusBar("ACTUALIZAR OTA", false);
  u8g2.setFont(u8g2_font_6x10_tr);
  snprintf(b, sizeof b, "Actual: %s", OS_VERSION);
  u8g2.drawStr(0, 22, b);
  if (otaState == OTA_ERR || otaState == OTA_NONE) {
    u8g2.drawStr(0, 32, otaMsg[0] ? otaMsg : "Sin datos");
  } else {
    snprintf(b, sizeof b, "Nueva:  %s (%luKB)", ota.ver, (unsigned long)(ota.size >> 10));
    u8g2.drawStr(0, 32, b);
    u8g2.drawStr(0, 42, otaState == OTA_NEW ? "Hay actualizacion!" : otaState == OTA_SAME ? "Estas al dia" : "Version mas antigua");
  }
  const esp_partition_t* run = esp_ota_get_running_partition();
  const esp_partition_t* nxt = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, otaTargetLabel());
#ifdef CONFIG_APP_ROLLBACK_ENABLE
  const char* rb = "ON";
#else
  const char* rb = "app";
#endif
  snprintf(b, sizeof b, "%s>%s RB:%s%s", run ? run->label : "?", nxt ? nxt->label : "?", rb, otaPending ? " PRUEBA" : "");
  u8g2.drawStr(0, 52, b);
  u8g2.drawStr(0, 63, otaState == OTA_NEW ? "ENTER:instalar BACK" : otaState == OTA_ERR || otaState == OTA_NONE ? "ENTER:reintentar BACK" : "ENTER:reinstalar BACK");
}

void draw() {
  u8g2.clearBuffer();
  switch (screen) {
    case SCR_HOME:    drawHome(); break;
    case SCR_INFO:    drawInfo(); break;
    case SCR_BTNTEST: drawBtnTest(); break;
    case SCR_I2C:     drawI2C(); break;
    case SCR_NRF:     drawNrf(); break;
    case SCR_SPI:     drawSpi(); break;
    case SCR_WIFI:    drawWifi(); break;
    case SCR_OTA:     drawOta(); break;
  }
  u8g2.sendBuffer();
}

// ======================= Ejecucion de opciones =======================
// Submenu con los mismos items del menu principal (valor a la derecha de cada uno)
void runItem(uint8_t id);
void subMenu(const char* title, const MenuItem* list, uint8_t n) {
  static char labels[8][28];
  uint8_t sel = 0;
  while (true) {
    for (uint8_t i = 0; i < n && i < 8; i++) {
      char v[12];
      itemValue(list[i].id, v);
      snprintf(labels[i], 28, "%-14.14s %6s", list[i].label, v);
    }
    int r = pickMenu(title, labels, n, sel);
    if (r < 0) return;
    sel = r;
    runItem(list[r].id);
    if (screen != SCR_HOME) return;            // abrio una pantalla "clasica": se muestra al salir
  }
}

void runItem(uint8_t id) {
  if (id >= I_SW0 && id <= I_SW3) {
    uint8_t k = id - I_SW0;
    setSwitch(k, !items[k].on);
    return;
  }
  switch (id) {
    case I_SW_ALL:    for (uint8_t k = 0; k < N_ITEMS; k++) setSwitch(k, false); break;
    case I_NRF_MENU:  nrfMenu(); break;
    case I_LORA_MENU: loraMenu(); break;
    case I_BLE_MENU:  bleMenu(); break;
    case I_WIFITOOL_MENU: wifiToolsMenu(); break;
    case I_INFO:     go(SCR_INFO); break;
    case I_BTN_TEST:  go(SCR_BTNTEST); break;
    case I_I2C:       go(SCR_I2C); break;
    case I_UI_DEMO:   uiDemo(); break;
    case I_WIFI_STAT: go(SCR_WIFI); break;
    case I_WIFI_SCAN: wifiScanMenu(); break;
    case I_WIFI_SAVED: wifiSavedMenu(); break;
    case I_WIFI_MANUAL: wifiManual(); break;
    case I_WIFI_AUTO: cfg.wifiAuto = !cfg.wifiAuto; if (cfg.wifiAuto) wifiUserOff = false; saveCfg(); break;
    case I_TZ:        cfg.tz = (cfg.tz + 1) % N_TZ; applyTz(); saveCfg(); break;
    case I_OTA:       go(SCR_OTA); break;
    case I_OTA_URL: {
      char tmp[97];
      strncpy(tmp, otaUrl, sizeof tmp - 1);
      tmp[sizeof tmp - 1] = 0;
      if (textInput("URL del manifest", tmp, 96)) { strcpy(otaUrl, tmp); saveCfg(); }
      break;
    }
    case I_OTA_REVERT: otaRevert(); break;
    case I_PORTAL:    portalMenu(); break;
    case I_I2C_SENS:  i2cSensors(); break;
    case I_GPIO:      gpioTester(); break;
    case I_PWM:       pwmGenerator(); break;
    case I_FREQ:      freqMeter(); break;
    case I_SWTIMER:   swTimersMenu(); break;
    case I_POWER:     cfg.power = (cfg.power + 1) % 3; applyPower(); saveCfg(); logEvent("Perfil de energia: %u", cfg.power); break;
    case I_PIN:       pinMenu(); break;
    case I_LOCK:      if (pinIsSet()) pinLock("Bloqueado"); else popup("Sin PIN", "Configuralo primero", 0); break;
    case I_LOG:       logViewer(); break;
    case I_CRASH:     crashShowLast(); break;
    case I_MESH:
      if (!meshAvailable()) popup("Meshtastic no", "esta instalado", 0);
      else if (confirm("Arrancar Meshtastic?", "BACK al encender vuelve")) { pinLock("Meshtastic"); bootMeshtastic(); }
      break;
    case I_MQTT:      mqttMenu(); break;
    case I_INBOX:     inboxView(); break;
    case I_BGRX:      bgMenu(); break;
    case I_SUB_DISPLAY: subMenu("PANTALLA", SUB_DISPLAY, sizeof(SUB_DISPLAY) / sizeof(SUB_DISPLAY[0])); break;
    case I_SUB_SEC:     subMenu("SEGURIDAD", SUB_SEC, sizeof(SUB_SEC) / sizeof(SUB_SEC[0])); break;
    case I_SUB_UPDATE:  subMenu("ACTUALIZAR", SUB_UPDATE, sizeof(SUB_UPDATE) / sizeof(SUB_UPDATE[0])); break;
    case I_SUB_DIAG:    subMenu("DIAGNOSTICO", SUB_DIAG, sizeof(SUB_DIAG) / sizeof(SUB_DIAG[0])); break;
    case I_CLOCK:     clockWeather(); break;

    case I_BRIGHT:    cfg.bright = (cfg.bright + 1) % 5;        applyCfg(); saveCfg(); break;
    case I_AUTOSLEEP: cfg.autoSleep = (cfg.autoSleep + 1) % 4;  saveCfg(); break;
    case I_FLIP:      cfg.flip = !cfg.flip;                     applyCfg(); saveCfg(); break;
    case I_DEVNAME: {
      char tmp[17];
      strncpy(tmp, devName, sizeof tmp - 1);
      tmp[sizeof tmp - 1] = 0;
      if (textInput("Nombre del equipo", tmp, 16) && tmp[0]) {
        strcpy(devName, tmp);
        saveCfg();
      }
      break;
    }
    case I_RESET_CFG:
      if (confirm("Restaurar config?", "Borra los ajustes")) {
        cfg = DEFAULT_CFG;
        strcpy(devName, OS_NAME);
        applyCfg();
        saveCfg();
      }
      break;
    case I_ABOUT: {
      char l1[24], l2[24];
      snprintf(l1, sizeof l1, "%s v%s", OS_NAME, OS_VERSION);
      const esp_partition_t* run = esp_ota_get_running_partition();
      snprintf(l2, sizeof l2, "%.8s  %s", devName, run ? run->label : "?");
      popup(l1, l2, 0);
      break;
    }
    case I_POWEROFF:
      if (confirm("Apagar equipo?", "ENTER lo despierta")) goToSleep();
      break;
    default: break;
  }
}

// ======================= Navegacion =======================
// Foco en categorias: UP = izquierda, DOWN = derecha, ENTER = entrar a la lista
// Foco en la lista:   UP/DOWN = mover, ENTER = ejecutar, BACK = volver a categorias
void handleHome() {
  if (focus == FOCUS_CAT) {
    if (btn[B_UP].evStep)     { cat = (cat + N_CATS - 1) % N_CATS; needRedraw = true; }
    if (btn[B_DOWN].evStep)   { cat = (cat + 1) % N_CATS;           needRedraw = true; }
    if (btn[B_ENTER].evPress) { focus = FOCUS_LIST;                 needRedraw = true; }
  } else {
    uint8_t n = CATS[cat].count;
    uint8_t &s = listSel[cat];
    if (btn[B_UP].evStep)     { s = (s + n - 1) % n; needRedraw = true; }
    if (btn[B_DOWN].evStep)   { s = (s + 1) % n;     needRedraw = true; }
    if (btn[B_ENTER].evPress) { runItem(CATS[cat].items[s].id); needRedraw = true; }
    if (btn[B_BACK].evPress)  { focus = FOCUS_CAT;   needRedraw = true; }
  }
}

// ======================= Arranque =======================
void bootScreen() {
  constexpr uint32_t DUR_MS = 2200;                  // antes eran ~440 ms; ahora se nota el arranque
  uint32_t t0 = millis();
  while (true) {
    uint32_t el = millis() - t0;
    bool done = el >= DUR_MS;
    uint8_t pct = done ? 100 : (uint8_t)(el * 100 / DUR_MS);
    u8g2.clearBuffer();
    u8g2.setFont(u8g2_font_helvB14_tr);
    u8g2.drawStr((128 - u8g2.getStrWidth(OS_NAME)) / 2, 27, OS_NAME);
    u8g2.setFont(u8g2_font_6x10_tr);
    char v[16];
    snprintf(v, sizeof v, "v%s", OS_VERSION);
    u8g2.drawStr((128 - u8g2.getStrWidth(v)) / 2, 40, v);
    drawProgress(14, 48, 100, 10, pct);
    uint8_t nd = (el / 300) % 4;                     // 0..3 puntos: efecto de "cargando"
    char cap[20];
    snprintf(cap, sizeof cap, "Iniciando%.*s", nd, "...");
    u8g2.drawStr((128 - u8g2.getStrWidth("Iniciando...")) / 2, 62, cap);   // centrado fijo: no salta de lugar
    u8g2.sendBuffer();
    if (done) break;
    delay(30);
  }
  delay(200);
}

void setup() {
  Serial.begin(115200);
  logInit();                                   // registro en LittleFS (antes que nada, para anotar el arranque)

  // Load switches en OFF y liberar el "hold" si venimos de deep sleep
  for (uint8_t i = 0; i < N_ITEMS; i++) {
    pinMode(items[i].pin, OUTPUT);
    digitalWrite(items[i].pin, swLevel(i, false));
    gpio_hold_dis((gpio_num_t)items[i].pin);
  }
  gpio_deep_sleep_hold_dis();

  // CS de los otros dispositivos del bus SPI en alto, CE de los NRF24 en bajo
  const uint8_t csPins[] = {PIN_CSN_1, PIN_CSN_2, PIN_NSS_E22};
  for (uint8_t p : csPins) { pinMode(p, OUTPUT); digitalWrite(p, HIGH); }
  const uint8_t cePins[] = {PIN_CE_1, PIN_CE_2};
  for (uint8_t p : cePins) { pinMode(p, OUTPUT); digitalWrite(p, LOW); }
  pinMode(PIN_E22_BUSY, INPUT);

  for (uint8_t i = 0; i < N_BTN; i++) pinMode(btn[i].pin, INPUT_PULLUP);
  for (uint8_t i = 0; i < N_BTN; i++) waitRelease(btn[i].pin, 2000);   // por si se desperto con el boton apretado

  loadCfg();
  applyPower();                                // perfil de energia (frecuencia de CPU)
  otaGuardBoot();                              // si la version es nueva, cuenta el arranque (puede volver atras)
  savedLoad();
  nrfLoad();
  loraLoad();
  swTimersBegin();                             // temporizadores de los switches (horarios diarios en NVS)
  autoT = millis() - 60000;                    // el auto-WiFi arranca de inmediato
  SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI, OLED_CS);
  u8g2.begin();
  u8g2.setBitmapMode(1);                       // iconos XBM transparentes (sirven sobre fondo invertido)
  applyCfg();
  bootScreen();
  crashCheckAtBoot();                          // si se reinicio por un error: lo informa
  pinLock("Al encender");                     // PIN de bloqueo (si hay)
  bootSelector();                              // arranque dual: ENTER S3-OS / BACK Meshtastic (si esta instalado)

  statusTemp = (int)temperatureRead();
  lastActivity = millis();
  mqttBegin();                                 // MQTT en su propia tarea (si esta activado)
  bgBegin();                                   // recepcion LoRa / ESP-NOW en segundo plano (si estaba activada)
  Serial.printf("%s v%s listo (%s) - %s\n", OS_NAME, OS_VERSION, devName, resetReason());
}

void loop() {
  pollButtons();

  switch (screen) {
    case SCR_HOME:
      handleHome();
      break;

    case SCR_INFO:
      if (millis() - tInfo > 500) { tInfo = millis(); needRedraw = true; }
      if (btn[B_BACK].evPress) go(SCR_HOME);
      break;

    case SCR_BTNTEST: {
      uint8_t mask = 0;
      for (uint8_t i = 0; i < N_BTN; i++) if (btn[i].state) mask |= (1 << i);
      if (mask != lastMask) { lastMask = mask; needRedraw = true; }
      if (btn[B_BACK].evLong) go(SCR_HOME);      // BACK se prueba, asi que se sale con pulsacion larga
      break;
    }

    case SCR_I2C:
      if (btn[B_ENTER].evPress) { i2cScan(); needRedraw = true; }
      if (btn[B_BACK].evPress)  go(SCR_HOME);
      break;

    case SCR_NRF:
      if (btn[B_ENTER].evPress) { nrfTest(); needRedraw = true; }
      if (btn[B_BACK].evPress)  go(SCR_HOME);
      break;

    case SCR_SPI:
      if (btn[B_ENTER].evPress) { spiDiag(); needRedraw = true; }
      if (btn[B_BACK].evPress)  go(SCR_HOME);
      break;

    case SCR_WIFI:
      if (millis() - tInfo > 500) { tInfo = millis(); needRedraw = true; }
      if (btn[B_ENTER].evPress) {
        if (WiFi.status() == WL_CONNECTED) wifiDisconnect();
        else if (savedCount) { wifiUserOff = false; cfg.wifiAuto = true; autoState = 0; autoT = millis() - 60000; }
        else popup("Sin redes", "Usa Buscar redes", 2500);
        needRedraw = true;
      }
      if (btn[B_BACK].evPress) go(SCR_HOME);
      break;

    case SCR_OTA:
      if (btn[B_ENTER].evPress) {
        if (otaState == OTA_NEW || otaState == OTA_SAME || otaState == OTA_OLDER) {
          char l1[24];
          snprintf(l1, sizeof l1, "%s v%s?", otaState == OTA_NEW ? "Instalar" : "Reinstalar", ota.ver);
          if (confirm(l1, "No apagues el equipo")) {
            if (otaInstall()) {
              popup("Instalada OK", "Reiniciando...", 1500);
              Serial.flush();
              ESP.restart();
            } else {
              popup("OTA fallo", otaMsg, 0);
            }
          }
        } else {
          otaCheck();
        }
        needRedraw = true;
      }
      if (btn[B_BACK].evPress) go(SCR_HOME);
      break;
  }

  wifiAutoTick();
  otaValidateTick();
  serialCmd();

  // Temperatura de la barra de estado (1 vez por segundo)
  if (millis() - tStatus > 1000) {
    tStatus = millis();
    int t = (int)temperatureRead();
    if (t != statusTemp) { statusTemp = t; needRedraw = true; }
  }

  // Auto-sleep por inactividad
  uint32_t lim = AUTO_SLEEP_MS[cfg.autoSleep];
  if (lim && millis() - lastActivity > lim) goToSleep();

  if (needRedraw) { needRedraw = false; draw(); }
  delay(5);
}
