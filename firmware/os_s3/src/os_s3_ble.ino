// ======================= Fase 3c: BLE (pila NimBLE del core 3.3) =======================
// Parte de S3-OS (va junto a os_s3.ino; el IDE/PlatformIO une todos los .ino en uno).
//
//   Escaner   lista en vivo ordenada por senal (barridos de 1 s), ENTER abre el detalle de un
//             equipo: MAC y tipo, RSSI, potencia TX anunciada, fabricante (ID Bluetooth SIG),
//             primer UUID de servicio, iBeacon, si acepta conexion y cuantas veces se vio.
//   Buscador  desde el detalle, ENTER: RSSI promediado en grande para ubicar fisicamente un equipo
//             (caminar hacia donde sube). Sirve para encontrar un tag, un reloj, un celular...
//   Baliza    el S3-OS se anuncia con su nombre de equipo (Sistema > Nombre equipo), para probar
//             el alcance BLE desde el celular con cualquier app de escaneo.
//
// Solo escucha anuncios publicos (lo mismo que hace cualquier celular); no se conecta a nada.
// La pila BLE se inicia la primera vez que se usa y queda iniciada: reiniciarla en NimBLE
// deja memoria colgada, y no estorba al WiFi (coexisten en el S3).
//
// Ojo con los prototipos automaticos: aqui no se definen clases (el generador de prototipos del
// .ino las confunde); el escaneo usa el callback simple start(seg, funcion).

#include "os_s3.h"                     // tipos y funciones compartidas (para el IntelliSense de VS Code)

constexpr uint8_t  BLE_MAX      = 40;      // equipos recordados en la lista
constexpr uint32_t BLE_STALE_MS = 30000;   // sin verse en 30 s -> se muestra como viejo (---)

BleDev   bleDevs[BLE_MAX];
uint8_t  bleCount = 0;
bool     bleInited = false;
volatile bool bleScanDone = false;

// Algunos IDs de fabricante (Bluetooth SIG "Company Identifiers") que suelen aparecer
const uint16_t BLE_CO_ID[]   = {0x004C, 0x0006, 0x0075, 0x00E0, 0x0059, 0x02E5, 0x0087, 0x000F,
                                0x038F, 0x027D, 0x012D, 0x009E};
const char* const BLE_CO_NM[] = {"Apple", "Microsoft", "Samsung", "Google", "Nordic", "Espressif",
                                 "Garmin", "Broadcom", "Xiaomi", "Huawei", "Sony", "Bose"};
constexpr uint8_t N_BLE_CO = sizeof(BLE_CO_ID) / sizeof(BLE_CO_ID[0]);

const char* bleCompanyName(uint16_t id) {
  for (uint8_t i = 0; i < N_BLE_CO; i++) if (BLE_CO_ID[i] == id) return BLE_CO_NM[i];
  return nullptr;
}

void bleScanDoneCb(BLEScanResults r) {
  (void)r;
  bleScanDone = true;
}

bool bleBegin() {
  if (bleInited) return true;
  drawDialog("Iniciando BLE...", "", "");
  if (!BLEDevice::init(String(devName))) {
    popup("BLE no inicio", "Revisa el monitor", 0);
    return false;
  }
  BLEScan* sc = BLEDevice::getScan();
  sc->setActiveScan(true);                 // pide "scan response": trae el nombre de mas equipos
  sc->setInterval(100);
  sc->setWindow(99);
  bleInited = true;
  Serial.printf("BLE iniciado (NimBLE), direccion propia %s\n", BLEDevice::getAddress().toString().c_str());
  return true;
}

// ---- Sensores BLE: decodifica temperatura/humedad que muchos sensores mandan EN EL ANUNCIO ----
// (no hace falta conectarse ni emparejar). Formatos soportados:
//   ATC1441 y pvvx  firmware alternativo de los termometros Xiaomi LYWSD03MMC (y similares):
//                   service data UUID 0x181A, 13 bytes (ATC) o 15 bytes (pvvx)
//   BTHome v2       service data UUID 0xFCD2 sin cifrar (Shelly, firmwares pvvx/ATC nuevos, etc.)
//   Ruuvi RAWv2     manufacturer data 0x0499, formato 5 (RuuviTag)
// Los Xiaomi con firmware original cifran los datos (MiBeacon): para leerlos hay que flashearles
// el firmware pvvx/ATC (se hace desde el navegador, sin cables).
constexpr uint8_t BLE_SENS_MAX = 12;
BleSensor bleSens[BLE_SENS_MAX];
uint8_t   bleSensCount = 0;
const char* const BLE_SENS_TYPE[] = {"?", "ATC", "pvvx", "BTHome", "Ruuvi"};

BleSensor* bleSensorSlot(const char* mac) {
  for (uint8_t i = 0; i < bleSensCount; i++) if (strcasecmp(bleSens[i].mac, mac) == 0) return &bleSens[i];
  uint8_t k;
  if (bleSensCount < BLE_SENS_MAX) k = bleSensCount++;
  else { k = 0; for (uint8_t i = 1; i < BLE_SENS_MAX; i++) if (bleSens[i].lastSeen < bleSens[k].lastSeen) k = i; }
  BleSensor &s = bleSens[k];
  memset(&s, 0, sizeof s);
  strncpy(s.mac, mac, sizeof s.mac - 1);
  s.temp = s.hum = s.press = NAN;
  s.batt = -1;
  Serial.printf("Sensor BLE nuevo: %s\n", mac);
  return &s;
}

