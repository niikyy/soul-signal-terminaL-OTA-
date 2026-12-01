// ======================= Fase 5 (sistema y robustez) + Fase 7 (arranque dual) =======================
// Parte de S3-OS (va junto a os_s3.ino; el IDE/PlatformIO une todos los .ino en uno).
//
//   Informe de errores  si S3-OS se reinicio por un panic / watchdog / brownout, al arrancar muestra
//                       el motivo, la tarea y la direccion (del coredump que el ESP32 guarda en flash),
//                       lo guarda en el registro y en "Ultimo error".
//   Registro            Sistema > Registro: eventos guardados en LittleFS (ver sys_log.cpp).
//   Perfil de energia   Normal (160 MHz), Ahorro (80 MHz, ahorro de WiFi) o Maximo (240 MHz, WiFi sin ahorro).
//   PIN de bloqueo      4 pulsaciones de botones (p. ej. UP UP ENTER BACK). Se pide al encender y
//                       protege el portal web (usuario "s3os", clave = el PIN en letras U/D/E/B) y la
//                       consola BLE ("pin UUEB"). 3 errores = espera creciente.
//   MQTT                Red > MQTT: estado y configuracion (la conexion corre en mqtt_client.cpp).
//   Arranque dual       con la tabla partitions_dual.csv (env os_s3_dual): selector al encender
//                       (ENTER/espera = S3-OS, BACK = Meshtastic), Sistema > Arrancar Meshtastic, y el
//                       OTA de S3-OS nunca escribe en la particion de Meshtastic.

#include "os_s3.h"                     // tipos y funciones compartidas (para el IntelliSense de VS Code)
#include "esp_core_dump.h"

// ---------------- Informe de errores (panic / watchdog / brownout) ----------------
bool resetWasCrash(esp_reset_reason_t r) {
  return r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT || r == ESP_RST_BROWNOUT;
}

void crashCheckAtBoot() {
  esp_reset_reason_t r = esp_reset_reason();
  logEvent("Arranque v%s, motivo: %s", osVersionStr(), resetReason());
  if (!resetWasCrash(r)) return;

  char l1[40] = "", l2[40] = "", l3[40] = "", why[80] = "";
  snprintf(l1, sizeof l1, "Motivo: %s", resetReason());
  if (r != ESP_RST_BROWNOUT && esp_core_dump_image_check() == ESP_OK) {
    esp_core_dump_summary_t* s = (esp_core_dump_summary_t*)calloc(1, sizeof(esp_core_dump_summary_t));
    if (s && esp_core_dump_get_summary(s) == ESP_OK) {
      snprintf(l2, sizeof l2, "Tarea %.15s PC 0x%08lX", s->exc_task, (unsigned long)s->exc_pc);
      char bt[160] = "";
      size_t o = 0;
      for (uint32_t i = 0; i < s->exc_bt_info.depth && i < 8 && o < sizeof bt - 12; i++)
        o += snprintf(bt + o, sizeof bt - o, "0x%08lX ", (unsigned long)s->exc_bt_info.bt[i]);
      logEvent("CRASH tarea=%s pc=0x%08lX bt=%s", s->exc_task, (unsigned long)s->exc_pc, bt);
      Serial.println("Para decodificar el backtrace: pio device monitor (filtro esp32_exception_decoder) o");
      Serial.println("xtensa-esp32s3-elf-addr2line -pfiaC -e .pio/build/os_s3/firmware.elf <direcciones>");
    }
    free(s);
    if (esp_core_dump_get_panic_reason(why, sizeof why) == ESP_OK) {
      snprintf(l3, sizeof l3, "%.38s", why);
      logEvent("CRASH motivo: %s", why);
    }
    esp_core_dump_image_erase();               // ya se informo: no repetirlo en el proximo arranque
  } else if (r == ESP_RST_BROWNOUT) {
    strcpy(l2, "Bajo voltaje: revisa la fuente");
    strcpy(l3, "o el consumo al transmitir");
    logEvent("CRASH: brownout (caida de tension)");
  }
  // guarda el resumen para Sistema > Ultimo error
  Preferences p;
  p.begin("sys", false);
  p.putString("crash", String(l1) + "\n" + l2 + "\n" + l3);
  p.end();

  uint32_t t0 = millis();
  while (millis() - t0 < 15000) {
    pollButtons();
    if (btn[B_ENTER].evPress || btn[B_BACK].evPress) break;
    u8g2.clearBuffer();
    drawStatusBar("SE REINICIO POR ERROR", false);
    u8g2.setFont(u8g2_font_5x7_tr);
    u8g2.drawStr(1, 21, l1);
    u8g2.drawStr(1, 30, l2);
    u8g2.drawStr(1, 39, l3);
    u8g2.drawStr(1, 50, "Detalle en Sistema > Registro");
    u8g2.drawStr(1, 62, "ENTER: continuar");
    u8g2.sendBuffer();
    delay(30);
  }
  needRedraw = true;
}

