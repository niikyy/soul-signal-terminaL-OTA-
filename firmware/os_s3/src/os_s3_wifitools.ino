// ======================= Fase 3d: Herramientas WiFi 2.4 GHz =======================
// Parte de S3-OS (va junto a os_s3.ino; el IDE/PlatformIO une todos los .ino en uno).
//
//   Canales      analizador en vivo (se re-escanea solo, ~2 s por barrido). Vista "curvas": cada
//                red es una campana que ocupa +-2 canales (20 MHz) y su altura es el RSSI, como
//                las apps de analizador WiFi. Vista "barras": redes por canal y carga.
//                UP/DOWN elige una red (se resalta y se muestra su nombre), ENTER cambia la vista.
//                Recomienda el mejor de 1/6/11 (los unicos que no se solapan entre si).
//   Medidor      eliges una red (BSSID) y muestra su RSSI en vivo: numero grande, barras tipo
//                celular, calidad %, grafico con grilla, min/max/promedio. Sirve para orientar
//                una antena o ver donde llega mejor el router.
//   Monitor      cuenta paquetes por segundo en un canal (gestion / datos / control) en modo
//                promiscuo, con grafico. Solo cuenta: no guarda ni muestra contenido. Necesita
//                desconectar el WiFi mientras corre (el auto-WiFi reconecta al salir).
//   Diagnostico  con WiFi conectado: IP, gateway, canal, RSSI y pruebas de DNS, router,
//                internet (TCP 1.1.1.1:443) y HTTP (generate_204: detecta portal cautivo).
//
// Los escaneos son ASINCRONOS (WiFi.scanNetworks(true, ...)) y los botones se leen todo el
// tiempo mientras tanto: con escaneos bloqueantes una pulsacion corta de BACK se perdia.
//
// Todo es recepcion pasiva o trafico normal de un cliente; no se transmite nada raro.

#include "os_s3.h"                     // tipos y funciones compartidas (para el IntelliSense de VS Code)

constexpr uint8_t WT_MAX = 32;         // redes que se guardan por barrido
WtAp    wtAps[WT_MAX];
uint8_t wtCount = 0;

// Deja el WiFi listo para escanear sin pelear con la reconexion automatica.
// Si NO esta conectado pero hay redes guardadas, el core de Arduino reintenta conectarse solo
// (autoReconnect) y cada intento ABORTA el escaneo en curso: el driver lo da por terminado a los
// pocos ms con 0 redes. Por eso se apaga esa reconexion mientras se escanea (el auto-WiFi propio
// de S3-OS, wifiAutoTick, la vuelve a activar cuando conecta).
void wtPrepare() {
  autoAbort();
  WiFi.mode(WIFI_STA);
  if (WiFi.status() != WL_CONNECTED) {
    WiFi.setAutoReconnect(false);
    WiFi.disconnect(false);                    // corta un intento de conexion en curso
    delay(50);
  }
}

// Un barrido que "termina" con 0 redes casi al instante no escaneo nada (lo abortaron)
bool wtScanAborted(int n, uint32_t durMs, uint32_t minMs) { return n == 0 && durMs < minMs; }

// Peso de una red segun su senal: fuerte = 1, muy debil = 0.1
float wtWeight(int rssi) {
  if (rssi >= -50) return 1.0f;
  if (rssi <= -90) return 0.1f;
  return 0.1f + 0.9f * (rssi + 90) / 40.0f;
}

// Copia el resultado del ultimo escaneo a wtAps (ordenado por senal) y lo borra del driver
void wtCollect(int n) {
  wtCount = 0;
  for (int i = 0; i < n && wtCount < WT_MAX; i++) {
    WtAp &a = wtAps[wtCount++];
    String s = WiFi.SSID(i);
    snprintf(a.ssid, sizeof a.ssid, "%s", s.length() ? s.c_str() : "(oculta)");
    memcpy(a.bssid, WiFi.BSSID(i), 6);
    a.ch = WiFi.channel(i);
    a.rssi = WiFi.RSSI(i);
    a.auth = WiFi.encryptionType(i);
  }
  WiFi.scanDelete();
  for (uint8_t i = 1; i < wtCount; i++) {
    WtAp t = wtAps[i];
    int j = i - 1;
    while (j >= 0 && wtAps[j].rssi < t.rssi) { wtAps[j + 1] = wtAps[j]; j--; }
    wtAps[j + 1] = t;
  }
}

// Barras tipo celular (4 barras) para un RSSI, en (x, y) = esquina inferior izquierda
void wtSignalIcon(int x, int y, int rssi) {
  uint8_t lvl = rssi > -55 ? 4 : rssi > -67 ? 3 : rssi > -78 ? 2 : rssi > -90 ? 1 : 0;
  for (uint8_t i = 0; i < 4; i++) {
    int h = 3 + i * 3;
    if (i < lvl) u8g2.drawBox(x + i * 4, y - h, 3, h);
    else         u8g2.drawFrame(x + i * 4, y - h, 3, h);
  }
}

uint8_t wtQuality(int rssi) { return (uint8_t)constrain(2 * (rssi + 100), 0, 100); }   // -100 = 0%, -50 = 100%

// ---- Canales: analizador en vivo ----
// Dos vistas (ENTER cambia):
//   BARRAS  una columna por canal 1..13 con su numero debajo. Altura = redes en ese canal;
//           la cifra sobre la columna es esa cantidad. El canal recomendado (1/6/11 menos
//           cargado) tiene el numero invertido. UP/DOWN mueve un cursor por los canales y
//           arriba se ve: redes, la senal mas fuerte y la carga de ese canal.
//   CURVAS  cada red es una campana de +-2 canales (lo que ocupa una red de 20 MHz) y su
//           altura es el RSSI, con grilla en -50/-70/-90 dBm. UP/DOWN elige una red (se
//           rellena) y arriba se ve su nombre, canal y RSSI.
// Ambas comparten el mismo eje: canal c centrado en x = wtColX(c).
int wtColX(int c) { return 6 + (c - 1) * 9 + 4; }              // centro de la columna del canal c
int wtChX(float ch) { return (int)(6 + (ch - 1) * 9 + 4); }    // igual, con fraccion (para las curvas)

// Numeros de canal bajo el eje; el recomendado va invertido
void wtDrawChannelAxis(int base, uint8_t best, int cursor) {
  u8g2.drawHLine(0, base + 1, 128);
  u8g2.setFont(u8g2_font_4x6_tr);
  for (uint8_t c = 1; c <= 13; c++) {
    int x = wtColX(c);
    char t[3];
    snprintf(t, sizeof t, "%u", c);
    int w = u8g2.getStrWidth(t);
    if (c == best) {
      u8g2.drawBox(x - 4, base + 3, 9, 7);
      u8g2.setDrawColor(0);
      u8g2.drawStr(x - w / 2 + (w > 4 ? 0 : 0), base + 9, t);
      u8g2.setDrawColor(1);
    } else {
      u8g2.drawStr(x - w / 2, base + 9, t);
    }
    if (c == cursor) u8g2.drawHLine(x - 4, base + 2, 9);      // subrayado del cursor (solo barras)
  }
}

void wtDrawBars(const uint8_t* cnt, uint8_t best, uint8_t cursor) {
  const int base = 53, hMax = 26;
  uint8_t mx = 1;
  for (uint8_t c = 0; c < 13; c++) if (cnt[c] > mx) mx = cnt[c];
  u8g2.setFont(u8g2_font_4x6_tr);
  for (uint8_t c = 1; c <= 13; c++) {
    int x = wtColX(c) - 3;                                    // columna de 7 px
    uint8_t n = cnt[c - 1];
    int h = n ? max(3, n * hMax / mx) : 0;
    if (c == cursor) {                                         // fondo punteado de la columna elegida
      for (int y = base - hMax - 1; y <= base; y += 2) u8g2.drawPixel(x + 3, y);
    }
    if (h) u8g2.drawBox(x, base - h + 1, 7, h);
    char t[4];
    snprintf(t, sizeof t, "%u", n);
    if (n) u8g2.drawStr(wtColX(c) - u8g2.getStrWidth(t) / 2, base - h - 1, t);
  }
  wtDrawChannelAxis(base, best, cursor);
}