// BTHome v2: [info][id valor][id valor]... Devuelve true si saco algun dato util
bool bleParseBTHome(const uint8_t* p, size_t n, BleSensor &s) {
  if (n < 2 || (p[0] & 0x01)) return false;   // bit 0 = cifrado: no se puede leer
  bool any = false;
  size_t i = 1;
  while (i < n) {
    uint8_t id = p[i++];
    uint8_t sz;
    switch (id) {                              // tamano de cada objeto (solo los conocidos)
      case 0x00: case 0x01: case 0x2E: case 0x2F: case 0x10: case 0x2D: case 0x3A: sz = 1; break;
      case 0x02: case 0x03: case 0x08: case 0x0C: case 0x12: case 0x13: case 0x14: case 0x45: sz = 2; break;
      case 0x04: case 0x05: case 0x0A: case 0x0B: sz = 3; break;
      default: return any;                     // objeto desconocido: no se puede seguir
    }
    if (i + sz > n) break;
    const uint8_t* v = p + i;
    switch (id) {
      case 0x01: s.batt = v[0]; any = true; break;
      case 0x02: s.temp = (int16_t)(v[0] | v[1] << 8) * 0.01f; any = true; break;
      case 0x45: s.temp = (int16_t)(v[0] | v[1] << 8) * 0.1f; any = true; break;
      case 0x03: s.hum = (uint16_t)(v[0] | v[1] << 8) * 0.01f; any = true; break;
      case 0x2E: s.hum = v[0]; any = true; break;
      case 0x04: s.press = (uint32_t)(v[0] | v[1] << 8 | (uint32_t)v[2] << 16) * 0.01f; any = true; break;
      case 0x0C: s.mv = (uint16_t)(v[0] | v[1] << 8); any = true; break;
    }
    i += sz;
  }
  return any;
}

void bleParseSensor(BLEAdvertisedDevice &d) {
  String mac = d.getAddress().toString();
  BleSensor tmp;
  memset(&tmp, 0, sizeof tmp);
  tmp.temp = tmp.hum = tmp.press = NAN;
  tmp.batt = -1;
  uint8_t type = 0;

  int nsd = d.getServiceDataCount();
  for (int i = 0; i < nsd && !type; i++) {
    BLEUUID u = d.getServiceDataUUID(i);
    String sd = d.getServiceData(i);
    const uint8_t* p = (const uint8_t*)sd.c_str();
    size_t n = sd.length();
    if (u.equals(BLEUUID((uint16_t)0x181A))) {
      if (n == 13) {                           // ATC1441: big endian
        tmp.temp = (int16_t)(p[6] << 8 | p[7]) * 0.1f;
        tmp.hum  = p[8];
        tmp.batt = p[9];
        tmp.mv   = (uint16_t)(p[10] << 8 | p[11]);
        type = 1;
      } else if (n >= 15) {                    // pvvx: little endian
        tmp.temp = (int16_t)(p[6] | p[7] << 8) * 0.01f;
        tmp.hum  = (uint16_t)(p[8] | p[9] << 8) * 0.01f;
        tmp.mv   = (uint16_t)(p[10] | p[11] << 8);
        tmp.batt = p[12];
        type = 2;
      }
    } else if (u.equals(BLEUUID((uint16_t)0xFCD2))) {
      if (bleParseBTHome(p, n, tmp)) type = 3;
    }
  }
  if (!type && d.haveManufacturerData()) {
    String m = d.getManufacturerData();
    const uint8_t* p = (const uint8_t*)m.c_str();
    if (m.length() >= 19 && p[0] == 0x99 && p[1] == 0x04 && p[2] == 0x05) {   // Ruuvi RAWv2
      tmp.temp  = (int16_t)(p[3] << 8 | p[4]) * 0.005f;
      tmp.hum   = (uint16_t)(p[5] << 8 | p[6]) * 0.0025f;
      tmp.press = ((uint16_t)(p[7] << 8 | p[8]) + 50000) / 100.0f;
      tmp.mv    = ((uint16_t)(p[15] << 8 | p[16]) >> 5) + 1600;
      type = 4;
    }
  }
  if (!type) return;

  BleSensor* s = bleSensorSlot(mac.c_str());
  s->type = type;
  if (!isnan(tmp.temp))  s->temp = tmp.temp;
  if (!isnan(tmp.hum))   s->hum = tmp.hum;
  if (!isnan(tmp.press)) s->press = tmp.press;
  if (tmp.batt >= 0)     s->batt = tmp.batt;
  if (tmp.mv)            s->mv = tmp.mv;
  if (d.haveName()) { String nm = d.getName(); if (nm.length()) { strncpy(s->name, nm.c_str(), sizeof s->name - 1); s->name[sizeof s->name - 1] = 0; } }
  s->rssi = (int8_t)d.getRSSI();
  s->lastSeen = millis();
  if (s->count < 65535) s->count++;
}