void crashShowLast() {
  Preferences p;
  p.begin("sys", true);
  String c = p.getString("crash", "");
  p.end();
  if (!c.length()) { popup("Sin errores", "registrados", 0); return; }
  String ls[3];
  int a = 0;
  for (int i = 0; i < 3; i++) { int b = c.indexOf('\n', a); ls[i] = b < 0 ? c.substring(a) : c.substring(a, b); a = b < 0 ? c.length() : b + 1; }
  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress || btn[B_ENTER].evPress) break;
    u8g2.clearBuffer();
    drawStatusBar("ULTIMO ERROR", false);
    u8g2.setFont(u8g2_font_5x7_tr);
    for (int i = 0; i < 3; i++) u8g2.drawStr(1, 22 + i * 9, ls[i].c_str());
    u8g2.drawStr(1, 62, "BACK: volver");
    u8g2.sendBuffer();
    delay(50);
  }
  needRedraw = true;
}

// ---------------- Visor del registro ----------------
// Las lineas largas se parten en renglones de 25 caracteres. UP/DOWN desplaza, ENTER largo borra.
void logViewer() {
  String txt = logTail(6000);
  if (!logFsOk()) { popup("Sin LittleFS", "no hay registro", 0); return; }
  // partir en renglones
  static char rows[300][26];
  uint16_t n = 0;
  int i = 0, L = txt.length();
  while (i < L && n < 300) {
    int e = txt.indexOf('\n', i);
    if (e < 0) e = L;
    int s = i;
    bool firstPart = true;
    while (s < e && n < 300) {
      int w = firstPart ? 25 : 23;
      int take = min(w, e - s);
      if (firstPart) snprintf(rows[n], 26, "%.*s", take, txt.c_str() + s);
      else snprintf(rows[n], 26, "  %.*s", take, txt.c_str() + s);
      n++; s += take; firstPart = false;
    }
    i = e + 1;
  }
  int top = n > 6 ? n - 6 : 0;                 // empieza mostrando lo mas reciente
  bool redraw = true;
  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress) break;
    if (btn[B_UP].evStep && top > 0) { top--; redraw = true; }
    if (btn[B_DOWN].evStep && top + 6 < n) { top++; redraw = true; }
    if (btn[B_ENTER].evLong) {
      if (confirm("Borrar registro?", "no se puede deshacer")) { logClear(); logEvent("Registro borrado"); popup("Registro borrado", "", 1200); break; }
      redraw = true;
    }
    if (redraw) {
      redraw = false;
      char b[28];
      u8g2.clearBuffer();
      snprintf(b, sizeof b, "REGISTRO %u/%u", (unsigned)min<int>(top + 6, n), n);
      drawStatusBar(b, false);
      u8g2.setFont(u8g2_font_5x7_tr);
      if (!n) u8g2.drawStr(1, 30, "(vacio)");
      for (uint8_t r = 0; r < 6 && top + r < n; r++) u8g2.drawStr(1, 20 + r * 8, rows[top + r]);
      u8g2.setFont(u8g2_font_4x6_tr);
      snprintf(b, sizeof b, "%u KB  ENTER largo: borrar", (unsigned)(logSizeBytes() / 1024));
      u8g2.drawStr(1, 64, b);
      u8g2.sendBuffer();
    }
    delay(10);
  }
  needRedraw = true;
}

// ---------------- Perfiles de energia ----------------
const char* const PWR_LBL[3] = {"Normal", "Ahorro", "Maximo"};

void applyPower() {
  const uint32_t MHZ[3] = {160, 80, 240};
  uint8_t p = cfg.power < 3 ? cfg.power : 0;
  setCpuFrequencyMhz(MHZ[p]);
  applyPowerWifi();
}

void applyPowerWifi() {
  if (WiFi.getMode() == WIFI_OFF) return;
  WiFi.setSleep(cfg.power != PWR_MAX);         // ahorro del modem salvo en Maximo
}

// ---------------- PIN de bloqueo ----------------
// Se guarda como 4 letras U/D/E/B en NVS "cfg"/"pin". Vacio = sin PIN.
char pinCode[8] = "";
bool pinLoaded = false;