void wtDrawCurves(uint8_t sel, uint8_t best) {
  const int base = 53, hMax = 28;
  const int8_t gl[3] = {-50, -70, -90};                      // grilla punteada
  u8g2.setFont(u8g2_font_4x6_tr);
  for (uint8_t g = 0; g < 3; g++) {
    int y = base - (gl[g] + 100) * hMax / 60;
    for (int x = 12; x < 128; x += 4) u8g2.drawPixel(x, y);
    char t[4];
    snprintf(t, sizeof t, "%d", -gl[g]);
    u8g2.drawStr(0, y + 3, t);
  }
  for (int k = wtCount - 1; k >= 0; k--) {                    // de la mas debil a la mas fuerte
    const WtAp &a = wtAps[k];
    if (a.ch < 1 || a.ch > 13) continue;
    int h = constrain((a.rssi + 100) * hMax / 60, 2, hMax);
    int px = -1, py = -1;
    for (int s = -10; s <= 10; s++) {                         // de -2 a +2 canales en pasos de 0.2
      float dx = s / 5.0f;
      int x = constrain(wtChX(a.ch + dx), 0, 127);
      int y = base - (int)(h * (1.0f - dx * dx / 4.0f));
      if (px >= 0) {
        u8g2.drawLine(px, py, x, y);
        if (k == sel) u8g2.drawLine(px, py - 1, x, y - 1);
      }
      px = x; py = y;
    }
    if (k == sel) {                                           // la elegida va rellena
      for (int s = -9; s <= 9; s++) {
        float dx = s / 5.0f;
        int x = wtChX(a.ch + dx);
        if (x < 0 || x > 127) continue;
        int y = base - (int)(h * (1.0f - dx * dx / 4.0f));
        u8g2.drawVLine(x, y, base - y);
      }
    }
  }
  wtDrawChannelAxis(base, best, -1);
}

void wifiChannels() {
  static const char* const KEYS[] = {"UP/DN|elegir canal o red", "ENTER|barras / curvas",
                                     "BACK|salir", "INV|= canal recomendado"};
  wtPrepare();
  wtCount = 0;
  // el primer barrido arranca ya, mientras se muestra la ayuda
  uint32_t tSweep = millis();
  bool scanning = (WiFi.scanNetworks(true, true, false, 120) == WIFI_SCAN_RUNNING);
  if (!modeIntro("CANALES 2.4GHz", KEYS, 4, 2500, "Escaneando canales")) {
    if (WiFi.scanComplete() == WIFI_SCAN_RUNNING) delay(300);
    WiFi.scanDelete();
    return;
  }

  uint8_t cnt[13] = {0};
  float   load[13] = {0};
  int8_t  strong[13];
  memset(strong, -127, sizeof strong);
  uint8_t best = 1, sel = 0, view = 0, cursor = 1;
  uint32_t sweeps = 0, tDraw = 0, tNext = 0, fails = 0;

  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress) break;
    if (btn[B_ENTER].evPress) { view ^= 1; tDraw = 0; }
    if (view == 0) {                                          // barras: cursor por canal
      if (btn[B_UP].evStep)   { cursor = cursor == 1 ? 13 : cursor - 1; tDraw = 0; }
      if (btn[B_DOWN].evStep) { cursor = cursor == 13 ? 1 : cursor + 1; tDraw = 0; }
    } else if (wtCount) {                                     // curvas: elegir red
      if (btn[B_UP].evStep)   { sel = (sel + wtCount - 1) % wtCount; tDraw = 0; }
      if (btn[B_DOWN].evStep) { sel = (sel + 1) % wtCount; tDraw = 0; }
    }

    int n = scanning ? WiFi.scanComplete() : WIFI_SCAN_FAILED;
    if (scanning && n != WIFI_SCAN_RUNNING) {                 // termino un barrido
      scanning = false;
      uint32_t dur = millis() - tSweep;
      if (n < 0 || wtScanAborted(n, dur, 400)) {              // fallo o abortado: se conserva el grafico anterior
        WiFi.scanDelete();
        fails++;
        Serial.printf("Canales: barrido descartado (%d redes, %lums) - reintento\n", n, (unsigned long)dur);
        tNext = millis() + 500;
        tDraw = 0;
      } else {
        fails = 0;
        uint8_t selB[6] = {0};
        bool hadSel = (sel < wtCount);
        if (hadSel) memcpy(selB, wtAps[sel].bssid, 6);
        wtCollect(n);
        sel = 0;                                              // la seleccion sigue a la misma red
        if (hadSel) for (uint8_t i = 0; i < wtCount; i++) if (memcmp(wtAps[i].bssid, selB, 6) == 0) { sel = i; break; }
        memset(cnt, 0, sizeof cnt);
        memset(load, 0, sizeof load);
        memset(strong, -127, sizeof strong);
        for (uint8_t i = 0; i < wtCount; i++) {
          int ch = wtAps[i].ch;
          if (ch < 1 || ch > 13) continue;
          cnt[ch - 1]++;
          if (wtAps[i].rssi > strong[ch - 1]) strong[ch - 1] = wtAps[i].rssi;
          float w = wtWeight(wtAps[i].rssi);
          for (int d = -4; d <= 4; d++) {
            int c2 = ch + d;
            if (c2 >= 1 && c2 <= 13) load[c2 - 1] += w * (abs(d) <= 2 ? 1.0f : 0.4f);
          }
        }
        const uint8_t cand[3] = {1, 6, 11};
        best = 1;
        for (uint8_t c : cand) if (load[c - 1] < load[best - 1]) best = c;
        sweeps++;
        Serial.printf("Canales: barrido %lu, %u redes en %lums, mejor canal %u\n", (unsigned long)sweeps, wtCount,
                      (unsigned long)dur, best);
        tNext = millis();
        tDraw = 0;
      }
    }
    if (!scanning && (int32_t)(millis() - tNext) >= 0) {      // lanza el siguiente barrido
      tSweep = millis();
      scanning = (WiFi.scanNetworks(true, true, false, 120) == WIFI_SCAN_RUNNING);
      if (!scanning) { fails++; tNext = millis() + 500; }
    }

    if (tDraw == 0 || millis() - tDraw > 250) {
      tDraw = millis();
      char b[32];
      u8g2.clearBuffer();
      snprintf(b, sizeof b, "CANALES %s", view ? "curvas" : "barras");
      drawStatusBar(b, false);
      u8g2.setFont(u8g2_font_5x7_tr);
      if (fails >= 3) {
        u8g2.drawStr(1, 19, "Escaneo falla: reintentando");
      } else if (!sweeps) {
        u8g2.drawStr(1, 19, "Escaneando...");
      } else if (view == 0) {                                 // info del canal bajo el cursor
        uint8_t c = cursor - 1;
        if (cnt[c]) snprintf(b, sizeof b, "c%u:%u red%s max%d", cursor, cnt[c], cnt[c] == 1 ? "" : "es", strong[c]);
        else        snprintf(b, sizeof b, "c%u: libre carga%.1f", cursor, load[c]);
        u8g2.drawStr(1, 19, b);
      } else if (wtCount && sel < wtCount) {                  // info de la red elegida
        const WtAp &a = wtAps[sel];
        snprintf(b, sizeof b, "%.10s c%u %ddBm", a.ssid, a.ch, a.rssi);
        u8g2.drawStr(1, 19, b);
      } else {
        u8g2.drawStr(1, 19, "Sin redes");
      }
      // total de redes y punto parpadeante (escaneando) arriba a la derecha de la linea de info
      snprintf(b, sizeof b, "%u", wtCount);
      u8g2.setFont(u8g2_font_4x6_tr);
      u8g2.drawStr(122 - u8g2.getStrWidth(b), 19, b);
      if ((millis() / 300) % 2) u8g2.drawDisc(125, 17, 1);
      if (view == 0) wtDrawBars(cnt, best, cursor);
      else           wtDrawCurves(sel, best);
      u8g2.sendBuffer();
    }
    delay(5);
  }
  if (WiFi.scanComplete() == WIFI_SCAN_RUNNING) delay(300);   // deja terminar el barrido en curso
  WiFi.scanDelete();
  needRedraw = true;
}