// Agrega o actualiza un equipo en bleDevs a partir de un anuncio recibido
void bleMerge(BLEAdvertisedDevice &d) {
  bleParseSensor(d);                           // de paso, por si es un sensor conocido
  String a = d.getAddress().toString();
  int k = -1;
  for (uint8_t i = 0; i < bleCount; i++) if (strcasecmp(bleDevs[i].mac, a.c_str()) == 0) { k = i; break; }
  bool isNew = (k < 0);
  if (isNew) {
    if (bleCount < BLE_MAX) {
      k = bleCount++;
    } else {                                 // lista llena: se reemplaza el que hace mas que no se ve
      k = 0;
      for (uint8_t i = 1; i < BLE_MAX; i++) if (bleDevs[i].lastSeen < bleDevs[k].lastSeen) k = i;
    }
    memset(&bleDevs[k], 0, sizeof(BleDev));
    strncpy(bleDevs[k].mac, a.c_str(), sizeof(bleDevs[k].mac) - 1);
  }
  BleDev &b = bleDevs[k];
  b.rssi = (int8_t)d.getRSSI();
  b.addrType = d.getAddressType();
  b.connectable = d.isConnectable();
  if (d.haveName()) {
    String n = d.getName();
    if (n.length()) { strncpy(b.name, n.c_str(), sizeof(b.name) - 1); b.name[sizeof(b.name) - 1] = 0; }
  }
  if (d.haveTXPower()) { b.txp = d.getTXPower(); b.hasTx = true; }
  if (d.haveManufacturerData()) {
    String m = d.getManufacturerData();
    if (m.length() >= 2) {
      b.hasMfr = true;
      b.company = (uint8_t)m[0] | ((uint16_t)(uint8_t)m[1] << 8);
      // iBeacon: Apple + tipo 0x02 + largo 0x15 (UUID 16 + major 2 + minor 2 + potencia 1)
      b.ibeacon = (b.company == 0x004C && m.length() >= 25 && (uint8_t)m[2] == 0x02 && (uint8_t)m[3] == 0x15);
    }
  }
  if (d.haveServiceUUID()) {
    String u = d.getServiceUUID().toString();
    strncpy(b.uuid, u.c_str(), sizeof(b.uuid) - 1);
    b.uuid[sizeof(b.uuid) - 1] = 0;
  }
  b.lastSeen = millis();
  if (b.seen < 65535) b.seen++;
  if (isNew) Serial.printf("BLE nuevo: %s  %ddBm  %s%s\n", b.mac, b.rssi, b.name[0] ? b.name : "(sin nombre)",
                           b.ibeacon ? "  [iBeacon]" : "");
}

// Junta lo que encontro el ultimo barrido
void bleCollect() {
  BLEScan* sc = BLEDevice::getScan();
  BLEScanResults* r = sc->getResults();
  if (r) {
    int n = r->getCount();
    for (int i = 0; i < n; i++) {
      BLEAdvertisedDevice d = r->getDevice(i);
      bleMerge(d);
    }
  }
  sc->clearResults();
}

int bleFind(const char* mac) {
  for (uint8_t i = 0; i < bleCount; i++) if (strcmp(bleDevs[i].mac, mac) == 0) return i;
  return -1;
}

bool bleStale(uint8_t i) { return millis() - bleDevs[i].lastSeen > BLE_STALE_MS; }

// Indices ordenados: primero los vistos recientemente, de mayor a menor senal
void bleSorted(uint8_t* idx) {
  for (uint8_t i = 0; i < bleCount; i++) idx[i] = i;
  for (uint8_t i = 1; i < bleCount; i++) {
    uint8_t t = idx[i];
    int key = bleStale(t) ? -200 : bleDevs[t].rssi;
    int j = i - 1;
    while (j >= 0 && (bleStale(idx[j]) ? -200 : bleDevs[idx[j]].rssi) < key) { idx[j + 1] = idx[j]; j--; }
    idx[j + 1] = t;
  }
}

const char* bleProximity(float rssi) {
  if (rssi > -50) return "Muy cerca";
  if (rssi > -65) return "Cerca";
  if (rssi > -80) return "Media";
  return "Lejos";
}

void bleDrawList(uint8_t sel) {
  uint8_t idx[BLE_MAX];
  bleSorted(idx);
  char b[28];
  u8g2.clearBuffer();
  snprintf(b, sizeof b, "BLE  %u equipos", bleCount);
  drawStatusBar(b, false);
  u8g2.setFont(u8g2_font_6x10_tr);
  if (bleCount == 0) {
    u8g2.drawStr(2, 30, "Buscando...");
    u8g2.drawStr(2, 62, "BACK: salir");
    u8g2.sendBuffer();
    return;
  }
  uint8_t top = (sel >= 5) ? sel - 4 : 0;
  for (uint8_t r = 0; r < 5 && top + r < bleCount; r++) {
    uint8_t i = top + r;
    const BleDev &d = bleDevs[idx[i]];
    char nm[17];
    if (d.name[0]) {
      snprintf(nm, sizeof nm, "%.15s", d.name);
    } else {                                 // sin nombre: MAC sin ":" (12 caracteres)
      uint8_t o = 0;
      for (uint8_t c = 0; d.mac[c] && o < 12; c++) if (d.mac[c] != ':') nm[o++] = toupper(d.mac[c]);
      nm[o] = 0;
    }
    if (bleStale(idx[i])) snprintf(b, sizeof b, "%-16s ---", nm);
    else                  snprintf(b, sizeof b, "%-16s%4d", nm, d.rssi);
    int y = 13 + r * 10;
    if (i == sel) { u8g2.drawRBox(0, y, 128, 10, 2); u8g2.setDrawColor(0); }
    u8g2.drawStr(1, y + 8, b);
    u8g2.setDrawColor(1);
  }
  u8g2.sendBuffer();
}