void pinLoad() {
  if (pinLoaded) return;
  Preferences p;
  p.begin("cfg", true);
  String s = p.getString("pin", "");
  p.end();
  snprintf(pinCode, sizeof pinCode, "%s", s.c_str());
  pinLoaded = true;
}

bool pinIsSet() { pinLoad(); return pinCode[0] != 0; }
const char* pinGet() { pinLoad(); return pinCode; }

bool pinCheck(const char* seq) {
  pinLoad();
  if (!pinCode[0]) return true;
  if (strlen(seq) != strlen(pinCode)) return false;
  for (size_t i = 0; seq[i]; i++) if (toupper(seq[i]) != pinCode[i]) return false;
  return true;
}

// Lee 4 pulsaciones. Devuelve false si se dejo pasar el tiempo (para poder redibujar/esperar)
bool pinRead(const char* title, const char* hint, char* out) {
  uint8_t n = 0;
  uint32_t tLast = millis();
  while (n < 4) {
    pollButtons();
    const char keys[4] = {'U', 'D', 'E', 'B'};
    for (uint8_t k = 0; k < 4; k++) if (btn[k].evPress) { out[n++] = keys[k]; tLast = millis(); }
    if (n && millis() - tLast > 8000) n = 0;   // si se queda a medias, vuelve a empezar
    u8g2.clearBuffer();
    drawStatusBar(title, false);
    u8g2.setFont(u8g2_font_6x10_tr);
    u8g2.drawStr((128 - u8g2.getStrWidth(hint)) / 2, 26, hint);
    for (uint8_t i = 0; i < 4; i++) {
      int x = 25 + i * 22;
      if (i < n) u8g2.drawDisc(x + 6, 42, 5); else u8g2.drawCircle(x + 6, 42, 5);
    }
    u8g2.setFont(u8g2_font_5x7_tr);
    u8g2.drawStr(1, 62, "4 botones: UP DOWN ENTER BACK");
    u8g2.sendBuffer();
    delay(10);
  }
  out[4] = 0;
  return true;
}

void pinLock(const char* why) {
  if (!pinIsSet()) return;
  uint8_t fails = 0;
  while (true) {
    char s[6];
    pinRead("BLOQUEADO", why, s);
    if (pinCheck(s)) {
      if (fails) logEvent("PIN correcto tras %u intentos fallidos (%s)", fails, why);
      needRedraw = true;
      return;
    }
    fails++;
    logEvent("PIN incorrecto (%s), intento %u", why, fails);
    if (fails >= 3) {                          // espera creciente: 30 s, 60 s, 120 s... (max 10 min)
      uint32_t wait = min<uint32_t>(30000UL << min<uint8_t>(fails - 3, 5), 600000UL);
      uint32_t t0 = millis();
      while (millis() - t0 < wait) {
        char b[24];
        u8g2.clearBuffer();
        drawStatusBar("BLOQUEADO", false);
        u8g2.setFont(u8g2_font_6x10_tr);
        u8g2.drawStr(4, 30, "Demasiados intentos");
        snprintf(b, sizeof b, "Espera %lu s", (unsigned long)((wait - (millis() - t0)) / 1000));
        u8g2.drawStr(4, 46, b);
        u8g2.sendBuffer();
        delay(200);
      }
    } else {
      popup("PIN incorrecto", "", 1200);
    }
  }
}

void pinSave(const char* code) {
  Preferences p;
  p.begin("cfg", false);
  p.putString("pin", code);
  p.end();
  snprintf(pinCode, sizeof pinCode, "%s", code);
}

void pinMenu() {
  if (pinIsSet()) {
    char s[6];
    pinRead("PIN ACTUAL", "Ingresa el PIN", s);
    if (!pinCheck(s)) { logEvent("PIN incorrecto (cambiar PIN)"); popup("PIN incorrecto", "", 1500); return; }
    static char lb[2][28] = {"Cambiar PIN", "Quitar PIN"};
    int r = pickMenu("PIN DE BLOQUEO", lb, 2, 0);
    if (r < 0) return;
    if (r == 1) { pinSave(""); logEvent("PIN desactivado"); popup("PIN desactivado", "", 1500); return; }
  }
  char a[6], b[6];
  pinRead("NUEVO PIN", "Ingresa 4 botones", a);
  pinRead("NUEVO PIN", "Repitelo", b);
  if (strcmp(a, b) != 0) { popup("No coinciden", "PIN sin cambios", 0); return; }
  pinSave(a);
  logEvent("PIN de bloqueo cambiado");
  popup("PIN guardado", "Se pide al encender", 0);
}