// ---- Medidor de senal de una red ----
void wtDrawMeter(const WtAp &a, int cur, const int8_t* hist, uint8_t hLen, int vMin, int vMax,
                 float avg, uint32_t nMiss) {
  char b[28];
  u8g2.clearBuffer();
  snprintf(b, sizeof b, "%.18s", a.ssid);
  drawStatusBar(b, false);
  if ((millis() / 300) % 2) u8g2.drawDisc(124, 15, 1);
  // numero grande + barras + calidad
  u8g2.setFont(u8g2_font_helvB14_tr);
  if (cur > -127) snprintf(b, sizeof b, "%d", cur); else strcpy(b, "--");
  u8g2.drawStr(1, 30, b);
  int w = u8g2.getStrWidth(b);
  u8g2.setFont(u8g2_font_5x7_tr);
  u8g2.drawStr(w + 3, 30, "dBm");
  if (cur > -127) {
    wtSignalIcon(w + 22, 30, cur);
    snprintf(b, sizeof b, "%u%%", wtQuality(cur));
    u8g2.drawStr(w + 40, 30, b);
  }
  // estadisticas a la derecha
  if (vMax > -127) {
    snprintf(b, sizeof b, "max %d", vMax);   u8g2.drawStr(94, 18, b);
    snprintf(b, sizeof b, "min %d", vMin);   u8g2.drawStr(94, 25, b);
    snprintf(b, sizeof b, "prm %.0f", avg);  u8g2.drawStr(94, 32, b);
  }
  // grafico: -30 dBm (arriba) a -100 dBm (abajo), en y 35..62, con grilla cada 20 dB
  const int top = 35, bot = 62, gx = 14;
  u8g2.setFont(u8g2_font_4x6_tr);
  const int8_t gl[3] = {-40, -60, -80};
  for (uint8_t g = 0; g < 3; g++) {
    int y = bot - (gl[g] + 100) * (bot - top) / 70;
    for (int x = gx; x < 128; x += 3) u8g2.drawPixel(x, y);
    snprintf(b, sizeof b, "%d", gl[g]);
    u8g2.drawStr(0, y + 3, b);
  }
  u8g2.drawVLine(gx - 1, top, bot - top + 1);
  int px = -1, py = -1;
  for (uint8_t i = 0; i < hLen; i++) {
    int x = gx + i;
    if (hist[i] <= -127) { px = -1; u8g2.drawPixel(x, bot); continue; }   // sin lectura: punto en la base
    int y = bot - (constrain((int)hist[i], -100, -30) + 100) * (bot - top) / 70;
    if (px >= 0) u8g2.drawLine(px, py, x, y); else u8g2.drawPixel(x, y);
    px = x; py = y;
  }
  if (nMiss) {
    snprintf(b, sizeof b, "x%lu", (unsigned long)nMiss);
    u8g2.drawStr(127 - u8g2.getStrWidth(b), bot, b);
  }
  u8g2.sendBuffer();
}

void wifiMeter() {
  drawDialog("Buscando redes...", "", "");
  wtPrepare();
  int n = WiFi.scanNetworks(false, false);
  if (n <= 0) { WiFi.scanDelete(); popup("Sin redes", "Nada a la vista", 0); return; }
  wtCollect(n);

  static char labels[16][28];
  uint8_t m = min<uint8_t>(wtCount, 16);
  for (uint8_t k = 0; k < m; k++)
    snprintf(labels[k], sizeof labels[k], "%-11.11s c%-2u%4d", wtAps[k].ssid, wtAps[k].ch, wtAps[k].rssi);
  int r = pickMenu("MEDIR SENAL", labels, m, 0);
  if (r < 0) return;
  WtAp a = wtAps[r];

  constexpr uint8_t HN = 114;                     // ancho del grafico (128 - 14 de la escala)
  static int8_t hist[HN];
  uint8_t hLen = 0;
  int cur = -127, vMin = 0, vMax = -127;
  int32_t sum = 0;
  uint32_t nOk = 0, nMiss = 0, tDraw = 0;
  Serial.printf("Medidor: %s (%02X:%02X:%02X:%02X:%02X:%02X) canal %u\n", a.ssid,
                a.bssid[0], a.bssid[1], a.bssid[2], a.bssid[3], a.bssid[4], a.bssid[5], a.ch);

  // escaneo asincrono de un solo canal filtrado por BSSID (~150 ms); los botones se leen mientras
  uint32_t tScan = millis();
  bool scanning = (WiFi.scanNetworks(true, true, false, 150, a.ch, nullptr, a.bssid) == WIFI_SCAN_RUNNING);
  static const char* const KEYS[] = {"ENTER|reiniciar min/max", "BACK|salir", "x N|= lecturas perdidas"};
  if (!modeIntro("MEDIDOR DE SENAL", KEYS, 3, 1500, "Midiendo")) {
    if (WiFi.scanComplete() == WIFI_SCAN_RUNNING) delay(200);
    WiFi.scanDelete();
    return;
  }
  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress) break;
    if (btn[B_ENTER].evPress) { hLen = 0; vMin = 0; vMax = -127; sum = 0; nOk = nMiss = 0; tDraw = 0; }

    int k = WiFi.scanComplete();
    if (k >= 0 || k == WIFI_SCAN_FAILED || !scanning) {
      uint32_t dur = millis() - tScan;
      if (k < 0 || wtScanAborted(k, dur, 80)) {             // abortado/fallido: no cuenta como lectura
        WiFi.scanDelete();
        delay(100);
        tScan = millis();
        scanning = (WiFi.scanNetworks(true, true, false, 150, a.ch, nullptr, a.bssid) == WIFI_SCAN_RUNNING);
        continue;
      }
      cur = -127;
      for (int j = 0; j < k; j++) if (memcmp(WiFi.BSSID(j), a.bssid, 6) == 0) { cur = WiFi.RSSI(j); break; }
      WiFi.scanDelete();
      if (cur > -127) {
        nOk++; sum += cur;
        if (vMin == 0 || cur < vMin) vMin = cur;
        if (cur > vMax) vMax = cur;
      } else {
        nMiss++;
      }
      if (hLen < HN) hist[hLen++] = (int8_t)cur;
      else { memmove(hist, hist + 1, HN - 1); hist[HN - 1] = (int8_t)cur; }
      tScan = millis();
      scanning = (WiFi.scanNetworks(true, true, false, 150, a.ch, nullptr, a.bssid) == WIFI_SCAN_RUNNING);
      tDraw = 0;
    }

    if (tDraw == 0 || millis() - tDraw > 250) {
      tDraw = millis();
      wtDrawMeter(a, cur, hist, hLen, vMin, vMax, nOk ? (float)sum / nOk : 0, nMiss);
    }
    delay(5);
  }
  if (WiFi.scanComplete() == WIFI_SCAN_RUNNING) delay(200);
  WiFi.scanDelete();
  needRedraw = true;
}

// ---- Monitor de paquetes (modo promiscuo, solo cuenta) ----
// El callback corre en la tarea del WiFi (otro nucleo): contadores atomicos, y exchange(0) al
// cerrar cada segundo para no perder paquetes entre la lectura y la puesta a cero.
std::atomic<uint32_t> wmMgmt{0}, wmData{0}, wmCtrl{0}, wmMisc{0}, wmRssiN{0};
std::atomic<int32_t>  wmRssiSum{0};

void wmRxCb(void* buf, wifi_promiscuous_pkt_type_t type) {
  const wifi_promiscuous_pkt_t* p = (const wifi_promiscuous_pkt_t*)buf;
  switch (type) {
    case WIFI_PKT_MGMT: wmMgmt.fetch_add(1, std::memory_order_relaxed); break;
    case WIFI_PKT_DATA: wmData.fetch_add(1, std::memory_order_relaxed); break;
    case WIFI_PKT_CTRL: wmCtrl.fetch_add(1, std::memory_order_relaxed); break;
    default:            wmMisc.fetch_add(1, std::memory_order_relaxed); break;
  }
  wmRssiSum.fetch_add(p->rx_ctrl.rssi, std::memory_order_relaxed);
  wmRssiN.fetch_add(1, std::memory_order_relaxed);
}

void wmReset() {
  wmMgmt = 0; wmData = 0; wmCtrl = 0; wmMisc = 0; wmRssiSum = 0; wmRssiN = 0;
}