void bleDrawDetail(const BleDev &d) {
  char b[30];
  u8g2.clearBuffer();
  drawStatusBar("DETALLE BLE", false);
  u8g2.setFont(u8g2_font_5x7_tr);
  snprintf(b, sizeof b, "%.25s", d.name[0] ? d.name : "(sin nombre)");
  u8g2.drawStr(1, 19, b);
  snprintf(b, sizeof b, "%s %s", d.mac, d.addrType == 0 ? "pub" : "rnd");
  u8g2.drawStr(1, 27, b);
  uint32_t ago = (millis() - d.lastSeen) / 1000;
  if (d.hasTx) snprintf(b, sizeof b, "RSSI %d  TX %d  hace %lus", d.rssi, d.txp, (unsigned long)ago);
  else         snprintf(b, sizeof b, "RSSI %d dBm  hace %lus", d.rssi, (unsigned long)ago);
  u8g2.drawStr(1, 35, b);
  const char* co = d.hasMfr ? bleCompanyName(d.company) : nullptr;
  char cs[12];
  if (co) snprintf(cs, sizeof cs, "%.11s", co);
  else if (d.hasMfr) snprintf(cs, sizeof cs, "0x%04X", d.company);
  else strcpy(cs, "-");
  snprintf(b, sizeof b, "Fab:%s %s%s", cs, d.connectable ? "Conect" : "NoCon", d.ibeacon ? " iBcn" : "");
  u8g2.drawStr(1, 43, b);
  snprintf(b, sizeof b, "UUID %.20s", d.uuid[0] ? d.uuid : "-");
  u8g2.drawStr(1, 51, b);
  snprintf(b, sizeof b, "Visto %u", d.seen);
  u8g2.drawStr(1, 63, b);
  u8g2.drawStr(68, 63, "ENTER:buscar");
  u8g2.sendBuffer();
}

// ---- Buscador: RSSI promediado + grafico de RSSI vs tiempo (un punto por barrido de 1 s) ----
constexpr uint8_t BLE_TRACK_N = 114;          // ancho del grafico (128 - 14 de la escala)
int8_t  bleTrackHist[BLE_TRACK_N];
uint8_t bleTrackLen = 0;

void bleTrackPush(int8_t v) {
  if (bleTrackLen < BLE_TRACK_N) bleTrackHist[bleTrackLen++] = v;
  else { memmove(bleTrackHist, bleTrackHist + 1, BLE_TRACK_N - 1); bleTrackHist[BLE_TRACK_N - 1] = v; }
}

void bleDrawTrack(const BleDev &d, float avg, bool seenNow) {
  char b[28];
  u8g2.clearBuffer();
  drawStatusBar("BUSCADOR BLE", false);
  u8g2.setFont(u8g2_font_5x7_tr);
  snprintf(b, sizeof b, "%.15s", d.name[0] ? d.name : d.mac);
  u8g2.drawStr(1, 19, b);
  uint32_t ago = (millis() - d.lastSeen) / 1000;
  if (seenNow) strcpy(b, "ahora"); else snprintf(b, sizeof b, "hace %lus", (unsigned long)ago);
  u8g2.drawStr(127 - u8g2.getStrWidth(b), 19, b);
  // valor grande + cercania
  u8g2.setFont(u8g2_font_helvB14_tr);
  if (avg > -127) snprintf(b, sizeof b, "%.0f", avg); else strcpy(b, "--");
  u8g2.drawStr(1, 36, b);
  int w = u8g2.getStrWidth(b);
  u8g2.setFont(u8g2_font_5x7_tr);
  u8g2.drawStr(w + 3, 36, "dBm");
  if (avg > -127) u8g2.drawStr(127 - u8g2.getStrWidth(bleProximity(avg)), 36, bleProximity(avg));
  // grafico -30 (arriba) .. -100 dBm (abajo) en y 39..63, grilla en -50 / -70 / -90
  const int top = 39, bot = 63, gx = 14;
  u8g2.setFont(u8g2_font_4x6_tr);
  const int8_t gl[3] = {-50, -70, -90};
  for (uint8_t g = 0; g < 3; g++) {
    int y = bot - (gl[g] + 100) * (bot - top) / 70;
    for (int x = gx; x < 128; x += 3) u8g2.drawPixel(x, y);
    snprintf(b, sizeof b, "%d", -gl[g]);
    u8g2.drawStr(1, y + 3, b);
  }
  u8g2.drawVLine(gx - 1, top, bot - top + 1);
  int px = -1, py = -1;
  for (uint8_t i = 0; i < bleTrackLen; i++) {
    int x = gx + i;
    if (bleTrackHist[i] <= -127) { px = -1; u8g2.drawPixel(x, bot); continue; }   // no visto ese segundo
    int y = bot - (constrain((int)bleTrackHist[i], -100, -30) + 100) * (bot - top) / 70;
    if (px >= 0) u8g2.drawLine(px, py, x, y); else u8g2.drawPixel(x, y);
    px = x; py = y;
  }
  u8g2.sendBuffer();
}