// ---------------- MQTT (pantalla) ----------------
void mqttMenu() {
  static char lb[8][28];
  uint8_t sel = 0;
  while (true) {
    uint32_t in, out;
    mqttStats(&in, &out);
    snprintf(lb[0], 28, "Activo: %s", mqttCfg.en ? "Si" : "No");
    snprintf(lb[1], 28, "Estado: %s", !mqttCfg.en ? "-" : mqttConnected() ? "conectado" : (WiFi.status() == WL_CONNECTED ? "conectando" : "sin WiFi"));
    snprintf(lb[2], 28, "Broker: %.18s", mqttCfg.host[0] ? mqttCfg.host : "(falta)");
    snprintf(lb[3], 28, "Puerto: %u", mqttCfg.port);
    snprintf(lb[4], 28, "Usuario: %.17s", mqttCfg.user[0] ? mqttCfg.user : "(ninguno)");
    strcpy(lb[5], "Clave: ****");
    snprintf(lb[6], 28, "Topic: %.19s", mqttCfg.base);
    snprintf(lb[7], 28, "Mensajes in %lu out %lu", (unsigned long)in, (unsigned long)out);
    int r = pickMenu("MQTT", lb, 8, sel);
    if (r < 0) return;
    sel = r;
    char tmp[64];
    switch (r) {
      case 0: mqttCfg.en = !mqttCfg.en; mqttSave(); logEvent("MQTT %s", mqttCfg.en ? "activado" : "desactivado"); break;
      case 2: snprintf(tmp, sizeof tmp, "%s", mqttCfg.host); if (textInput("Broker (host)", tmp, 63)) { strcpy(mqttCfg.host, tmp); mqttSave(); } break;
      case 3: snprintf(tmp, sizeof tmp, "%u", mqttCfg.port); if (textInput("Puerto", tmp, 5)) { int p = atoi(tmp); if (p > 0 && p < 65536) { mqttCfg.port = p; mqttSave(); } } break;
      case 4: snprintf(tmp, sizeof tmp, "%s", mqttCfg.user); if (textInput("Usuario", tmp, 31)) { strcpy(mqttCfg.user, tmp); mqttSave(); } break;
      case 5: tmp[0] = 0; if (textInput("Clave", tmp, 63)) { strcpy(mqttCfg.pass, tmp); mqttSave(); } break;
      case 6: snprintf(tmp, sizeof tmp, "%s", mqttCfg.base); if (textInput("Prefijo de topics", tmp, 47) && tmp[0]) { strcpy(mqttCfg.base, tmp); mqttSave(); } break;
      default: break;
    }
  }
}

// ---------------- Arranque dual con Meshtastic ----------------
const esp_partition_t* meshPartition() {
  return esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, "mesh");
}

bool meshAvailable() {
  const esp_partition_t* p = meshPartition();
  esp_app_desc_t d;
  return p && esp_ota_get_partition_description(p, &d) == ESP_OK;
}

// Slot de S3-OS donde escribir un OTA: el otro de app0/app1 (nunca "mesh")
const char* otaTargetLabel() {
  const esp_partition_t* run = esp_ota_get_running_partition();
  return (run && strcmp(run->label, "app0") == 0) ? "app1" : "app0";
}

// Recuerda en NVS en que slot esta S3-OS (el parche de Meshtastic lo usa para volver)
void dualRememberSlot() {
  const esp_partition_t* run = esp_ota_get_running_partition();
  if (!run || !meshPartition()) return;
  Preferences p;
  p.begin("dual", false);
  if (p.getString("s3slot", "") != run->label) p.putString("s3slot", run->label);
  p.end();
}

void bootMeshtastic() {
  const esp_partition_t* p = meshPartition();
  esp_app_desc_t d;
  if (!p || esp_ota_get_partition_description(p, &d) != ESP_OK) { popup("Meshtastic no", "esta instalado", 0); return; }
  dualRememberSlot();
  logEvent("Arrancando Meshtastic %s", d.version);
  drawDialog("Arrancando", "Meshtastic...", "");
  if (esp_ota_set_boot_partition(p) != ESP_OK) { popup("No pudo cambiar", "la particion", 0); return; }
  delay(300);
  esp_restart();
}