void wifiMonitor() {
  if (WiFi.status() == WL_CONNECTED && !confirm("Desconecta el WiFi", "mientras mide. Seguir?")) return;
  autoAbort();
  WiFi.disconnect(false);
  WiFi.mode(WIFI_STA);
  delay(100);

  wifi_promiscuous_filter_t f = {};
  f.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA | WIFI_PROMIS_FILTER_MASK_CTRL;
  esp_wifi_set_promiscuous_filter(&f);
  esp_wifi_set_promiscuous_rx_cb(wmRxCb);
  esp_wifi_set_promiscuous(true);
  uint8_t ch = 1;
  esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
  static const char* const KEYS[] = {"UP/DN|cambiar canal", "ENTER|reiniciar pico", "BACK|salir",
                                     "G D C|gestion datos ctrl"};
  if (!modeIntro("MONITOR PAQUETES", KEYS, 4, 2000, "Escuchando canal 1")) {
    esp_wifi_set_promiscuous(false);
    esp_wifi_set_promiscuous_rx_cb(nullptr);
    autoT = millis() - 60000;
    return;
  }

  constexpr uint8_t HN = 120;
  static uint16_t hist[HN];
  uint8_t hLen = 0;
  uint32_t perSec = 0, peak = 0, mg = 0, dt = 0, ct = 0;
  int rssiAvg = 0;
  uint32_t tSec = millis();
  wmReset();
  bool redraw = true;

  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress) break;
    bool chChanged = false;
    if (btn[B_UP].evStep)   { ch = (ch % 13) + 1; chChanged = true; }
    if (btn[B_DOWN].evStep) { ch = (ch == 1) ? 13 : ch - 1; chChanged = true; }
    if (btn[B_ENTER].evPress) { peak = 0; redraw = true; }
    if (chChanged) {
      esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
      hLen = 0; peak = 0; perSec = mg = dt = ct = 0; rssiAvg = 0;
      wmReset();
      tSec = millis();
      redraw = true;
    }

    if (millis() - tSec >= 1000) {                 // cierra el segundo: toma y pone a cero los contadores
      tSec = millis();
      mg = wmMgmt.exchange(0); dt = wmData.exchange(0); ct = wmCtrl.exchange(0);
      uint32_t ms = wmMisc.exchange(0);
      int32_t rs = wmRssiSum.exchange(0); uint32_t rn = wmRssiN.exchange(0);
      perSec = mg + dt + ct + ms;
      rssiAvg = rn ? rs / (int32_t)rn : 0;
      if (perSec > peak) peak = perSec;
      uint16_t v = perSec > 65535 ? 65535 : perSec;
      if (hLen < HN) hist[hLen++] = v;
      else { memmove(hist, hist + 1, (HN - 1) * sizeof(hist[0])); hist[HN - 1] = v; }
      Serial.printf("Monitor c%u: %lu pkt/s (gestion %lu, datos %lu, control %lu) RSSI prom %d\n",
                    ch, (unsigned long)perSec, (unsigned long)mg, (unsigned long)dt, (unsigned long)ct, rssiAvg);
      redraw = true;
    }

    if (redraw) {
      redraw = false;
      char b[28];
      u8g2.clearBuffer();
      snprintf(b, sizeof b, "MONITOR  canal %u", ch);
      drawStatusBar(b, false);
      u8g2.setFont(u8g2_font_5x7_tr);
      snprintf(b, sizeof b, "%lu pkt/s  pico %lu", (unsigned long)perSec, (unsigned long)peak);
      u8g2.drawStr(1, 19, b);
      snprintf(b, sizeof b, "G%lu D%lu C%lu  %ddBm", (unsigned long)mg, (unsigned long)dt, (unsigned long)ct, rssiAvg);
      u8g2.drawStr(1, 27, b);
      uint16_t mx = 1;
      for (uint8_t i = 0; i < hLen; i++) if (hist[i] > mx) mx = hist[i];
      u8g2.drawFrame(3, 30, 122, 26);
      for (uint8_t i = 0; i < hLen; i++) {
        int h = (int)hist[i] * 23 / mx;
        if (h) u8g2.drawVLine(4 + i, 54 - h, h + 1);
      }
      u8g2.drawStr(1, 63, "UP/DN canal ENTER pico");
      u8g2.sendBuffer();
    }
    delay(5);
  }

  esp_wifi_set_promiscuous(false);
  esp_wifi_set_promiscuous_rx_cb(nullptr);
  autoT = millis() - 60000;                        // el auto-WiFi reconecta enseguida (si esta activo)
  needRedraw = true;
}

// ---- Diagnostico de la conexion actual ----
void wifiDiag() {
  if (WiFi.status() != WL_CONNECTED) { popup("Sin WiFi", "Conectate primero", 0); return; }
  char ln[6][28];
  bool redo = true;
  uint32_t tDone = 0;
  while (true) {
    if (redo) {
      redo = false;
      IPAddress gw = WiFi.gatewayIP();
      snprintf(ln[0], 28, "IP %s", WiFi.localIP().toString().c_str());
      snprintf(ln[1], 28, "GW %s c%u %ddBm", gw.toString().c_str(), WiFi.channel(), WiFi.RSSI());
      for (uint8_t i = 2; i < 6; i++) strcpy(ln[i], "...");
      Serial.printf("\n=== DIAGNOSTICO DE RED: %s ===\n%s\n%s\nDNS %s\n", WiFi.SSID().c_str(), ln[0], ln[1],
                    WiFi.dnsIP().toString().c_str());

      auto show = [&]() {
        u8g2.clearBuffer();
        drawStatusBar("DIAGNOSTICO RED", false);
        u8g2.setFont(u8g2_font_5x7_tr);
        for (uint8_t i = 0; i < 6; i++) u8g2.drawStr(1, 19 + i * 7, ln[i]);
        u8g2.drawStr(1, 63, "ENTER:repetir BACK:salir");
        u8g2.sendBuffer();
      };
      show();

      // 1) DNS
      IPAddress ip;
      uint32_t t = millis();
      bool ok = WiFi.hostByName("google.com", ip);
      if (ok) snprintf(ln[2], 28, "DNS google.com %lums", (unsigned long)(millis() - t));
      else    strcpy(ln[2], "DNS: FALLA");
      show();

      // 2) Router (puerto 80, la mayoria tiene su pagina de configuracion ahi)
      {
        WiFiClient c;
        t = millis();
        ok = c.connect(gw, 80, 1500);
        uint32_t d = millis() - t;
        c.stop();
        if (ok) snprintf(ln[3], 28, "Router :80 %lums", (unsigned long)d);
        else    strcpy(ln[3], "Router :80 cerrado");
      }
      show();

      // 3) Internet por TCP (sin depender del DNS)
      {
        WiFiClient c;
        t = millis();
        ok = c.connect(IPAddress(1, 1, 1, 1), 443, 3000);
        uint32_t d = millis() - t;
        c.stop();
        if (ok) snprintf(ln[4], 28, "Internet 1.1.1.1 %lums", (unsigned long)d);
        else    strcpy(ln[4], "Internet: SIN SALIDA");
      }
      show();

      // 4) HTTP: generate_204 devuelve 204 vacio; otra cosa = portal cautivo o proxy
      {
        // El cliente va ANTES que HTTPClient: se destruyen al reves y el destructor de HTTPClient
        // llama a _client->stop(). En el orden contrario usaba un cliente ya destruido y lwIP
        // caia con "assert failed: pbuf_free ... p->ref > 0" (el crash del monitor serie).
        WiFiClient c;
        HTTPClient http;
        t = millis();
        int code = -1;
        if (http.begin(c, "http://connectivitycheck.gstatic.com/generate_204")) {
          http.setReuse(false);                      // sin keep-alive: end() cierra el socket
          http.setTimeout(4000);
          code = http.GET();
          http.end();
        }
        uint32_t d = millis() - t;
        if (code == 204)    snprintf(ln[5], 28, "HTTP 204 OK %lums", (unsigned long)d);
        else if (code > 0)  snprintf(ln[5], 28, "HTTP %d: portal cautivo?", code);
        else                snprintf(ln[5], 28, "HTTP: falla (%d)", code);
      }
      show();
      for (uint8_t i = 2; i < 6; i++) Serial.println(ln[i]);
      // Durante las pruebas no se leen los botones: se espera a que suelten ENTER y se descartan
      // los eventos acumulados, para que no se relance solo (antes se repetia cada ~300 ms).
      waitRelease(btn[B_ENTER].pin, 3000);
      pollButtons();
      tDone = millis();
    }
    pollButtons();
    if (btn[B_BACK].evPress) break;
    if (btn[B_ENTER].evPress && millis() - tDone > 1500) redo = true;
    delay(10);
  }
  needRedraw = true;
}

// ======================= Red local: dispositivos, puertos y ping =======================
// Dispositivos  recorre tu subred (/24) con consultas ARP: casi todo equipo responde ARP aunque
//               bloquee el ping. Muestra IP y MAC; marca el router (GW), este equipo (YO) y las
//               MAC aleatorias (R, tipico de celulares). ENTER sobre uno: ping o puertos.
// Puertos       prueba conexion TCP a puertos comunes de UN equipo de tu red (solo de tu subred).
// Ping          latencia en vivo con grafico, min/prom/max y perdidas.

constexpr uint8_t NET_MAX = 64;
NetHost netHosts[NET_MAX];
uint8_t netCount = 0;

String ipStr(uint32_t ip) { return IPAddress(ip).toString(); }
uint8_t ipLast(uint32_t ip) { return (uint8_t)(ip >> 24); }        // orden de red: ultimo octeto arriba