// Escaner + detalle + buscador en un solo bucle (el barrido sigue corriendo de fondo en los 3 modos)
void bleScanner() {
  if (!bleBegin()) return;
  BLEScan* sc = BLEDevice::getScan();
  uint8_t mode = 0;                          // 0 lista, 1 detalle, 2 buscador
  uint8_t sel = 0;
  char selMac[18] = "";
  float trackAvg = -127;
  uint32_t trackSeenAt = 0, tDraw = 0;
  bool seenNow = false;
  // primer barrido ya, mientras se muestra la ayuda (termina antes que ella: el callback deja
  // bleScanDone en true y el bucle lo recoge al entrar)
  bleScanDone = false;
  if (!sc->start(1, bleScanDoneCb, false)) { popup("Error al escanear", "", 0); return; }
  static const char* const KEYS[] = {"UP/DN|elegir equipo", "ENTER|detalle > buscar", "BACK|volver / salir",
                                     "---|= no visto en 30s"};
  if (!modeIntro("ESCANER BLE", KEYS, 4, 2000, "Buscando equipos")) {
    sc->stop();
    sc->clearResults();
    return;
  }

  while (true) {
    pollButtons();

    if (bleScanDone) {                       // termino un barrido de 1 s: junta y lanza el siguiente
      bleScanDone = false;
      bleCollect();
      if (mode == 2) {
        int k = bleFind(selMac);
        seenNow = (k >= 0 && bleDevs[k].lastSeen != trackSeenAt && millis() - bleDevs[k].lastSeen < 1500);
        if (seenNow) {
          trackSeenAt = bleDevs[k].lastSeen;
          trackAvg = (trackAvg <= -127) ? bleDevs[k].rssi : trackAvg * 0.6f + bleDevs[k].rssi * 0.4f;
          Serial.printf("Buscador %s: %d dBm (prom %.1f)\n", selMac, bleDevs[k].rssi, trackAvg);
        }
        bleTrackPush(seenNow ? bleDevs[k].rssi : -127);
      }
      if (!sc->start(1, bleScanDoneCb, false)) { popup("Error al escanear", "", 0); break; }
      tDraw = 0;                             // redibuja con los datos nuevos
    }

    if (mode == 0) {
      if (btn[B_BACK].evPress) break;
      if (bleCount) {
        if (btn[B_UP].evStep)   { sel = (sel + bleCount - 1) % bleCount; tDraw = 0; }
        if (btn[B_DOWN].evStep) { sel = (sel + 1) % bleCount; tDraw = 0; }
        if (btn[B_ENTER].evPress) {
          uint8_t idx[BLE_MAX];
          bleSorted(idx);
          if (sel >= bleCount) sel = 0;
          strcpy(selMac, bleDevs[idx[sel]].mac);
          mode = 1;
          tDraw = 0;
        }
      }
    } else if (mode == 1) {
      if (btn[B_BACK].evPress)  { mode = 0; tDraw = 0; }
      if (btn[B_ENTER].evPress) {
        mode = 2; trackAvg = -127; trackSeenAt = 0; seenNow = false; bleTrackLen = 0; tDraw = 0;
      }
    } else {
      if (btn[B_BACK].evPress)  { mode = 1; tDraw = 0; }
      if (btn[B_ENTER].evPress) { bleTrackLen = 0; trackAvg = -127; tDraw = 0; }   // reinicia el grafico
    }

    if (tDraw == 0 || millis() - tDraw > 400) {
      tDraw = millis();
      if (mode == 0) {
        if (bleCount && sel >= bleCount) sel = bleCount - 1;
        bleDrawList(sel);
      } else {
        int k = bleFind(selMac);
        if (k < 0) { mode = 0; continue; }   // lo reemplazo otro (lista llena)
        if (mode == 1) bleDrawDetail(bleDevs[k]);
        else           bleDrawTrack(bleDevs[k], trackAvg, seenNow);
      }
    }
    delay(5);
  }
  sc->stop();
  sc->clearResults();
  bleScanDone = false;
  needRedraw = true;
}

// ---- Sensores: lista de termometros BLE con sus lecturas ----
void bleDrawSensorList(uint8_t sel) {
  char b[32];
  u8g2.clearBuffer();
  snprintf(b, sizeof b, "SENSORES BLE  %u", bleSensCount);
  drawStatusBar(b, false);
  u8g2.setFont(u8g2_font_5x7_tr);
  if (!bleSensCount) {
    u8g2.drawStr(1, 22, "Buscando sensores...");
    u8g2.drawStr(1, 33, "ATC / pvvx (Xiaomi)");
    u8g2.drawStr(1, 41, "BTHome v2, RuuviTag");
    u8g2.drawStr(1, 52, "Xiaomi original: cifrado");
    u8g2.drawStr(1, 60, "(flashear pvvx para leer)");
    u8g2.sendBuffer();
    return;
  }
  uint8_t top = (sel >= 5) ? sel - 4 : 0;
  for (uint8_t r = 0; r < 5 && top + r < bleSensCount; r++) {
    uint8_t i = top + r;
    const BleSensor &s = bleSens[i];
    char nm[9];
    if (s.name[0]) snprintf(nm, sizeof nm, "%.8s", s.name);
    else           snprintf(nm, sizeof nm, "%.8s", s.mac + 9);     // ultimos 3 bytes de la MAC
    char t[8] = " --.-", h[6] = " --", bt[6] = "";
    if (!isnan(s.temp)) snprintf(t, sizeof t, "%5.1f", s.temp);
    if (!isnan(s.hum))  snprintf(h, sizeof h, "%3.0f", s.hum);
    if (s.batt >= 0)    snprintf(bt, sizeof bt, "%3d", s.batt);
    bool stale = millis() - s.lastSeen > 60000;
    snprintf(b, sizeof b, "%-8s%sC %s%%%s%s", nm, t, h, bt[0] ? " b" : "", bt);
    int y = 13 + r * 10;
    if (i == sel) { u8g2.drawRBox(0, y, 128, 10, 2); u8g2.setDrawColor(0); }
    u8g2.drawStr(1, y + 8, b);
    if (stale) u8g2.drawStr(122, y + 8, "?");
    u8g2.setDrawColor(1);
  }
  u8g2.sendBuffer();
}