void bootSelector() {
  dualRememberSlot();
  if (!meshAvailable()) return;
  esp_app_desc_t d;
  esp_ota_get_partition_description(meshPartition(), &d);
  const uint32_t DUR = 3000;
  uint32_t t0 = millis();
  while (millis() - t0 < DUR) {
    pollButtons();
    if (btn[B_ENTER].evPress) break;
    if (btn[B_BACK].evPress) { bootMeshtastic(); break; }
    char b[30];
    u8g2.clearBuffer();
    drawStatusBar("ARRANQUE", false);
    u8g2.setFont(u8g2_font_6x10_tr);
    u8g2.drawRBox(1, 15, 40, 11, 2); u8g2.setDrawColor(0); u8g2.drawStr(5, 24, "ENTER"); u8g2.setDrawColor(1);
    snprintf(b, sizeof b, "S3-OS v%s", osVersionStr());
    u8g2.drawStr(46, 24, b);
    u8g2.drawRBox(1, 30, 40, 11, 2); u8g2.setDrawColor(0); u8g2.drawStr(8, 39, "BACK"); u8g2.setDrawColor(1);
    snprintf(b, sizeof b, "Mesh %.9s", d.version);
    u8g2.drawStr(46, 39, b);
    drawProgress(1, 47, 126, 6, (uint8_t)((millis() - t0) * 100 / DUR));
    u8g2.setFont(u8g2_font_5x7_tr);
    u8g2.drawStr(1, 63, "Sin tocar nada: S3-OS");
    u8g2.sendBuffer();
    delay(20);
  }
  needRedraw = true;
}

// Instala la imagen de la APP de Meshtastic (no el .factory.bin) desde una URL en su particion.
// Lo usa el portal web. Devuelve "" si salio bien o el error.
String meshInstallFromUrl(const String &url) {
  if (!meshPartition()) return "Esta compilacion no tiene particion 'mesh' (usa el env os_s3_dual)";
  if (WiFi.status() != WL_CONNECTED) return "S3-OS no tiene internet";
  WiFiClientSecure sec;
  sec.setInsecure();
  WiFiClient plain;
  HTTPClient http;
  bool ok = url.startsWith("https://") ? http.begin(sec, url) : http.begin(plain, url);
  if (!ok) return "URL invalida";
  http.setReuse(false);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setTimeout(15000);
  int code = http.GET();
  if (code != 200) { http.end(); return "HTTP " + String(code); }
  int total = http.getSize();
  const esp_partition_t* mp = meshPartition();
  if (total <= 0 || (uint32_t)total > mp->size) { http.end(); return "Tamano invalido (" + String(total) + ")"; }
  WiFiClient* s = http.getStreamPtr();
  uint8_t buf[1024];
  // los primeros bytes: debe ser una imagen de APP (magia 0xE9 + descriptor de app en 0x20)
  size_t got = 0;
  uint32_t t0 = millis();
  while (got < 64 && millis() - t0 < 10000) { int a = s->available(); if (a > 0) got += s->readBytes(buf + got, min<int>(a, 64 - got)); else delay(5); }
  if (got < 64 || buf[0] != 0xE9 || !(buf[32] == 0x32 && buf[33] == 0x54 && buf[34] == 0xCD && buf[35] == 0xAB)) {
    http.end();
    return "No es la imagen de la app (usa el .bin de app, no el .factory.bin: ver tools/extract_app.py)";
  }
  if (!Update.begin(total, U_FLASH, -1, LOW, "mesh")) { http.end(); return "Update.begin fallo"; }
  Update.write(buf, got);
  size_t done = got;
  t0 = millis();
  while (done < (size_t)total && millis() - t0 < 120000) {
    int a = s->available();
    if (a <= 0) { delay(2); continue; }
    int r = s->readBytes(buf, min<int>(a, sizeof buf));
    if (Update.write(buf, r) != (size_t)r) break;
    done += r;
    u8g2.clearBuffer();
    drawStatusBar("INSTALANDO MESH", false);
    u8g2.setFont(u8g2_font_6x10_tr);
    char b[24];
    snprintf(b, sizeof b, "%u / %u KB", (unsigned)(done >> 10), (unsigned)(total >> 10));
    u8g2.drawStr(2, 30, b);
    drawProgress(2, 36, 124, 10, (uint8_t)((uint64_t)done * 100 / total));
    u8g2.sendBuffer();
  }
  http.end();
  // Update no debe cambiar el arranque: solo dejamos la imagen escrita (Update.end(true) la marcaria
  // como siguiente arranque, asi que despues se restaura el slot actual de S3-OS)
  if (done != (size_t)total || !Update.end(true)) { Update.abort(); needRedraw = true; return "Descarga incompleta"; }
  esp_ota_set_boot_partition(esp_ota_get_running_partition());
  needRedraw = true;
  logEvent("Meshtastic instalado desde URL (%u bytes)", (unsigned)total);
  return "";
}