// Busca equipos con ARP. Devuelve false si se cancelo o no hay WiFi.
bool netScan() {
  if (WiFi.status() != WL_CONNECTED) { popup("Sin WiFi", "Conectate primero", 0); return false; }
  uint32_t meH = ntohl((uint32_t)WiFi.localIP()), maskH = ntohl((uint32_t)WiFi.subnetMask());
  uint32_t base = meH & maskH, span = ~maskH;
  if (span > 255) { base = meH & 0xFFFFFF00; span = 255; }          // redes grandes: solo mi /24
  netCount = 0;
  uint32_t total = span - 1, done = 0;
  Serial.printf("\n=== DISPOSITIVOS EN LA RED (%s/%lu hosts) ===\n", ipStr(htonl(base)).c_str(), (unsigned long)total);
  for (uint32_t h = 1; h < span; h += 8) {
    uint32_t n = min<uint32_t>(8, span - h);
    for (uint8_t pass = 0; pass < 2; pass++) {                         // 2 consultas por IP (por si se pierde una)
      for (uint32_t i = 0; i < n; i++) netArpProbe(htonl(base + h + i));
      delay(40);
    }
    uint32_t t0 = millis();
    while (millis() - t0 < 220) {                                     // espera respuestas sin bloquear los botones
      pollButtons();
      if (btn[B_BACK].evPress) { needRedraw = true; return false; }
      delay(10);
    }
    for (uint32_t i = 0; i < n && netCount < NET_MAX; i++) {
      uint32_t ip = htonl(base + h + i);
      uint8_t mac[6];
      if (netArpLookup(ip, mac)) {
        netHosts[netCount].ip = ip;
        memcpy(netHosts[netCount].mac, mac, 6);
        netCount++;
        Serial.printf("  %-15s %02X:%02X:%02X:%02X:%02X:%02X\n", ipStr(ip).c_str(), mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
      }
    }
    done += n;
    char b[28];
    u8g2.clearBuffer();
    drawStatusBar("DISPOSITIVOS", false);
    u8g2.setFont(u8g2_font_6x10_tr);
    snprintf(b, sizeof b, "Buscando %lu/%lu", (unsigned long)done, (unsigned long)total);
    u8g2.drawStr(2, 26, b);
    drawProgress(2, 31, 124, 10, (uint8_t)(done * 100 / total));
    snprintf(b, sizeof b, "Encontrados: %u", netCount);
    u8g2.drawStr(2, 54, b);
    u8g2.setFont(u8g2_font_5x7_tr);
    u8g2.drawStr(2, 63, "BACK: cancelar");
    u8g2.sendBuffer();
  }
  // este equipo no se responde a si mismo: se agrega a mano
  uint32_t me = (uint32_t)WiFi.localIP();
  bool hasMe = false;
  for (uint8_t i = 0; i < netCount; i++) if (netHosts[i].ip == me) hasMe = true;
  if (!hasMe && netCount < NET_MAX) { netHosts[netCount].ip = me; WiFi.macAddress(netHosts[netCount].mac); netCount++; }
  for (uint8_t i = 1; i < netCount; i++) {                             // orden por IP
    NetHost t = netHosts[i];
    int j = i - 1;
    while (j >= 0 && ntohl(netHosts[j].ip) > ntohl(t.ip)) { netHosts[j + 1] = netHosts[j]; j--; }
    netHosts[j + 1] = t;
  }
  Serial.printf("%u equipos\n", netCount);
  return true;
}

// ---- Escaner de puertos (TCP connect) de un equipo de la red local ----
const uint16_t PS_PORT[] = {21, 22, 23, 25, 53, 80, 110, 135, 139, 143, 443, 445, 554, 1883, 3000,
                            3306, 3389, 5000, 5555, 8008, 8080, 8081, 8443, 8883, 9000, 62078};
const char* const PS_NAME[] = {"FTP", "SSH", "Telnet", "SMTP", "DNS", "HTTP", "POP3", "RPC Windows",
                               "NetBIOS", "IMAP", "HTTPS", "SMB (archivos)", "RTSP (camara)", "MQTT",
                               "Web (dev)", "MySQL", "Escritorio remoto", "Web / UPnP", "ADB Android",
                               "Chromecast", "HTTP alt.", "HTTP alt.", "HTTPS alt.", "MQTT TLS",
                               "Web", "iPhone (sync)"};
constexpr uint8_t PS_N = sizeof(PS_PORT) / sizeof(PS_PORT[0]);

void portScan(uint32_t ip) {
  uint32_t meH = ntohl((uint32_t)WiFi.localIP()), maskH = ntohl((uint32_t)WiFi.subnetMask());
  if ((ntohl(ip) & maskH) != (meH & maskH)) { popup("Fuera de tu red", "Solo equipos locales", 0); return; }
  uint8_t open[PS_N];
  uint8_t nOpen = 0;
  bool redo = true;
  uint8_t sel = 0;
  while (true) {
    if (redo) {
      redo = false;
      nOpen = 0;
      Serial.printf("\n=== PUERTOS %s ===\n", ipStr(ip).c_str());
      for (uint8_t i = 0; i < PS_N; i++) {
        pollButtons();
        if (btn[B_BACK].evPress) { needRedraw = true; return; }
        char b[28];
        u8g2.clearBuffer();
        drawStatusBar("PUERTOS", false);
        u8g2.setFont(u8g2_font_6x10_tr);
        u8g2.drawStr(2, 24, ipStr(ip).c_str());
        snprintf(b, sizeof b, "Probando %u (%s)", PS_PORT[i], PS_NAME[i]);
        u8g2.setFont(u8g2_font_5x7_tr);
        u8g2.drawStr(2, 34, b);
        drawProgress(2, 38, 124, 8, (uint8_t)(i * 100 / PS_N));
        snprintf(b, sizeof b, "Abiertos: %u", nOpen);
        u8g2.drawStr(2, 56, b);
        u8g2.drawStr(2, 63, "BACK: cancelar");
        u8g2.sendBuffer();
        WiFiClient c;
        bool ok = c.connect(IPAddress(ip), PS_PORT[i], 300);
        c.stop();
        if (ok) { open[nOpen++] = i; Serial.printf("  %5u abierto  %s\n", PS_PORT[i], PS_NAME[i]); }
      }
      Serial.printf("%u abiertos de %u probados\n", nOpen, PS_N);
      sel = 0;
      waitRelease(btn[B_ENTER].pin, 2000);
      pollButtons();
    }
    pollButtons();
    if (btn[B_BACK].evPress) break;
    if (btn[B_ENTER].evPress) { redo = true; continue; }
    if (nOpen > 4) {
      if (btn[B_UP].evStep && sel) sel--;
      if (btn[B_DOWN].evStep && sel + 4 < nOpen) sel++;
    }
    char b[28];
    u8g2.clearBuffer();
    snprintf(b, sizeof b, "PUERTOS .%u", ipLast(ip));
    drawStatusBar(b, false);
    u8g2.setFont(u8g2_font_5x7_tr);
    snprintf(b, sizeof b, "%u abiertos de %u", nOpen, PS_N);
    u8g2.drawStr(1, 20, b);
    if (!nOpen) u8g2.drawStr(1, 36, "Ninguno (o firewall)");
    for (uint8_t r = 0; r < 4 && sel + r < nOpen; r++) {
      uint8_t i = open[sel + r];
      snprintf(b, sizeof b, "%5u  %s", PS_PORT[i], PS_NAME[i]);
      u8g2.drawStr(1, 30 + r * 8, b);
    }
    u8g2.drawStr(1, 63, "ENTER repetir  BACK salir");
    u8g2.sendBuffer();
    delay(20);
  }
  needRedraw = true;
}

// ---- Ping continuo con grafico ----
void pingGraph(uint32_t ip, const char* label) {
  const uint16_t IV[3] = {1000, 500, 200};
  uint8_t iv = 0;
  if (!netPingStart(ip, IV[iv], 1000)) { popup("No pudo hacer ping", "", 0); return; }
  static const char* const KEYS[] = {"UP/DN|intervalo 1s/0.5s/0.2s", "ENTER|reiniciar estadistica",
                                     "BACK|salir", "x|= sin respuesta"};
  if (!modeIntro("PING", KEYS, 4, 1500, "Haciendo ping")) { netPingStop(); return; }
  Serial.printf("Ping a %s (%s)\n", label, ipStr(ip).c_str());

  constexpr uint8_t HN = 124;
  static int16_t hist[HN];
  uint8_t hLen = 0;
  int32_t last = -2, vMin = 0, vMax = 0;
  uint32_t sum = 0, nOk = 0, nLost = 0, tDraw = 0;
  auto reset = [&]() { hLen = 0; last = -2; vMin = vMax = 0; sum = nOk = nLost = 0; };

  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress) break;
    if (btn[B_ENTER].evPress) { reset(); tDraw = 0; }
    if (btn[B_UP].evPress || btn[B_DOWN].evPress) {
      iv = (iv + (btn[B_UP].evPress ? 1 : 2)) % 3;
      netPingStart(ip, IV[iv], 1000);
      reset();
      tDraw = 0;
    }
    int32_t v;
    while (netPingPoll(&v)) {
      last = v;
      if (v >= 0) {
        nOk++; sum += v;
        if (nOk == 1 || v < vMin) vMin = v;
        if (v > vMax) vMax = v;
      } else {
        nLost++;
      }
      int16_t s = v < 0 ? -1 : (int16_t)min<int32_t>(v, 30000);
      if (hLen < HN) hist[hLen++] = s;
      else { memmove(hist, hist + 1, (HN - 1) * sizeof(hist[0])); hist[HN - 1] = s; }
      tDraw = 0;
    }
    if (tDraw == 0 || millis() - tDraw > 300) {
      tDraw = millis();
      char b[32];
      u8g2.clearBuffer();
      snprintf(b, sizeof b, "PING %.16s", label);
      drawStatusBar(b, false);
      u8g2.setFont(u8g2_font_helvB14_tr);
      if (last >= 0) snprintf(b, sizeof b, "%ld", (long)last); else strcpy(b, last == -1 ? "x" : "--");
      u8g2.drawStr(1, 30, b);
      int w = u8g2.getStrWidth(b);
      u8g2.setFont(u8g2_font_5x7_tr);
      u8g2.drawStr(w + 3, 30, "ms");
      uint32_t tot = nOk + nLost;
      if (nOk) {
        snprintf(b, sizeof b, "min%ld prm%lu max%ld", (long)vMin, (unsigned long)(sum / nOk), (long)vMax);
        u8g2.drawStr(127 - u8g2.getStrWidth(b), 20, b);
      }
      snprintf(b, sizeof b, "perd %lu%% (%lu/%lu) %.1fs", (unsigned long)(tot ? nLost * 100 / tot : 0),
               (unsigned long)nLost, (unsigned long)tot, IV[iv] / 1000.0f);
      u8g2.drawStr(127 - u8g2.getStrWidth(b), 29, b);
      // escala automatica: 20/50/100/200/500/1000 ms
      int16_t mx = 1;
      for (uint8_t i = 0; i < hLen; i++) if (hist[i] > mx) mx = hist[i];
      const int16_t SC[6] = {20, 50, 100, 200, 500, 1000};
      int16_t scale = 2000;
      for (int16_t s : SC) if (mx <= s) { scale = s; break; }
      const int top = 34, bot = 63;
      u8g2.drawFrame(2, top, 124, bot - top + 1);
      u8g2.setFont(u8g2_font_4x6_tr);
      snprintf(b, sizeof b, "%dms", scale);
      u8g2.drawStr(126 - u8g2.getStrWidth(b), top + 7, b);
      for (int x = 3; x < 125; x += 3) u8g2.drawPixel(x, top + (bot - top) / 2);   // mitad de escala
      for (uint8_t i = 0; i < hLen; i++) {
        int x = 3 + i;
        if (hist[i] < 0) { u8g2.drawLine(x - 1, top + 2, x + 1, top + 4); u8g2.drawLine(x - 1, top + 4, x + 1, top + 2); continue; }
        int h = (int)hist[i] * (bot - top - 2) / scale;
        if (h > bot - top - 2) h = bot - top - 2;
        if (h < 1) h = 1;
        u8g2.drawVLine(x, bot - 1 - h, h);
      }
      u8g2.sendBuffer();
    }
    delay(5);
  }
  netPingStop();
  needRedraw = true;
}