void bleDrawSensorDetail(const BleSensor &s) {
  char b[32];
  u8g2.clearBuffer();
  snprintf(b, sizeof b, "%.18s", s.name[0] ? s.name : "SENSOR BLE");
  drawStatusBar(b, false);
  u8g2.setFont(u8g2_font_helvB14_tr);
  if (!isnan(s.temp)) snprintf(b, sizeof b, "%.1f", s.temp); else strcpy(b, "--");
  u8g2.drawStr(1, 32, b);
  int w = u8g2.getStrWidth(b);
  u8g2.setFont(u8g2_font_6x10_tr);
  u8g2.drawStr(w + 3, 24, "o");                // simbolo de grado
  u8g2.drawStr(w + 9, 32, "C");
  u8g2.setFont(u8g2_font_helvB14_tr);
  if (!isnan(s.hum)) { snprintf(b, sizeof b, "%.0f%%", s.hum); u8g2.drawStr(127 - u8g2.getStrWidth(b), 32, b); }
  u8g2.setFont(u8g2_font_5x7_tr);
  if (s.batt >= 0 && s.mv) snprintf(b, sizeof b, "Bateria %d%%  %.2fV", s.batt, s.mv / 1000.0f);
  else if (s.mv)           snprintf(b, sizeof b, "Bateria %.2fV", s.mv / 1000.0f);
  else if (s.batt >= 0)    snprintf(b, sizeof b, "Bateria %d%%", s.batt);
  else                     strcpy(b, "Bateria -");
  u8g2.drawStr(1, 42, b);
  if (!isnan(s.press)) { snprintf(b, sizeof b, "Presion %.1f hPa", s.press); u8g2.drawStr(1, 50, b); }
  snprintf(b, sizeof b, "%s %ddBm hace %lus", BLE_SENS_TYPE[s.type], s.rssi, (unsigned long)((millis() - s.lastSeen) / 1000));
  u8g2.drawStr(1, 57, b);
  u8g2.drawStr(1, 64, s.mac);
  u8g2.sendBuffer();
}

void bleSensors() {
  if (!bleBegin()) return;
  BLEScan* sc = BLEDevice::getScan();
  bleScanDone = false;
  if (!sc->start(1, bleScanDoneCb, false)) { popup("Error al escanear", "", 0); return; }
  static const char* const KEYS[] = {"UP/DN|elegir sensor", "ENTER|ver detalle", "BACK|volver / salir",
                                     "?|= sin datos hace 1min"};
  if (!modeIntro("SENSORES BLE", KEYS, 4, 2000, "Buscando sensores")) {
    sc->stop();
    sc->clearResults();
    return;
  }
  uint8_t sel = 0;
  bool detail = false;
  uint32_t tDraw = 0;
  while (true) {
    pollButtons();
    if (bleScanDone) {
      bleScanDone = false;
      bleCollect();                            // bleMerge -> bleParseSensor llena bleSens[]
      if (!sc->start(1, bleScanDoneCb, false)) { popup("Error al escanear", "", 0); break; }
      tDraw = 0;
    }
    if (!detail) {
      if (btn[B_BACK].evPress) break;
      if (bleSensCount) {
        if (btn[B_UP].evStep)   { sel = (sel + bleSensCount - 1) % bleSensCount; tDraw = 0; }
        if (btn[B_DOWN].evStep) { sel = (sel + 1) % bleSensCount; tDraw = 0; }
        if (btn[B_ENTER].evPress) { detail = true; tDraw = 0; }
      }
    } else if (btn[B_BACK].evPress) {
      detail = false; tDraw = 0;
    }
    if (tDraw == 0 || millis() - tDraw > 500) {
      tDraw = millis();
      if (bleSensCount && sel >= bleSensCount) sel = bleSensCount - 1;
      if (detail && sel < bleSensCount) bleDrawSensorDetail(bleSens[sel]);
      else bleDrawSensorList(sel);
    }
    delay(5);
  }
  sc->stop();
  sc->clearResults();
  bleScanDone = false;
  needRedraw = true;
}

// ---- Control multimedia (BLE HID): S3-OS como control remoto del celular / PC ----
// Se empareja desde el menu Bluetooth del celular (aparece con el nombre del equipo).
//   UP / DOWN       volumen + / - (mantener = repetir)
//   ENTER corto     play / pausa        ENTER largo  silenciar
//   BACK corto      siguiente pista     BACK largo   salir
constexpr uint16_t HID_VOL_UP = 0x00E9, HID_VOL_DN = 0x00EA, HID_MUTE = 0x00E2;
constexpr uint16_t HID_PLAY = 0x00CD, HID_NEXT = 0x00B5;