// Elegir a quien hacerle ping
void pingMenu() {
  if (WiFi.status() != WL_CONNECTED) { popup("Sin WiFi", "Conectate primero", 0); return; }
  static char labels[5][28];
  snprintf(labels[0], 28, "Router %s", WiFi.gatewayIP().toString().c_str());
  strcpy(labels[1], "1.1.1.1 (Cloudflare)");
  strcpy(labels[2], "8.8.8.8 (Google)");
  strcpy(labels[3], "google.com (con DNS)");
  strcpy(labels[4], "Otra IP...");
  int r = pickMenu("PING A...", labels, 5, 0);
  if (r < 0) return;
  IPAddress ip;
  const char* label = "router";
  switch (r) {
    case 0: ip = WiFi.gatewayIP(); break;
    case 1: ip = IPAddress(1, 1, 1, 1); label = "1.1.1.1"; break;
    case 2: ip = IPAddress(8, 8, 8, 8); label = "8.8.8.8"; break;
    case 3: if (!WiFi.hostByName("google.com", ip)) { popup("DNS fallo", "", 0); return; } label = "google.com"; break;
    case 4: {
      static char txt[16] = "192.168.1.1";
      if (!textInput("IP (a.b.c.d)", txt, 15) || !ip.fromString(txt)) return;
      label = txt;
      break;
    }
  }
  pingGraph((uint32_t)ip, label);
}

void netDevices() {
  if (!netScan()) return;
  uint8_t sel = 0;
  uint32_t me = (uint32_t)WiFi.localIP(), gw = (uint32_t)WiFi.gatewayIP();
  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress) break;
    if (netCount) {
      if (btn[B_UP].evStep)   sel = (sel + netCount - 1) % netCount;
      if (btn[B_DOWN].evStep) sel = (sel + 1) % netCount;
    }
    if (btn[B_ENTER].evPress) {
      static char acts[3][28] = {"Ping continuo", "Escanear puertos", "Volver a buscar"};
      int a = pickMenu(netCount ? ipStr(netHosts[sel].ip).c_str() : "RED", acts, 3, 0);
      if (a == 0 && netCount) { char lb[18]; snprintf(lb, sizeof lb, ".%u", ipLast(netHosts[sel].ip)); pingGraph(netHosts[sel].ip, lb); }
      if (a == 1 && netCount) portScan(netHosts[sel].ip);
      if (a == 2) { if (!netScan()) break; sel = 0; }
      continue;
    }
    char b[32];
    u8g2.clearBuffer();
    snprintf(b, sizeof b, "RED: %u equipos", netCount);
    drawStatusBar(b, false);
    u8g2.setFont(u8g2_font_5x7_tr);
    uint8_t top = (sel >= 5) ? sel - 4 : 0;
    for (uint8_t r = 0; r < 5 && top + r < netCount; r++) {
      const NetHost &h = netHosts[top + r];
      const char* tag = h.ip == gw ? "GW" : h.ip == me ? "YO" : (h.mac[0] & 0x02) ? "R" : "";
      snprintf(b, sizeof b, ".%-3u%02X:%02X:%02X:%02X:%02X:%02X %s", ipLast(h.ip),
               h.mac[0], h.mac[1], h.mac[2], h.mac[3], h.mac[4], h.mac[5], tag);
      int y = 13 + r * 10;
      if (top + r == sel) { u8g2.drawRBox(0, y, 128, 10, 2); u8g2.setDrawColor(0); }
      u8g2.drawStr(1, y + 8, b);
      u8g2.setDrawColor(1);
    }
    u8g2.sendBuffer();
    delay(20);
  }
  needRedraw = true;
}

// ======================= ESP-NOW: enlace directo entre ESP32 (sin router) =======================
// Protocolo propio, compatible con heltec_e22_echo.ino (que responde como nodo):
//   "S3NH" + nombre     hola (difusion cada 2 s): asi se descubren los equipos
//   "S3NP" + seq + ts   ping  -> el otro contesta "S3NR" con los mismos bytes (mide RTT)
//   "S3NM" + texto      mensaje de texto
// Todos los equipos tienen que estar en el MISMO canal WiFi (el Heltec usa el 1).
constexpr uint8_t EN_MAX = 10;
EnPeer  enPeers[EN_MAX];
uint8_t enCount = 0;
char    enLog[6][26];
uint8_t enLogN = 0;
const uint8_t EN_BCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
// resultados de la prueba de enlace (los llena enHandle al llegar un "S3NR")
uint32_t enPongs = 0, enRttSum = 0;
int8_t   enPongRssi = 0;
uint8_t  enPongMac[6];
bool     enPongNew = false;

int enUpsert(const uint8_t* mac, int8_t rssi) {
  for (uint8_t i = 0; i < enCount; i++)
    if (memcmp(enPeers[i].mac, mac, 6) == 0) { enPeers[i].rssi = rssi; enPeers[i].lastSeen = millis(); return i; }
  uint8_t k;
  if (enCount < EN_MAX) k = enCount++;
  else { k = 0; for (uint8_t i = 1; i < EN_MAX; i++) if (enPeers[i].lastSeen < enPeers[k].lastSeen) k = i; }
  memset(&enPeers[k], 0, sizeof(EnPeer));
  memcpy(enPeers[k].mac, mac, 6);
  snprintf(enPeers[k].name, sizeof enPeers[k].name, "%02X%02X%02X", mac[3], mac[4], mac[5]);
  enPeers[k].rssi = rssi;
  enPeers[k].lastSeen = millis();
  Serial.printf("ESP-NOW: nuevo equipo %02X:%02X:%02X:%02X:%02X:%02X\n", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  return k;
}

void enLogAdd(const char* s) {
  if (enLogN == 6) { for (uint8_t i = 1; i < 6; i++) memcpy(enLog[i - 1], enLog[i], sizeof enLog[0]); enLogN = 5; }
  snprintf(enLog[enLogN++], sizeof enLog[0], "%s", s);
}

void enHandle(const EnPacket &p) {
  if (p.len < 4 || memcmp(p.data, "S3N", 3) != 0) return;
  int k = enUpsert(p.mac, p.rssi);
  char type = p.data[3];
  if (type == 'H') {
    size_t n = min<size_t>(p.len - 4, sizeof enPeers[k].name - 1);
    memcpy(enPeers[k].name, p.data + 4, n);
    enPeers[k].name[n] = 0;
  } else if (type == 'P') {
    uint8_t r[16];
    uint8_t n = min<uint8_t>(p.len, sizeof r);
    memcpy(r, p.data, n);
    r[3] = 'R';
    netEspNowSend(p.mac, r, n);
  } else if (type == 'R' && p.len >= 10) {
    uint32_t ts;
    memcpy(&ts, p.data + 6, 4);
    enPongs++;
    enRttSum += millis() - ts;
    enPongRssi = p.rssi;
    memcpy(enPongMac, p.mac, 6);
    enPongNew = true;
  } else if (type == 'M') {
    char msg[26];
    snprintf(msg, sizeof msg, "%.8s: %.*s", enPeers[k].name, (int)min<int>(p.len - 4, 15), (const char*)p.data + 4);
    enLogAdd(msg);
    Serial.printf("ESP-NOW mensaje de %s: %.*s\n", enPeers[k].name, (int)(p.len - 4), (const char*)p.data + 4);
    notifyPush("ESP-NOW", msg);
  }
}

void enPump() {
  EnPacket p;
  while (netEspNowRecv(&p)) enHandle(p);
}

void enSendText(const uint8_t* mac, const char* txt) {
  uint8_t b[250];
  memcpy(b, "S3NM", 4);
  size_t n = min<size_t>(strlen(txt), sizeof b - 4);
  memcpy(b + 4, txt, n);
  netEspNowSend(mac, b, 4 + n);
  char l[26];
  snprintf(l, sizeof l, "yo: %.21s", txt);
  enLogAdd(l);
}

// Prueba de enlace con un equipo: ping cada 200 ms, % de respuestas, RTT y grafico de RSSI
void enLinkTest(uint8_t k) {
  uint8_t mac[6];
  memcpy(mac, enPeers[k].mac, 6);
  char name[17];
  strcpy(name, enPeers[k].name);
  uint32_t ok0, fail0;
  netEspNowSendStats(&ok0, &fail0);
  enPongs = 0; enRttSum = 0; enPongNew = false;
  uint16_t seq = 0;
  uint32_t sent = 0, tSend = 0, tDraw = 0;
  constexpr uint8_t HN = 114;
  static int8_t hist[HN];
  uint8_t hLen = 0;
  uint32_t lastPongs = 0, tSample = millis();
  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress) break;
    if (btn[B_ENTER].evPress) { sent = 0; enPongs = 0; enRttSum = 0; hLen = 0; netEspNowSendStats(&ok0, &fail0); }
    enPump();
    if (millis() - tSend >= 200) {
      tSend = millis();
      uint8_t b[10];
      memcpy(b, "S3NP", 4);
      seq++;
      memcpy(b + 4, &seq, 2);
      uint32_t ts = millis();
      memcpy(b + 6, &ts, 4);
      if (netEspNowSend(mac, b, sizeof b)) sent++;
    }
    if (millis() - tSample >= 1000) {          // un punto por segundo: RSSI si hubo respuesta
      tSample = millis();
      int8_t v = (enPongs != lastPongs && memcmp(enPongMac, mac, 6) == 0) ? enPongRssi : -127;
      lastPongs = enPongs;
      if (hLen < HN) hist[hLen++] = v;
      else { memmove(hist, hist + 1, HN - 1); hist[HN - 1] = v; }
    }
    if (millis() - tDraw > 250) {
      tDraw = millis();
      uint32_t ok, fail;
      netEspNowSendStats(&ok, &fail);
      ok -= ok0; fail -= fail0;
      char b[32];
      u8g2.clearBuffer();
      snprintf(b, sizeof b, "ENLACE %.12s", name);
      drawStatusBar(b, false);
      u8g2.setFont(u8g2_font_5x7_tr);
      snprintf(b, sizeof b, "Resp %lu/%lu (%lu%%)", (unsigned long)enPongs, (unsigned long)sent,
               (unsigned long)(sent ? enPongs * 100 / sent : 0));
      u8g2.drawStr(1, 20, b);
      snprintf(b, sizeof b, "RTT %lums  RSSI %d", (unsigned long)(enPongs ? enRttSum / enPongs : 0), enPongRssi);
      u8g2.drawStr(1, 28, b);
      snprintf(b, sizeof b, "ACK radio %lu ok %lu fallo", (unsigned long)ok, (unsigned long)fail);
      u8g2.drawStr(1, 36, b);
      const int top = 39, bot = 63, gx = 14;     // grafico de RSSI de las respuestas
      u8g2.setFont(u8g2_font_4x6_tr);
      const int8_t gl[2] = {-50, -80};
      for (uint8_t g = 0; g < 2; g++) {
        int y = bot - (gl[g] + 100) * (bot - top) / 70;
        for (int x = gx; x < 128; x += 3) u8g2.drawPixel(x, y);
        snprintf(b, sizeof b, "%d", -gl[g]);
        u8g2.drawStr(1, y + 3, b);
      }
      int px = -1, py = -1;
      for (uint8_t i = 0; i < hLen; i++) {
        int x = gx + i;
        if (hist[i] <= -127) { px = -1; u8g2.drawPixel(x, bot); continue; }
        int y = bot - (constrain((int)hist[i], -100, -30) + 100) * (bot - top) / 70;
        if (px >= 0) u8g2.drawLine(px, py, x, y); else u8g2.drawPixel(x, y);
        px = x; py = y;
      }
      u8g2.sendBuffer();
    }
    delay(2);
  }
  needRedraw = true;
}

void enMessages() {
  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress || btn[B_ENTER].evPress) break;
    enPump();
    u8g2.clearBuffer();
    drawStatusBar("MENSAJES ESP-NOW", false);
    u8g2.setFont(u8g2_font_5x7_tr);
    if (!enLogN) u8g2.drawStr(1, 30, "Sin mensajes todavia");
    for (uint8_t i = 0; i < enLogN; i++) u8g2.drawStr(1, 20 + i * 8, enLog[i]);
    u8g2.sendBuffer();
    delay(100);
  }
  needRedraw = true;
}

bool enFgActive = false;                       // el modo ESP-NOW de primer plano esta abierto (el fondo no lee la cola)

void espNowMode() {
  uint8_t ch = 1;
  if (WiFi.status() == WL_CONNECTED) {
    ch = WiFi.channel();
    if (ch != 1 && confirm("Usar canal 1?", "Desconecta el WiFi")) {
      autoAbort();
      WiFi.disconnect(false);
      delay(100);
      ch = 1;
    }
  }
  if (!netEspNowBegin(ch)) { popup("ESP-NOW no inicio", "", 0); return; }
  static const char* const KEYS[] = {"UP/DN|elegir equipo", "ENTER|enlace / mensaje", "BACK|salir",
                                     "Canal|todos en el mismo"};
  char st[26];
  snprintf(st, sizeof st, "Buscando en canal %u", ch);
  if (!modeIntro("ESP-NOW", KEYS, 4, 2000, st)) { if (!bgEspNowOn) netEspNowEnd(); autoT = millis() - 60000; return; }
  enFgActive = true;

  uint8_t sel = 0;
  uint32_t tHello = 0, tDraw = 0;
  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress) break;
    enPump();
    if (millis() - tHello > 2000) {            // "hola" por difusion: asi nos ven los demas
      tHello = millis();
      uint8_t b[24];
      memcpy(b, "S3NH", 4);
      size_t n = min<size_t>(strlen(devName), sizeof b - 4);
      memcpy(b + 4, devName, n);
      netEspNowSend(EN_BCAST, b, 4 + n);
    }
    if (enCount) {
      if (btn[B_UP].evStep)   { sel = (sel + enCount - 1) % enCount; tDraw = 0; }
      if (btn[B_DOWN].evStep) { sel = (sel + 1) % enCount; tDraw = 0; }
    }
    if (btn[B_ENTER].evPress) {
      static char acts[4][28];
      uint8_t na;
      if (enCount) {
        snprintf(acts[0], 28, "Enlace con %.14s", enPeers[sel].name);
        snprintf(acts[1], 28, "Mensaje a %.15s", enPeers[sel].name);
        strcpy(acts[2], "Mensaje a todos");
        strcpy(acts[3], "Ver mensajes");
        na = 4;
      } else {
        strcpy(acts[0], "Mensaje a todos");
        strcpy(acts[1], "Ver mensajes");
        na = 2;
      }
      int a = pickMenu("ESP-NOW", acts, na, 0);
      if (!enCount && a >= 0) a += 2;          // mismas acciones sin la parte de "equipo"
      static char txt[61] = "";
      switch (a) {
        case 0: enLinkTest(sel); break;
        case 1: if (textInput("Mensaje", txt, 60) && txt[0]) enSendText(enPeers[sel].mac, txt); break;
        case 2: if (textInput("Mensaje a todos", txt, 60) && txt[0]) enSendText(EN_BCAST, txt); break;
        case 3: enMessages(); break;
      }
      tDraw = 0;
      continue;
    }
    if (tDraw == 0 || millis() - tDraw > 400) {
      tDraw = millis();
      char b[32];
      u8g2.clearBuffer();
      snprintf(b, sizeof b, "ESP-NOW  canal %u", ch);
      drawStatusBar(b, false);
      u8g2.setFont(u8g2_font_5x7_tr);
      if (!enCount) {
        u8g2.drawStr(1, 24, "Buscando otros equipos...");
        u8g2.drawStr(1, 33, "(otro S3-OS o el Heltec");
        u8g2.drawStr(1, 41, " con heltec_e22_echo)");
      }
      for (uint8_t r = 0; r < 4 && r < enCount; r++) {
        uint8_t i = (sel >= 4 ? sel - 3 : 0) + r;
        if (i >= enCount) break;
        const EnPeer &p = enPeers[i];
        snprintf(b, sizeof b, "%-13.13s%4d %3lus", p.name, p.rssi, (unsigned long)((millis() - p.lastSeen) / 1000));
        int y = 13 + r * 10;
        if (i == sel) { u8g2.drawRBox(0, y, 128, 10, 2); u8g2.setDrawColor(0); }
        u8g2.drawStr(1, y + 8, b);
        u8g2.setDrawColor(1);
      }
      if (enLogN) u8g2.drawStr(1, 63, enLog[enLogN - 1]);   // ultimo mensaje
      u8g2.sendBuffer();
    }
    delay(5);
  }
  enFgActive = false;
  if (!bgEspNowOn) netEspNowEnd();             // con recepcion de fondo, ESP-NOW sigue activo
  autoT = millis() - 60000;                    // el auto-WiFi reconecta si se desconecto
  needRedraw = true;
}