void bleHidRemote() {
  static const char* const KEYS[] = {"UP/DN|volumen + / -", "ENTER|play/pausa (largo:mute)",
                                     "BACK|siguiente (largo:salir)", "1a vez|emparejar en el celular"};
  if (!blePeriphBegin()) return;
  if (!blePeriphAdvertise(BLE_ADV_HID)) { popup("No pudo anunciar", "Ver monitor serie", 0); return; }
  Serial.printf("HID BLE: anunciando como '%s' (control multimedia)\n", devName);
  if (!modeIntro("CONTROL MULTIMEDIA", KEYS, 4, 3000, "Anunciando")) { blePeriphStop(); return; }

  bool entPend = false, backPend = false;
  const char* lastAct = "";
  uint32_t tAct = 0, tDraw = 0;
  auto act = [&](uint16_t usage, const char* label) {
    if (bleHidSend(usage)) { lastAct = label; Serial.printf("HID BLE: %s\n", label); }
    else lastAct = "sin conexion";
    tAct = millis();
    tDraw = 0;
  };

  while (true) {
    pollButtons();
    if (btn[B_UP].evStep)   act(HID_VOL_UP, "VOL +");
    if (btn[B_DOWN].evStep) act(HID_VOL_DN, "VOL -");
    if (btn[B_ENTER].evPress) entPend = true;
    if (btn[B_ENTER].evLong)  { entPend = false; act(HID_MUTE, "SILENCIO"); }
    if (entPend && !btn[B_ENTER].state) { entPend = false; act(HID_PLAY, "PLAY/PAUSA"); }
    if (btn[B_BACK].evPress) backPend = true;
    if (btn[B_BACK].evLong)  break;
    if (backPend && !btn[B_BACK].state) { backPend = false; act(HID_NEXT, "SIGUIENTE >>"); }

    if (tDraw == 0 || millis() - tDraw > 300) {
      tDraw = millis();
      char b[28];
      uint8_t n = blePeriphConnected();
      u8g2.clearBuffer();
      drawStatusBar("CONTROL MULTIMEDIA", false);
      u8g2.setFont(u8g2_font_5x7_tr);
      if (!n) {
        snprintf(b, sizeof b, "Emparejar: %.13s", devName);
        u8g2.drawStr(1, 20, b);
        u8g2.drawStr(1, 28, "(menu Bluetooth celular)");
      } else {
        u8g2.drawStr(1, 20, blePeriphSecured() ? "Conectado y emparejado" : "Conectado (sin cifrar)");
      }
      // ultima accion en grande (se ve 1,5 s)
      if (millis() - tAct < 1500 && lastAct[0]) {
        u8g2.setFont(u8g2_font_helvB14_tr);
        u8g2.drawStr((128 - u8g2.getStrWidth(lastAct)) / 2, 48, lastAct);
      } else {
        u8g2.drawStr(1, 40, "UP/DN vol   ENTER play");
        u8g2.drawStr(1, 48, "BACK sig.   (largo: salir)");
      }
      u8g2.setFont(u8g2_font_5x7_tr);
      // indicador: punto lleno = conectado, ondas = anunciando
      if (n) u8g2.drawDisc(122, 60, 3);
      else { uint8_t ph = (millis() / 300) % 3; u8g2.drawCircle(122, 60, 1 + ph * 2); }
      u8g2.drawStr(1, 63, "Mantener BACK 1s: salir");
      u8g2.sendBuffer();
    }
    delay(5);
  }
  blePeriphStop();
  waitRelease(btn[B_BACK].pin, 2000);
  pollButtons();
  needRedraw = true;
}

// ---- Consola BLE (Nordic UART): los comandos del monitor serie desde el celular ----
// App: nRF Connect > conectar > servicio "Nordic UART" > escribir en RX (texto UTF-8) y activar
// notificaciones en TX; o cualquier app de "terminal BLE" (Serial Bluetooth Terminal, etc.).
void bleConsole() {
  static const char* const KEYS[] = {"App|nRF Connect / terminal", "RX|escribir comandos",
                                     "TX|respuestas (notificar)", "BACK|salir"};
  if (!blePeriphBegin()) return;
  if (!blePeriphAdvertise(BLE_ADV_CONSOLE)) { popup("No pudo anunciar", "Ver monitor serie", 0); return; }
  Serial.printf("Consola BLE: anunciando como '%s' (Nordic UART)\n", devName);
  if (!modeIntro("CONSOLA BLE", KEYS, 4, 2500, "Esperando conexion")) { blePeriphStop(); return; }

  char line[170];
  uint8_t n = 0;
  char log[4][26] = {"", "", "", ""};
  uint32_t cmds = 0, tDraw = 0, tConn = 0;
  uint8_t lastConn = 0;
  bool welcomed = false;
  bool unlocked = !pinIsSet();                 // con PIN: hay que mandar 'pin XXXX' antes de cualquier comando
  while (bleNusRead() >= 0) {}                 // descarta restos de una sesion anterior

  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress) break;
    uint8_t c = blePeriphConnected();
    if (c && !lastConn) { tConn = millis(); welcomed = false; unlocked = !pinIsSet(); }
    lastConn = c;
    if (c && !welcomed && millis() - tConn > 1500) {   // espera a que la app active las notificaciones
      welcomed = true;
      bleNusPrint().printf("S3-OS v%s - consola BLE. 'help' = comandos\n", osVersionStr());
      if (!unlocked) bleNusPrint().println("Bloqueado: escribe 'pin' y las 4 letras (U D E B), ej: pin UUEB");
      bleNusFlush();
    }
    int ch;
    while ((ch = bleNusRead()) >= 0) {
      if (ch == '\r') continue;
      if (ch == '\n') {
        line[n] = 0;
        if (n) {
          cmds++;
          Serial.printf("[BLE] > %s\n", line);
          for (uint8_t i = 0; i < 3; i++) memcpy(log[i], log[i + 1], sizeof log[i]);
          snprintf(log[3], sizeof log[3], "> %.22s", line);
          if (!unlocked) {
            if (strncmp(line, "pin ", 4) == 0 && pinCheck(line + 4)) { unlocked = true; bleNusPrint().println("Desbloqueado"); }
            else { bleNusPrint().println("PIN requerido: pin XXXX"); logEvent("Consola BLE: PIN incorrecto o falta"); }
          } else {
            cmdExec(line, bleNusPrint());
          }
          bleNusFlush();
          tDraw = 0;
        }
        n = 0;
      } else if (n < sizeof line - 1) {
        line[n++] = (char)ch;
      }
    }
    if (tDraw == 0 || millis() - tDraw > 400) {
      tDraw = millis();
      char b[28];
      u8g2.clearBuffer();
      drawStatusBar("CONSOLA BLE", false);
      u8g2.setFont(u8g2_font_5x7_tr);
      if (c) snprintf(b, sizeof b, "Conectado  %lu comandos", (unsigned long)cmds);
      else   snprintf(b, sizeof b, "Esperando: %.14s", devName);
      u8g2.drawStr(1, 20, b);
      u8g2.drawHLine(0, 23, 128);
      bool any = false;
      for (uint8_t i = 0; i < 4; i++) if (log[i][0]) { u8g2.drawStr(1, 32 + i * 8, log[i]); any = true; }
      if (!any) {
        u8g2.drawStr(1, 34, "nRF Connect > Nordic UART");
        u8g2.drawStr(1, 42, "escribir 'help' en RX");
      }
      u8g2.sendBuffer();
    }
    delay(5);
  }
  blePeriphStop();
  needRedraw = true;
}

// ---- Baliza: se anuncia con el nombre del equipo hasta que se aprieta BACK ----
// Conectable, con Device Information (fabricante S3-OS). Se ve en nRF Connect / LightBlue; el
// menu Bluetooth del celular solo lista equipos que sabe usar (para eso esta Control multimedia).
void bleBeacon() {
  drawDialog("Iniciando baliza...", "", "");
  if (!blePeriphAdvertise(BLE_ADV_BEACON)) { popup("No pudo anunciar", "Ver monitor serie", 0); return; }
  String mac = BLEDevice::getAddress().toString();
  Serial.printf("Baliza BLE: anunciando como '%s' (%s)\n", devName, mac.c_str());

  uint32_t t0 = millis(), tDraw = 0;
  uint32_t conns = 0;
  uint8_t lastConn = 0;
  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress) break;
    uint8_t c = blePeriphConnected();
    if (c > lastConn) conns += c - lastConn;
    lastConn = c;
    if (millis() - tDraw > 500) {
      tDraw = millis();
      char b[28];
      u8g2.clearBuffer();
      drawStatusBar("BALIZA BLE", false);
      u8g2.setFont(u8g2_font_6x10_tr);
      snprintf(b, sizeof b, "%.21s", devName);
      u8g2.drawStr((128 - u8g2.getStrWidth(b)) / 2, 23, b);
      u8g2.setFont(u8g2_font_5x7_tr);
      u8g2.drawStr((128 - u8g2.getStrWidth(mac.c_str())) / 2, 31, mac.c_str());
      uint8_t ph = (millis() / 250) % 4;       // "ondas" animadas: esta transmitiendo
      u8g2.drawDisc(64, 53, 2);
      for (uint8_t r = 1; r <= ph; r++) u8g2.drawCircle(64, 53, 2 + r * 4, U8G2_DRAW_UPPER_RIGHT | U8G2_DRAW_UPPER_LEFT);
      uint32_t s = (millis() - t0) / 1000;
      snprintf(b, sizeof b, "%02lu:%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60));
      u8g2.drawStr(1, 63, b);
      if (c) snprintf(b, sizeof b, "Conectado");
      else   snprintf(b, sizeof b, "Anuncia %lucon", (unsigned long)conns);
      u8g2.drawStr(127 - u8g2.getStrWidth(b), 63, b);
      u8g2.sendBuffer();
    }
    delay(5);
  }
  blePeriphStop();
  Serial.println("Baliza BLE detenida");
  needRedraw = true;
}

// ---- Submenu dedicado: Radio > BLE ----
void bleMenu() {
  static char labels[6][28];
  uint8_t sel = 0;
  while (true) {
    snprintf(labels[0], 28, "Escaner (%u vistos)", bleCount);
    snprintf(labels[1], 28, "Sensores (%u)", bleSensCount);
    strcpy(labels[2], "Control multimedia");
    strcpy(labels[3], "Consola BLE");
    strcpy(labels[4], "Baliza (anunciarse)");
    strcpy(labels[5], "Borrar listas");
    int r = pickMenu("RADIO: BLE", labels, 6, sel);
    if (r < 0) return;
    sel = r;
    switch (r) {
      case 0: bleScanner(); break;
      case 1: bleSensors(); break;
      case 2: bleHidRemote(); break;
      case 3: bleConsole(); break;
      case 4: bleBeacon(); break;
      case 5: bleCount = 0; bleSensCount = 0; popup("Listas borradas", "", 1200); break;
    }
  }
}