// ======================= Detector de ataques deauth =======================
// Cuenta tramas de desautenticacion / desasociacion por segundo (modo promiscuo, solo escucha).
//   Mi red   se queda conectado y escucha el canal de tu router (lo normal: 0 por segundo)
//   Todos    salta por los canales 1-13 (necesita desconectar el WiFi mientras corre)
// Si pasa de 10 tramas/s avisa: queda en el registro, en la bandeja y por MQTT.
String macStr(const uint8_t* m) {
  char b[18];
  snprintf(b, sizeof b, "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
  return b;
}

void deauthDetector() {
  static char lm[2][28] = {"Mi red (sigue conectado)", "Todos los canales"};
  bool conn = WiFi.status() == WL_CONNECTED;
  int mode = conn ? pickMenu("DETECTOR ATAQUES", lm, 2, 0) : 1;
  if (mode < 0) return;
  if (mode == 1 && conn && !confirm("Desconecta el WiFi", "mientras escucha")) return;
  if (mode == 1) { autoAbort(); WiFi.disconnect(false); delay(100); }
  static const char* const KEYS[] = {"ENTER|reiniciar contadores", "BACK|salir", "Alerta|> 10 tramas/s",
                                     "Solo|escucha, no transmite"};
  if (!netDeauthStart()) { popup("No pudo escuchar", "", 0); return; }
  uint8_t ch = conn && mode == 0 ? WiFi.channel() : 1;
  if (mode == 1) esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
  if (!modeIntro("DETECTOR ATAQUES", KEYS, 4, 1500, "Escuchando")) { netDeauthStop(); autoT = millis() - 60000; return; }
  logEvent("Detector de ataques activo (%s)", mode ? "todos los canales" : "mi red");

  constexpr uint8_t HN = 124;
  static uint16_t hist[HN];
  uint8_t hLen = 0;
  uint32_t total = 0, peak = 0, perSec = 0, tSec = millis(), tHop = millis(), tDraw = 0, alerts = 0, tAlert = 0;
  uint32_t secAcc = 0;
  DeauthStats last = {};
  bool seen = false;
  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress) break;
    if (btn[B_ENTER].evPress) { total = peak = alerts = 0; hLen = 0; seen = false; tDraw = 0; }
    if (mode == 1 && millis() - tHop >= 300) {          // salto de canal
      tHop = millis();
      ch = ch % 13 + 1;
      esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
    }
    DeauthStats d;
    netDeauthTake(&d);
    uint32_t n = d.deauth + d.disassoc;
    if (n) { last = d; seen = true; secAcc += n; total += n; }
    if (millis() - tSec >= 1000) {
      tSec = millis();
      perSec = secAcc; secAcc = 0;
      if (perSec > peak) peak = perSec;
      if (hLen < HN) hist[hLen++] = perSec;
      else { memmove(hist, hist + 1, (HN - 1) * sizeof(hist[0])); hist[HN - 1] = perSec; }
      if (perSec > 10 && millis() - tAlert > 30000) {   // alerta (como mucho cada 30 s)
        tAlert = millis();
        alerts++;
        char msg[56];
        snprintf(msg, sizeof msg, "%lu deauth/s de %s", (unsigned long)perSec, macStr(last.lastSrc).c_str());
        logEvent("ALERTA ataque deauth: %s (BSSID %s, motivo %u)", msg, macStr(last.lastBssid).c_str(), last.lastReason);
        notifyPush("WiFi", msg);
        mqttPublishEvent("alerta", msg);
      }
      tDraw = 0;
    }
    if (tDraw == 0 || millis() - tDraw > 300) {
      tDraw = millis();
      char b[30];
      u8g2.clearBuffer();
      snprintf(b, sizeof b, "ATAQUES c%u%s", ch, mode ? " salto" : "");
      drawStatusBar(b, false);
      bool alarm = perSec > 10;
      if (alarm && (millis() / 300) % 2) { u8g2.drawBox(0, 12, 128, 11); u8g2.setDrawColor(0); }
      u8g2.setFont(u8g2_font_6x10_tr);
      snprintf(b, sizeof b, alarm ? "ALERTA %lu/s" : "%lu/s  normal", (unsigned long)perSec);
      if (!alarm && perSec) snprintf(b, sizeof b, "%lu/s  (bajo)", (unsigned long)perSec);
      u8g2.drawStr(2, 21, b);
      u8g2.setDrawColor(1);
      u8g2.setFont(u8g2_font_5x7_tr);
      snprintf(b, sizeof b, "total %lu pico %lu/s alr %lu", (unsigned long)total, (unsigned long)peak, (unsigned long)alerts);
      u8g2.drawStr(1, 31, b);
      if (seen) {
        snprintf(b, sizeof b, "de %s", macStr(last.lastSrc).c_str());
        u8g2.drawStr(1, 39, b);
      } else {
        u8g2.drawStr(1, 39, "sin tramas sospechosas");
      }
      uint16_t mx = 10;
      for (uint8_t i = 0; i < hLen; i++) if (hist[i] > mx) mx = hist[i];
      const int top = 42, bot = 63;
      u8g2.drawFrame(1, top, 126, bot - top + 1);
      int ty = bot - 10 * (bot - top - 2) / mx;          // linea del umbral (10/s)
      for (int x = 2; x < 126; x += 3) u8g2.drawPixel(x, ty);
      for (uint8_t i = 0; i < hLen; i++) {
        int h = hist[i] * (bot - top - 2) / mx;
        if (h) u8g2.drawVLine(2 + i, bot - h, h);
      }
      u8g2.sendBuffer();
    }
    delay(5);
  }
  netDeauthStop();
  logEvent("Detector de ataques detenido (%lu tramas, %lu alertas)", (unsigned long)total, (unsigned long)alerts);
  autoT = millis() - 60000;
  needRedraw = true;
}

// ---- Submenu dedicado: Radio > WiFi 2.4GHz ----
void wifiToolsMenu() {
  static char labels[8][28] = {"Canales 2.4GHz", "Medidor de senal", "Monitor de paquetes", "Detector de ataques",
                               "Diagnostico de red", "Dispositivos en red", "Ping continuo", "ESP-NOW (sin router)"};
  uint8_t sel = 0;
  while (true) {
    int r = pickMenu("RADIO: WiFi", labels, 8, sel);
    if (r < 0) return;
    sel = r;
    switch (r) {
      case 0: wifiChannels(); break;
      case 1: wifiMeter(); break;
      case 2: wifiMonitor(); break;
      case 3: deauthDetector(); break;
      case 4: wifiDiag(); break;
      case 5: netDevices(); break;
      case 6: pingMenu(); break;
      case 7: espNowMode(); break;
    }
  }
}
