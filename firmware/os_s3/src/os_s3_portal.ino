// ======================= Portal web de configuracion + Reloj y clima =======================
// Parte de S3-OS (va junto a os_s3.ino; el IDE/PlatformIO une todos los .ino en uno).
//
// PORTAL (Red > Portal web)
//   S3-OS crea su propia red WiFi "S3-OS-XXXX" con una clave al azar de 8 digitos (se ve en la
//   pantalla) y abre una pagina de configuracion. Al conectarse, el celular suele abrirla solo
//   (portal cautivo); si no, entrar a http://192.168.4.1. Si S3-OS ya esta conectado a tu WiFi,
//   la misma pagina tambien responde en su IP de tu red.
//   Desde ahi: redes WiFi guardadas, nombre, zona horaria, brillo, auto-sleep, URL de OTA,
//   parametros LoRa, ciudad del clima, switches y reinicio. Nada de escribir claves con 4 botones.
//
// RELOJ Y CLIMA (Red > Reloj y clima)
//   Hora grande (NTP) y el clima actual de Open-Meteo (gratis, sin clave): temperatura, estado,
//   max/min del dia y humedad. ENTER actualiza, ENTER largo cambia la ciudad, UP/DOWN detalle.

#include "os_s3.h"                     // tipos y funciones compartidas (para el IntelliSense de VS Code)

// ---------------- Configuracion del clima (NVS "wx") ----------------
char    wxCity[40] = "";
float   wxLat = 0, wxLon = 0;
bool    wxLoaded = false;
Weather wx = {};

void wxLoad() {
  if (wxLoaded) return;
  Preferences p;
  p.begin("wx", true);
  String c = p.getString("city", "");
  wxLat = p.getFloat("lat", 0);
  wxLon = p.getFloat("lon", 0);
  p.end();
  snprintf(wxCity, sizeof wxCity, "%s", c.c_str());
  wxLoaded = true;
}

void wxSave() {
  Preferences p;
  p.begin("wx", false);
  p.putString("city", wxCity);
  p.putFloat("lat", wxLat);
  p.putFloat("lon", wxLon);
  p.end();
}

String urlEncode(const char* s) {
  String o;
  const char* hex = "0123456789ABCDEF";
  for (; *s; s++) {
    uint8_t c = (uint8_t)*s;
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += (char)c;
    else if (c == ' ') o += "%20";
    else { o += '%'; o += hex[c >> 4]; o += hex[c & 15]; }
  }
  return o;
}

// GET https a una API JSON. El cliente va ANTES que HTTPClient (ver otaCheck: si no, crash en lwIP).
bool httpGetJson(const String &url, JsonDocument &doc) {
  if (WiFi.status() != WL_CONNECTED) return false;
  WiFiClientSecure sec;
  sec.setInsecure();                   // datos publicos (clima): no se valida el certificado
  HTTPClient http;
  if (!http.begin(sec, url)) return false;
  http.setReuse(false);
  http.setTimeout(8000);
  http.setUserAgent("S3-OS");
  int code = http.GET();
  bool ok = false;
  if (code == 200) ok = !deserializeJson(doc, http.getString());
  else Serial.printf("HTTP %d en %s\n", code, url.c_str());
  http.end();
  return ok;
}

// Ciudad -> latitud/longitud (geocodificacion de Open-Meteo). Guarda en NVS si la encuentra.
bool wxGeocode(const char* city) {
  JsonDocument doc;
  String url = String("https://geocoding-api.open-meteo.com/v1/search?count=1&language=es&format=json&name=") + urlEncode(city);
  if (!httpGetJson(url, doc)) return false;
  JsonVariant r = doc["results"][0];
  if (r.isNull()) return false;
  wxLat = r["latitude"] | 0.0f;
  wxLon = r["longitude"] | 0.0f;
  const char* nm = r["name"] | city;
  const char* co = r["country_code"] | "";
  snprintf(wxCity, sizeof wxCity, "%s%s%s", nm, co[0] ? ", " : "", co);
  wxSave();
  wx.valid = false;
  Serial.printf("Clima: %s -> %.4f, %.4f\n", wxCity, wxLat, wxLon);
  return true;
}

bool wxFetch() {
  wxLoad();
  if (!wxCity[0]) return false;
  JsonDocument doc;
  char url[260];
  snprintf(url, sizeof url,
           "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
           "&current=temperature_2m,relative_humidity_2m,apparent_temperature,weather_code,wind_speed_10m,is_day"
           "&daily=temperature_2m_max,temperature_2m_min&timezone=auto&forecast_days=1",
           wxLat, wxLon);
  if (!httpGetJson(url, doc)) return false;
  JsonVariant c = doc["current"];
  if (c.isNull()) return false;
  wx.temp  = c["temperature_2m"] | NAN;
  wx.feels = c["apparent_temperature"] | NAN;
  wx.hum   = c["relative_humidity_2m"] | NAN;
  wx.wind  = c["wind_speed_10m"] | NAN;
  wx.code  = c["weather_code"] | -1;
  wx.isDay = (c["is_day"] | 1) != 0;
  wx.tmax  = doc["daily"]["temperature_2m_max"][0] | NAN;
  wx.tmin  = doc["daily"]["temperature_2m_min"][0] | NAN;
  wx.fetchedAt = millis();
  wx.valid = true;
  Serial.printf("Clima %s: %.1fC, codigo %d, hum %.0f%%, max %.1f min %.1f\n", wxCity, wx.temp, wx.code, wx.hum, wx.tmax, wx.tmin);
  return true;
}

// Codigos WMO -> texto corto
const char* wxText(int c) {
  switch (c) {
    case 0: return "Despejado";
    case 1: return "Casi despejado";
    case 2: return "Parcial nublado";
    case 3: return "Nublado";
    case 45: case 48: return "Niebla";
    case 51: case 53: case 55: return "Llovizna";
    case 56: case 57: return "Llovizna helada";
    case 61: return "Lluvia debil";
    case 63: return "Lluvia";
    case 65: return "Lluvia fuerte";
    case 66: case 67: return "Lluvia helada";
    case 71: case 73: case 75: return "Nieve";
    case 77: return "Nieve granular";
    case 80: case 81: case 82: return "Chubascos";
    case 85: case 86: return "Chubasco nieve";
    case 95: return "Tormenta";
    case 96: case 99: return "Tormenta granizo";
    default: return "-";
  }
}

// Iconos del clima dibujados con primitivas (caja de 20x18 en x, y)
void wxCloud(int cx, int cy) {
  u8g2.drawDisc(cx - 5, cy, 3);
  u8g2.drawDisc(cx, cy - 2, 4);
  u8g2.drawDisc(cx + 5, cy, 3);
  u8g2.drawBox(cx - 5, cy, 11, 4);
}

void wxIcon(int x, int y, int code, bool day) {
  if (code == 0 || code == 1) {
    if (day) {                                 // sol con rayos
      u8g2.drawDisc(x + 10, y + 9, 4);
      for (uint8_t a = 0; a < 8; a++) {
        float r = a * PI / 4;
        u8g2.drawLine(x + 10 + cos(r) * 6, y + 9 + sin(r) * 6, x + 10 + cos(r) * 8, y + 9 + sin(r) * 8);
      }
    } else {                                   // luna
      u8g2.drawDisc(x + 10, y + 9, 7);
      u8g2.setDrawColor(0);
      u8g2.drawDisc(x + 13, y + 6, 6);
      u8g2.setDrawColor(1);
    }
    return;
  }
  if (code == 2) {                             // sol (o luna) detras de una nube
    if (day) u8g2.drawCircle(x + 6, y + 6, 4); else u8g2.drawCircle(x + 6, y + 6, 4, U8G2_DRAW_UPPER_LEFT | U8G2_DRAW_LOWER_LEFT);
    u8g2.setDrawColor(0); u8g2.drawBox(x + 5, y + 8, 14, 9); u8g2.setDrawColor(1);
    wxCloud(x + 12, y + 11);
    return;
  }
  if (code == 45 || code == 48) {              // niebla
    for (uint8_t i = 0; i < 4; i++) u8g2.drawHLine(x + 2 + (i % 2) * 2, y + 4 + i * 4, 15);
    return;
  }
  wxCloud(x + 10, y + 6);
  if ((code >= 51 && code <= 67) || (code >= 80 && code <= 82)) {          // lluvia
    for (uint8_t i = 0; i < 3; i++) u8g2.drawLine(x + 6 + i * 4, y + 12, x + 4 + i * 4, y + 17);
  } else if ((code >= 71 && code <= 77) || code == 85 || code == 86) {     // nieve
    for (uint8_t i = 0; i < 3; i++) { u8g2.drawPixel(x + 5 + i * 5, y + 13); u8g2.drawPixel(x + 7 + i * 5, y + 16); }
  } else if (code >= 95) {                                                 // tormenta
    u8g2.drawLine(x + 11, y + 11, x + 8, y + 15);
    u8g2.drawLine(x + 8, y + 15, x + 12, y + 15);
    u8g2.drawLine(x + 12, y + 15, x + 9, y + 19);
  }
}

void drawDegree(int x, int y) { u8g2.drawCircle(x, y, 1); }

// ---------------- Pantalla: Reloj y clima ----------------
const char* const DIAS[7]   = {"Dom", "Lun", "Mar", "Mie", "Jue", "Vie", "Sab"};
const char* const MESES[12] = {"Ene", "Feb", "Mar", "Abr", "May", "Jun", "Jul", "Ago", "Sep", "Oct", "Nov", "Dic"};

void clockDraw(uint8_t page, const char* status) {
  char b[40];
  u8g2.clearBuffer();
  struct tm t;
  bool have = timeValid();
  if (have) { time_t now = time(nullptr); localtime_r(&now, &t); }
  u8g2.setFont(u8g2_font_5x7_tr);
  if (have) { snprintf(b, sizeof b, "%s %02d %s %d", DIAS[t.tm_wday], t.tm_mday, MESES[t.tm_mon], t.tm_year + 1900); u8g2.drawStr(0, 7, b); }
  else u8g2.drawStr(0, 7, "Sin hora (conecta WiFi)");
  if (wxCity[0]) { snprintf(b, sizeof b, "%.10s", wxCity); u8g2.drawStr(128 - u8g2.getStrWidth(b), 7, b); }

  if (page == 0) {
    // hora grande
    u8g2.setFont(u8g2_font_logisoso24_tn);
    if (have) snprintf(b, sizeof b, "%02d:%02d", t.tm_hour, t.tm_min); else strcpy(b, "--:--");
    int w = u8g2.getStrWidth(b);
    int x = (128 - w - 14) / 2;
    u8g2.drawStr(x, 35, b);
    u8g2.setFont(u8g2_font_6x10_tr);
    if (have) { snprintf(b, sizeof b, "%02d", t.tm_sec); u8g2.drawStr(x + w + 2, 35, b); }
    u8g2.drawHLine(0, 39, 128);
    // clima
    if (wx.valid) {
      wxIcon(0, 43, wx.code, wx.isDay);
      u8g2.setFont(u8g2_font_helvB12_tr);
      snprintf(b, sizeof b, "%.0f", wx.temp);
      u8g2.drawStr(24, 55, b);
      int tw = u8g2.getStrWidth(b);
      drawDegree(24 + tw + 2, 45);
      u8g2.setFont(u8g2_font_5x7_tr);
      u8g2.drawStr(24 + tw + 5, 55, "C");
      snprintf(b, sizeof b, "%.12s", wxText(wx.code));
      u8g2.drawStr(24, 63, b);
      snprintf(b, sizeof b, "max %.0f", wx.tmax); u8g2.drawStr(92, 48, b);
      snprintf(b, sizeof b, "min %.0f", wx.tmin); u8g2.drawStr(92, 56, b);
      snprintf(b, sizeof b, "hum %.0f%%", wx.hum); u8g2.drawStr(92, 64, b);
    } else {
      u8g2.setFont(u8g2_font_5x7_tr);
      u8g2.drawStr(0, 52, wxCity[0] ? "Clima: sin datos todavia" : "Sin ciudad para el clima");
      u8g2.drawStr(0, 61, wxCity[0] ? "ENTER: actualizar" : "ENTER largo: elegir");
    }
  } else {
    // detalle del clima
    u8g2.setFont(u8g2_font_6x10_tr);
    snprintf(b, sizeof b, "%.21s", wxCity[0] ? wxCity : "(sin ciudad)");
    u8g2.drawStr(0, 19, b);
    u8g2.setFont(u8g2_font_5x7_tr);
    if (wx.valid) {
      snprintf(b, sizeof b, "%.1f C  sensacion %.1f C", wx.temp, wx.feels); u8g2.drawStr(0, 29, b);
      snprintf(b, sizeof b, "%s", wxText(wx.code));                        u8g2.drawStr(0, 37, b);
      snprintf(b, sizeof b, "Humedad %.0f%%  Viento %.0fkm/h", wx.hum, wx.wind); u8g2.drawStr(0, 45, b);
      snprintf(b, sizeof b, "Hoy: max %.1f  min %.1f", wx.tmax, wx.tmin); u8g2.drawStr(0, 53, b);
      snprintf(b, sizeof b, "Actualizado hace %lu min", (unsigned long)((millis() - wx.fetchedAt) / 60000)); u8g2.drawStr(0, 61, b);
    } else {
      u8g2.drawStr(0, 32, "Sin datos de clima");
    }
  }
  if (status && status[0]) {                   // aviso abajo a la derecha (actualizando, error...)
    u8g2.setFont(u8g2_font_5x7_tr);
    int w = u8g2.getStrWidth(status);
    u8g2.setDrawColor(0); u8g2.drawBox(127 - w - 2, 0, w + 3, 9); u8g2.setDrawColor(1);
    u8g2.drawStr(128 - w - 1, 7, status);
  }
  u8g2.sendBuffer();
}

void clockWeather() {
  wxLoad();
  static const char* const KEYS[] = {"ENTER|actualizar clima", "ENT.lrg|cambiar ciudad", "UP/DN|detalle del clima",
                                     "BACK|salir"};
  if (!modeIntro("RELOJ Y CLIMA", KEYS, 4, 1500, "Cargando")) return;
  uint8_t page = 0;
  bool entPend = false;
  uint32_t tDraw = 0;
  const char* status = "";
  uint32_t tStatus = 0;
  auto refresh = [&]() {
    if (WiFi.status() != WL_CONNECTED) { status = "sin WiFi"; tStatus = millis(); return; }
    clockDraw(page, "actualizando");
    status = wxFetch() ? "" : "error clima";
    tStatus = millis();
  };
  if (wxCity[0] && (!wx.valid || millis() - wx.fetchedAt > 15 * 60000UL)) refresh();

  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress) break;
    if (btn[B_UP].evPress || btn[B_DOWN].evPress) { page ^= 1; tDraw = 0; }
    if (btn[B_ENTER].evPress) entPend = true;
    if (btn[B_ENTER].evLong) {                 // cambiar ciudad
      entPend = false;
      char c[40];
      snprintf(c, sizeof c, "%s", wxCity);
      char* comma = strchr(c, ',');
      if (comma) *comma = 0;
      if (textInput("Ciudad", c, 30) && c[0]) {
        if (WiFi.status() != WL_CONNECTED) popup("Sin WiFi", "Conectate primero", 0);
        else {
          drawDialog("Buscando ciudad...", c, "");
          if (wxGeocode(c)) refresh(); else popup("No la encontre", c, 0);
        }
      }
      tDraw = 0;
    }
    if (entPend && !btn[B_ENTER].state) { entPend = false; refresh(); tDraw = 0; }
    if (wxCity[0] && WiFi.status() == WL_CONNECTED && wx.valid && millis() - wx.fetchedAt > 15 * 60000UL) refresh();
    if (status[0] && millis() - tStatus > 4000) status = "";
    if (tDraw == 0 || millis() - tDraw > 250) { tDraw = millis(); clockDraw(page, status); }
    delay(10);
  }
  needRedraw = true;
}

// ---------------- Portal web ----------------
WebServer* portalSrv = nullptr;
DNSServer* portalDns = nullptr;
uint32_t   portalReqs = 0;
String     portalMsg;                          // aviso que se muestra arriba de la pagina tras guardar
String     portalScanOpts;                     // <option> con las redes vistas al abrir el portal

String htmlEsc(const char* s) {
  String o;
  for (; *s; s++) {
    switch (*s) {
      case '<': o += "&lt;"; break;
      case '>': o += "&gt;"; break;
      case '&': o += "&amp;"; break;
      case '"': o += "&quot;"; break;
      case '\'': o += "&#39;"; break;
      default: o += *s;
    }
  }
  return o;
}

String optSel(int v, int cur, const String &label) {
  return "<option value='" + String(v) + "'" + (v == cur ? " selected" : "") + ">" + label + "</option>";
}

// Con PIN de bloqueo: el portal pide usuario "s3os" y como clave el PIN (4 letras U/D/E/B)
bool portalAuth() {
  if (!pinIsSet()) return true;
  if (portalSrv->authenticate("s3os", pinGet())) return true;
  portalSrv->requestAuthentication(BASIC_AUTH, "S3-OS", "Usuario s3os, clave = PIN (letras U D E B)");
  return false;
}

void portalPage() {
  if (!portalAuth()) return;
  portalReqs++;
  WebServer &s = *portalSrv;
  String h;
  h.reserve(9000);
  portalHead(h, "/");
  if (portalMsg.length()) { h += "<div class='m'>" + htmlEsc(portalMsg.c_str()) + "</div>"; portalMsg = ""; }

  // Estado
  h += F("<section><h2>Estado</h2><table>");
  h += "<tr><td>WiFi</td><td class='r'>" + (WiFi.status() == WL_CONNECTED ? htmlEsc(WiFi.SSID().c_str()) + " (" + WiFi.localIP().toString() + ", " + String(WiFi.RSSI()) + " dBm)" : String("sin conexion")) + "</td></tr>";
  h += "<tr><td>Memoria libre</td><td class='r'>" + String(ESP.getFreeHeap() / 1024) + " KB</td></tr>";
  h += "<tr><td>Encendido hace</td><td class='r'>" + String(millis() / 60000) + " min</td></tr>";
  h += F("</table>");
  for (uint8_t i = 0; i < itemsCount(); i++)
    h += "<a class='b" + String(items[i].on ? "" : " d") + "' href='/sw?k=" + String(i) + "'>" + htmlEsc(items[i].name) + ": " + (items[i].on ? "ON" : "OFF") + "</a> ";
  h += F("</section>");

  // WiFi
  h += F("<section><h2>Redes WiFi guardadas</h2><table>");
  if (!savedCount) h += F("<tr><td><small>Ninguna</small></td></tr>");
  for (uint8_t i = 0; i < savedCount; i++)
    h += "<tr><td>" + htmlEsc(saved[i].ssid) + "</td><td class='r'><a class='b d' href='/wifidel?i=" + String(i) + "'>Borrar</a></td></tr>";
  h += F("</table><form method='post' action='/save'><input type='hidden' name='s' value='wifi'>"
         "<label>Red (SSID)</label><input name='ssid' list='nets' maxlength='32' required><datalist id='nets'>");
  h += portalScanOpts;
  h += F("</datalist><label>Clave</label><input name='pass' type='password' maxlength='63'>"
         "<button>Guardar red</button></form><small>Hasta 5 redes; si ya hay 5 se borra la mas antigua.</small></section>");

  // Equipo
  h += F("<section><h2>Equipo</h2><form method='post' action='/save'><input type='hidden' name='s' value='cfg'>"
         "<label>Nombre</label><input name='name' maxlength='16' value='");
  h += htmlEsc(devName);
  h += F("'><label>Zona horaria</label><select name='tz'>");
  for (uint8_t i = 0; i < tzCount(); i++) h += optSel(i, cfg.tz, TZS[i].name);
  h += F("</select><label>Brillo</label><select name='br'>");
  for (uint8_t i = 0; i < 5; i++) h += optSel(i, cfg.bright, String(i + 1) + "/5");
  h += F("</select><label>Auto-sleep</label><select name='as'>");
  for (uint8_t i = 0; i < 4; i++) h += optSel(i, cfg.autoSleep, AUTO_SLEEP_LBL[i]);
  h += F("</select><label>Reconectar WiFi solo</label><select name='wa'>");
  h += optSel(1, cfg.wifiAuto, "Si") + optSel(0, cfg.wifiAuto, "No");
  h += F("</select><label>URL del manifest OTA</label><input name='ota' maxlength='127' value='");
  h += htmlEsc(otaUrl);
  h += F("'><button>Guardar</button></form></section>");

  // LoRa
  h += F("<section><h2>LoRa E22</h2><form method='post' action='/save'><input type='hidden' name='s' value='lora'>"
         "<label>Frecuencia (MHz, 850-930)</label><input name='f' type='number' step='0.1' min='850' max='930' value='");
  h += String(lcfg.freq / 1000000.0f, 1);
  h += F("'><label>Ancho de banda</label><select name='bw'>");
  for (uint8_t i = 0; i < 10; i++) h += optSel(i, lcfg.bwIdx, LORA_BW_LBL[i]);
  h += F("</select><label>Spreading factor</label><select name='sf'>");
  for (uint8_t i = 5; i <= 12; i++) h += optSel(i, lcfg.sf, "SF" + String(i));
  h += F("</select><label>Coding rate</label><select name='cr'>");
  for (uint8_t i = 5; i <= 8; i++) h += optSel(i, lcfg.cr, "4/" + String(i));
  h += F("</select><label>Potencia SX1262 (dBm, -9 a 22; 20 = ~30 dBm a la salida del E22)</label><input name='p' type='number' min='-9' max='22' value='");
  h += String(lcfg.power);
  h += F("'><label>Sync word</label><select name='sy'>");
  h += optSel(0, lcfg.sync, "Privado (0x12)") + optSel(1, lcfg.sync, "Publico (0x34)");
  h += F("</select><label>CRC</label><select name='crc'>");
  h += optSel(1, lcfg.crc, "On") + optSel(0, lcfg.crc, "Off");
  h += F("</select><label>Preambulo (simbolos)</label><input name='pre' type='number' min='4' max='255' value='");
  h += String(lcfg.preamble);
  h += F("'><button>Guardar LoRa</button></form></section>");

  // Clima
  h += F("<section><h2>Clima</h2><form method='post' action='/save'><input type='hidden' name='s' value='wx'>"
         "<label>Ciudad</label><input name='city' maxlength='30' placeholder='ej: Santiago' value='");
  wxLoad();
  String cityOnly = wxCity;
  int comma = cityOnly.indexOf(',');
  if (comma > 0) cityOnly = cityOnly.substring(0, comma);
  h += htmlEsc(cityOnly.c_str());
  h += F("'><button>Guardar ciudad</button></form><small>Se busca en Open-Meteo (necesita que S3-OS tenga internet).</small></section>");

  // Subir firmware (OTA desde el navegador)
  h += F("<section><h2>Actualizar firmware</h2><form method='post' action='/update' enctype='multipart/form-data'>"
         "<input type='file' name='fw' accept='.bin' required><button>Subir e instalar S3-OS</button></form>"
         "<small>El archivo os_s3.bin (carpeta .pio/build/os_s3). Se instala en el otro slot; si no arranca bien vuelve solo a esta version.</small>");
  if (esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, "mesh"))
    h += F("<form method='post' action='/update?t=mesh' enctype='multipart/form-data'><label>App de Meshtastic (-app.bin)</label>"
           "<input type='file' name='fw' accept='.bin' required><button>Instalar Meshtastic</button></form>");
  h += F("</section>");

  // MQTT
  h += F("<section><h2>MQTT</h2><form method='post' action='/save'><input type='hidden' name='s' value='mqtt'>"
         "<label>Activo</label><select name='en'>");
  h += optSel(1, mqttCfg.en, "Si") + optSel(0, mqttCfg.en, "No");
  h += F("</select><label>Broker (host o IP)</label><input name='host' maxlength='63' value='");
  h += htmlEsc(mqttCfg.host);
  h += F("'><label>Puerto</label><input name='port' type='number' min='1' max='65535' value='");
  h += String(mqttCfg.port);
  h += F("'><label>Usuario (opcional)</label><input name='user' maxlength='31' value='");
  h += htmlEsc(mqttCfg.user);
  h += F("'><label>Clave (vacio = no cambiar)</label><input name='pass' type='password' maxlength='63'>"
         "<label>Prefijo de topics</label><input name='base' maxlength='47' value='");
  h += htmlEsc(mqttCfg.base);
  h += F("'><button>Guardar MQTT</button></form><small>Estado: ");
  h += mqttCfg.en ? (mqttConnected() ? "conectado" : "conectando...") : "desactivado";
  h += F(". Publica &lt;prefijo&gt;/state cada 60 s; comandos en &lt;prefijo&gt;/cmd; switches en &lt;prefijo&gt;/sw/N/set.</small></section>");

  // Meshtastic (solo con la tabla de arranque dual)
  if (esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, "mesh")) {
    h += F("<section><h2>Meshtastic (arranque dual)</h2><p>");
    h += meshAvailable() ? "Instalado. Arrancalo con BACK al encender o en Sistema &gt; Arrancar Meshtastic." : "No instalado.";
    h += F("</p><form method='post' action='/save'><input type='hidden' name='s' value='mesh'>"
           "<label>URL del .bin de la APP de Meshtastic (no el .factory.bin)</label><input name='url' maxlength='200' placeholder='https://.../firmware-app.bin'>"
           "<button>Instalar</button></form><small>Tarda ~30 s. Para sacar la app de un .factory.bin: tools/extract_app.py</small></section>");
  }

  h += F("<section><a class='b' href='/log'>Ver registro</a> <a class='b d' href='/reboot' onclick=\"return confirm('Reiniciar S3-OS?')\">Reiniciar</a></section></body></html>");
  s.send(200, "text/html; charset=utf-8", h);
}

void portalRedirect() {
  portalSrv->sendHeader("Location", "/", true);
  portalSrv->send(302, "text/plain", "");
}

void portalSave() {
  if (!portalAuth()) return;
  portalReqs++;
  WebServer &s = *portalSrv;
  String sec = s.arg("s");
  if (sec == "wifi") {
    String ss = s.arg("ssid"), pw = s.arg("pass");
    if (ss.length() && ss.length() <= 32 && pw.length() <= 63) { savedAdd(ss.c_str(), pw.c_str()); portalMsg = "Red guardada: " + ss; }
    else portalMsg = "Red invalida";
  } else if (sec == "cfg") {
    String nm = s.arg("name");
    if (nm.length()) { snprintf(devName, sizeof devName, "%s", nm.c_str()); }
    int tz = s.arg("tz").toInt(), br = s.arg("br").toInt(), as = s.arg("as").toInt();
    if (tz >= 0 && tz < tzCount()) cfg.tz = tz;
    if (br >= 0 && br <= 4) cfg.bright = br;
    if (as >= 0 && as <= 3) cfg.autoSleep = as;
    cfg.wifiAuto = s.arg("wa") == "1";
    snprintf(otaUrl, sizeof otaUrl, "%s", s.arg("ota").c_str());
    saveCfg();
    applyCfg();
    portalMsg = "Configuracion guardada";
  } else if (sec == "lora") {
    float f = s.arg("f").toFloat();
    int bw = s.arg("bw").toInt(), sf = s.arg("sf").toInt(), cr = s.arg("cr").toInt();
    int p = s.arg("p").toInt(), pre = s.arg("pre").toInt();
    if (f >= 850 && f <= 930 && bw >= 0 && bw < 10 && sf >= 5 && sf <= 12 && cr >= 5 && cr <= 8 &&
        p >= -9 && p <= 22 && pre >= 4 && pre <= 255) {
      lcfg.freq = (uint32_t)(f * 10 + 0.5f) * 100000UL;   // pasos de 100 kHz
      lcfg.bwIdx = bw; lcfg.sf = sf; lcfg.cr = cr; lcfg.power = p; lcfg.preamble = pre;
      lcfg.sync = s.arg("sy") == "1";
      lcfg.crc = s.arg("crc") == "1";
      loraSave();
      if (loraReady) loraApply();
      portalMsg = "LoRa guardado";
    } else {
      portalMsg = "Valores LoRa fuera de rango";
    }
  } else if (sec == "mqtt") {
    mqttCfg.en = s.arg("en") == "1";
    snprintf(mqttCfg.host, sizeof mqttCfg.host, "%s", s.arg("host").c_str());
    int port = s.arg("port").toInt();
    if (port > 0 && port < 65536) mqttCfg.port = port;
    snprintf(mqttCfg.user, sizeof mqttCfg.user, "%s", s.arg("user").c_str());
    if (s.arg("pass").length()) snprintf(mqttCfg.pass, sizeof mqttCfg.pass, "%s", s.arg("pass").c_str());
    if (s.arg("base").length()) snprintf(mqttCfg.base, sizeof mqttCfg.base, "%s", s.arg("base").c_str());
    mqttSave();
    logEvent("MQTT configurado desde el portal (%s)", mqttCfg.en ? "activo" : "inactivo");
    portalMsg = "MQTT guardado";
  } else if (sec == "mesh") {
    String err = meshInstallFromUrl(s.arg("url"));
    portalMsg = err.length() ? "Meshtastic: " + err : String("Meshtastic instalado");
  } else if (sec == "wx") {
    String c = s.arg("city");
    c.trim();
    if (!c.length()) portalMsg = "Escribe una ciudad";
    else if (WiFi.status() != WL_CONNECTED) portalMsg = "S3-OS no tiene internet (conectalo a tu WiFi primero)";
    else if (wxGeocode(c.c_str())) portalMsg = String("Clima: ") + wxCity;
    else portalMsg = "No encontre la ciudad " + c;
  }
  needRedraw = true;
  portalRedirect();
}

// ======================= Portal como servicio en segundo plano =======================
// Red > Portal web lo enciende y queda corriendo en su propia tarea: puedes salir de la pantalla
// y seguir usando S3-OS mientras el portal (pantalla remota, panel, OTA...) sigue disponible.
// La "P" en la barra de estado indica que esta activo.
//
// Paginas:  /            configuracion (+ subir firmware .bin)
//           /dash        panel con graficos (RSSI, memoria, temperatura, sensores BLE)
//           /remote      pantalla remota: el OLED en vivo + los 4 botones
//           /log         registro
// API:      /api/state   estado en JSON      /api/hist   historial (cada 10 s, 30 min)
//           /screen.bin  framebuffer del OLED (1024 bytes)   /btn?k=0..3&l=0|1   apretar boton
//           /update      POST multipart: firmware .bin (S3-OS, o Meshtastic con ?t=mesh)

TaskHandle_t portalTask = nullptr;
volatile bool portalRunFlag = false;
char portalSsid[20] = "", portalPass[9] = "";

bool portalActive() { return portalTask != nullptr; }

// ---- historial para el panel: un punto cada 10 s, 180 puntos = 30 minutos ----
struct PortalHist { int8_t rssi; uint16_t heapKB; int8_t temp; int16_t s1; };   // s1 = temp sensor BLE x10
constexpr uint16_t PH_N = 180;
PortalHist portalHist[PH_N];
uint16_t portalHistLen = 0;
uint32_t portalHistT = 0;

void portalSample() {
  PortalHist p;
  p.rssi = WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : -127;
  p.heapKB = ESP.getFreeHeap() / 1024;
  p.temp = (int8_t)temperatureRead();
  p.s1 = INT16_MIN;
  for (uint8_t i = 0; i < bleSensCount; i++)
    if (!isnan(bleSens[i].temp) && millis() - bleSens[i].lastSeen < 300000) { p.s1 = (int16_t)(bleSens[i].temp * 10); break; }
  if (portalHistLen < PH_N) portalHist[portalHistLen++] = p;
  else { memmove(portalHist, portalHist + 1, sizeof(PortalHist) * (PH_N - 1)); portalHist[PH_N - 1] = p; }
}

// ---- cabecera comun de las paginas (estilo + navegacion) ----
void portalHead(String &h, const char* active) {
  h += F("<!doctype html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>"
         "<title>S3-OS</title><style>"
         "body{font-family:system-ui,sans-serif;margin:0;background:#111;color:#ddd}"
         "header{background:#7cc8ff;color:#000;padding:10px 14px;font-weight:bold;font-size:18px}"
         "nav{display:flex;gap:4px;padding:6px 10px;background:#1c1c1c;flex-wrap:wrap}"
         "nav a{color:#7cc8ff;text-decoration:none;padding:6px 10px;border-radius:5px;font-size:14px}"
         "nav a.on{background:#7cc8ff;color:#000}"
         "section{background:#1c1c1c;margin:10px;padding:12px;border-radius:8px}"
         "h2{font-size:15px;margin:0 0 8px;color:#7cc8ff}label{display:block;margin:6px 0 2px;font-size:13px}"
         "input,select{width:100%;box-sizing:border-box;padding:7px;border-radius:5px;border:1px solid #444;background:#000;color:#eee}"
         "button,.b{margin-top:10px;padding:8px 14px;border:0;border-radius:5px;background:#7cc8ff;color:#000;font-weight:bold;text-decoration:none;display:inline-block;cursor:pointer}"
         ".d{background:#c55;color:#fff}.m{background:#2a4;color:#fff;padding:8px;margin:10px;border-radius:6px}"
         "table{width:100%;font-size:13px}td{padding:3px 0}.r{text-align:right}small{color:#888}"
         "</style></head><body><header>S3-OS ");
  h += osVersionStr();
  h += " &middot; " + htmlEsc(devName) + "</header><nav>";
  const char* pages[4][2] = {{"/", "Configuracion"}, {"/dash", "Panel"}, {"/remote", "Pantalla remota"}, {"/log", "Registro"}};
  for (auto &p : pages) h += String("<a href='") + p[0] + "'" + (strcmp(p[0], active) == 0 ? " class='on'" : "") + ">" + p[1] + "</a>";
  h += F("</nav>");
}

// ---- OTA subiendo el .bin desde el navegador ----
String otaUpErr;
bool   otaUpAuth = false, otaUpMesh = false;
size_t otaUpBytes = 0;

void portalUpload() {
  HTTPUpload &u = portalSrv->upload();
  if (u.status == UPLOAD_FILE_START) {
    otaUpErr = "";
    otaUpBytes = 0;
    otaUpAuth = !pinIsSet() || portalSrv->authenticate("s3os", pinGet());
    if (!otaUpAuth) { otaUpErr = "Sin autorizacion"; return; }
    otaUpMesh = portalSrv->arg("t") == "mesh";
    const char* label = otaUpMesh ? "mesh" : otaTargetLabel();
    if (otaUpMesh && !esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, "mesh")) {
      otaUpErr = "Esta compilacion no tiene particion mesh"; return;
    }
    logEvent("OTA web: recibiendo %s -> %s", u.filename.c_str(), label);
    if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH, -1, LOW, label)) otaUpErr = String("Update.begin fallo: ") + Update.errorString();
  } else if (u.status == UPLOAD_FILE_WRITE) {
    if (otaUpErr.length()) return;
    if (otaUpBytes == 0) {                     // primer trozo: tiene que ser una imagen de APP de ESP32
      bool app = u.currentSize >= 0x70 && u.buf[0] == 0xE9 && u.buf[32] == 0x32 && u.buf[33] == 0x54 && u.buf[34] == 0xCD && u.buf[35] == 0xAB;
      if (!app) { otaUpErr = "No es una imagen de app ESP32 (no subas el .factory.bin)"; Update.abort(); return; }
      bool isMesh = strncmp((const char*)u.buf + 0x50, "mesh_fw", 7) == 0;   // esp_app_desc_t.project_name
      if (isMesh && !otaUpMesh) { otaUpErr = "Eso es Meshtastic: usa el boton 'Instalar Meshtastic'"; Update.abort(); return; }
    }
    if (Update.write(u.buf, u.currentSize) != u.currentSize) { otaUpErr = String("Error escribiendo: ") + Update.errorString(); Update.abort(); return; }
    otaUpBytes += u.currentSize;
    if ((otaUpBytes & 0x3FFFF) < u.currentSize) Serial.printf("OTA web: %u KB\n", (unsigned)(otaUpBytes >> 10));
  } else if (u.status == UPLOAD_FILE_END) {
    if (!otaUpErr.length() && !Update.end(true)) otaUpErr = String("Imagen invalida: ") + Update.errorString();
  } else if (u.status == UPLOAD_FILE_ABORTED) {
    Update.abort();
    otaUpErr = "Subida cancelada";
  }
}

void portalUploadDone() {
  if (!otaUpAuth) { portalSrv->requestAuthentication(BASIC_AUTH, "S3-OS", "Usuario s3os, clave = PIN"); return; }
  String h;
  portalHead(h, "/");
  if (otaUpErr.length()) {
    logEvent("OTA web fallo: %s", otaUpErr.c_str());
    h += "<section><h2>No se instalo</h2><p>" + htmlEsc(otaUpErr.c_str()) + "</p><a class='b' href='/'>Volver</a></section></body></html>";
    portalSrv->send(200, "text/html; charset=utf-8", h);
    return;
  }
  if (otaUpMesh) {                             // Meshtastic: queda instalado pero NO se arranca solo
    esp_ota_set_boot_partition(esp_ota_get_running_partition());
    logEvent("OTA web: Meshtastic instalado (%u bytes)", (unsigned)otaUpBytes);
    h += "<section><h2>Meshtastic instalado</h2><p>" + String(otaUpBytes / 1024) + " KB. Arrancalo con BACK al encender o en Sistema &gt; Actualizar &gt; Arrancar Mesh.</p><a class='b' href='/'>Volver</a></section></body></html>";
    portalSrv->send(200, "text/html; charset=utf-8", h);
    return;
  }
  logEvent("OTA web: instalado (%u bytes), reiniciando", (unsigned)otaUpBytes);
  h += "<section><h2>Firmware instalado</h2><p>" + String(otaUpBytes / 1024) + " KB. S3-OS se reinicia con la version nueva; si no arranca bien, vuelve solo a la anterior.</p>"
       "<script>setTimeout(()=>location='/',15000)</script></section></body></html>";
  portalSrv->send(200, "text/html; charset=utf-8", h);
  delay(1500);
  ESP.restart();
}

// ---- API JSON para el panel ----
void portalApiState() {
  if (!portalAuth()) return;
  JsonDocument d;
  d["ver"] = osVersionStr();
  d["name"] = devName;
  d["up"] = millis() / 1000;
  d["heap"] = ESP.getFreeHeap() / 1024;
  d["temp"] = roundf(temperatureRead() * 10) / 10;
  d["cpu"] = ESP.getCpuFreqMHz();
  d["ssid"] = WiFi.status() == WL_CONNECTED ? WiFi.SSID() : String("");
  d["ip"] = WiFi.localIP().toString();
  d["rssi"] = WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0;
  d["mqtt"] = mqttCfg.en ? (mqttConnected() ? "conectado" : "conectando") : "apagado";
  d["clients"] = WiFi.softAPgetStationNum();
  JsonArray sw = d["sw"].to<JsonArray>();
  for (uint8_t i = 0; i < itemsCount(); i++) { JsonObject o = sw.add<JsonObject>(); o["n"] = items[i].name; o["on"] = items[i].on; }
  JsonObject lo = d["lora"].to<JsonObject>();
  lo["freq"] = lcfg.freq / 1e6;
  lo["sf"] = lcfg.sf;
  lo["bw"] = LORA_BW_LBL[lcfg.bwIdx];
  lo["pw"] = lcfg.power;
  JsonObject bg = d["bg"].to<JsonObject>();
  bg["lora"] = bgLoraOn;
  bg["espnow"] = bgEspNowOn;
  JsonArray ns = d["msgs"].to<JsonArray>();
  for (int i = (int)notifCount - 1; i >= 0 && i >= (int)notifCount - 6; i--) {
    JsonObject o = ns.add<JsonObject>();
    o["src"] = notifs[i].src; o["txt"] = notifs[i].text; o["ago"] = (millis() - notifs[i].t) / 1000;
  }
  JsonArray se = d["sensors"].to<JsonArray>();
  for (uint8_t i = 0; i < bleSensCount; i++) {
    const BleSensor &s = bleSens[i];
    JsonObject o = se.add<JsonObject>();
    o["name"] = s.name[0] ? s.name : s.mac;
    if (!isnan(s.temp)) o["temp"] = roundf(s.temp * 10) / 10;
    if (!isnan(s.hum)) o["hum"] = roundf(s.hum);
    if (s.batt >= 0) o["batt"] = s.batt;
    o["ago"] = (millis() - s.lastSeen) / 1000;
  }
  String out;
  serializeJson(d, out);
  portalSrv->send(200, "application/json", out);
}

void portalApiHist() {
  if (!portalAuth()) return;
  String o = "{\"step\":10,\"rssi\":[";
  for (uint16_t i = 0; i < portalHistLen; i++) { if (i) o += ','; o += portalHist[i].rssi <= -127 ? String("null") : String(portalHist[i].rssi); }
  o += "],\"heap\":[";
  for (uint16_t i = 0; i < portalHistLen; i++) { if (i) o += ','; o += portalHist[i].heapKB; }
  o += "],\"temp\":[";
  for (uint16_t i = 0; i < portalHistLen; i++) { if (i) o += ','; o += portalHist[i].temp; }
  o += "],\"s1\":[";
  for (uint16_t i = 0; i < portalHistLen; i++) { if (i) o += ','; o += portalHist[i].s1 == INT16_MIN ? String("null") : String(portalHist[i].s1 / 10.0f, 1); }
  o += "]}";
  portalSrv->send(200, "application/json", o);
}

// ---- Panel con graficos ----
void portalDash() {
  if (!portalAuth()) return;
  String h;
  h.reserve(7000);
  portalHead(h, "/dash");
  h += F("<style>.g{display:grid;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));gap:8px}"
         ".c{background:#000;border-radius:6px;padding:8px}.v{font-size:22px;color:#7cc8ff}.k{font-size:12px;color:#888}"
         "canvas{width:100%;height:120px;background:#000;border-radius:6px}</style>"
         "<section><div class='g' id='cards'></div></section>"
         "<section><h2>Senal WiFi (dBm)</h2><canvas id='cR'></canvas></section>"
         "<section><h2>Memoria libre (KB)</h2><canvas id='cH'></canvas></section>"
         "<section><h2>Temperatura (chip y primer sensor BLE)</h2><canvas id='cT'></canvas></section>"
         "<section><h2>Switches</h2><div id='sw'></div></section>"
         "<section><h2>Sensores BLE</h2><div id='se'><small>ninguno</small></div></section>"
         "<section><h2>Ultimos mensajes</h2><div id='ms'><small>ninguno</small></div></section>"
         "<script>"
         "const H={rssi:[],heap:[],temp:[],s1:[]};"
         // grafico de lineas simple en canvas (sin librerias: el portal puede no tener internet)
         "function chart(id,series,colors){const c=document.getElementById(id),r=devicePixelRatio||1;"
         "c.width=c.clientWidth*r;c.height=c.clientHeight*r;const x=c.getContext('2d');x.scale(r,r);"
         "const W=c.clientWidth,Hh=c.clientHeight;let v=[].concat(...series).filter(a=>a!=null);"
         "if(!v.length){x.fillStyle='#666';x.fillText('sin datos todavia',10,20);return;}"
         "let lo=Math.min(...v),hi=Math.max(...v);if(hi-lo<2){hi+=1;lo-=1;}"
         "x.strokeStyle='#333';x.fillStyle='#888';x.font='11px sans-serif';"
         "for(let i=0;i<=2;i++){const y=6+(Hh-16)*i/2;x.beginPath();x.moveTo(30,y);x.lineTo(W,y);x.stroke();"
         "x.fillText((hi-(hi-lo)*i/2).toFixed(0),2,y+4);}"
         "series.forEach((s,k)=>{x.strokeStyle=colors[k];x.lineWidth=2;x.beginPath();let pen=false;"
         "s.forEach((a,i)=>{if(a==null){pen=false;return;}const px=30+(W-32)*i/Math.max(1,s.length-1),"
         "py=6+(Hh-16)*(hi-a)/(hi-lo);pen?x.lineTo(px,py):x.moveTo(px,py);pen=true;});x.stroke();});"
         "x.fillStyle='#666';x.fillText('ultimos '+Math.round(series[0].length*10/60)+' min',W-90,Hh-2);}"
         "function draw(){chart('cR',[H.rssi],['#7cc8ff']);chart('cH',[H.heap],['#6c6']);chart('cT',[H.temp,H.s1],['#fa6','#7cc8ff']);}"
         "function card(k,v){return `<div class=c><div class=k>${k}</div><div class=v>${v}</div></div>`;}"
         "async function state(){try{const s=await (await fetch('/api/state')).json();"
         "const up=s.up>3600?(s.up/3600).toFixed(1)+' h':Math.round(s.up/60)+' min';"
         "document.getElementById('cards').innerHTML=card('WiFi',s.ssid?s.rssi+' dBm':'-')+card('Memoria',s.heap+' KB')"
         "+card('Chip',s.temp+' &deg;C')+card('Encendido',up)+card('CPU',s.cpu+' MHz')+card('MQTT',s.mqtt)"
         "+card('LoRa',s.lora.freq.toFixed(1)+' MHz SF'+s.lora.sf)+card('2&ordm; plano',(s.bg.lora?'LoRa ':'')+(s.bg.espnow?'ESP-NOW':'')||'apagado');"
         "document.getElementById('sw').innerHTML=s.sw.map((w,i)=>`<a class='b${w.on?'':' d'}' href='#' onclick='fetch(\"/sw?k=${i}&j=1\").then(state);return false'>${w.n}: ${w.on?'ON':'OFF'}</a> `).join('');"
         "if(s.sensors.length)document.getElementById('se').innerHTML='<table>'+s.sensors.map(x=>`<tr><td>${x.name}</td><td class=r>${x.temp?? '-'} &deg;C</td><td class=r>${x.hum?? '-'} %</td><td class=r>${x.batt?? '-'}% bat</td><td class=r><small>${x.ago}s</small></td></tr>`).join('')+'</table>';"
         "if(s.msgs.length)document.getElementById('ms').innerHTML=s.msgs.map(m=>`<div><b>${m.src}</b> ${m.txt} <small>hace ${Math.round(m.ago/60)} min</small></div>`).join('');"
         "}catch(e){}}"
         "async function hist(){try{const h=await (await fetch('/api/hist')).json();Object.assign(H,h);draw();}catch(e){}}"
         "state();hist();setInterval(state,3000);setInterval(hist,10000);onresize=draw;"
         "</script></body></html>");
  portalSrv->send(200, "text/html; charset=utf-8", h);
}

// ---- Pantalla remota: el OLED en vivo + los 4 botones ----
void portalRemote() {
  if (!portalAuth()) return;
  String h;
  portalHead(h, "/remote");
  h += F("<style>#scr{width:100%;max-width:640px;image-rendering:pixelated;background:#000;border-radius:8px;display:block;margin:auto}"
         ".pad{display:grid;grid-template-columns:repeat(4,1fr);gap:8px;max-width:640px;margin:10px auto}"
         ".pad button{padding:18px 0;font-size:16px;margin:0;user-select:none}</style>"
         "<section><canvas id='scr' width='128' height='64'></canvas>"
         "<div class='pad'><button data-k='0'>UP</button><button data-k='1'>DOWN</button>"
         "<button data-k='2'>ENTER</button><button data-k='3'>BACK</button></div>"
         "<small>Mantener un boton mas de 0,7 s = pulsacion larga. Tambien sirven las flechas, Enter y Escape del teclado.</small></section>"
         "<script>"
         "const cv=document.getElementById('scr'),cx=cv.getContext('2d'),img=cx.createImageData(128,64);"
         "async function frame(){try{const b=new Uint8Array(await (await fetch('/screen.bin')).arrayBuffer());"
         // formato u8g2: 8 paginas de 128 columnas, cada byte = 8 pixeles verticales (bit 0 arriba)
         "for(let p=0;p<8;p++)for(let x=0;x<128;x++){const v=b[p*128+x];for(let bit=0;bit<8;bit++){"
         "const i=((p*8+bit)*128+x)*4,on=(v>>bit)&1;img.data[i]=on?124:0;img.data[i+1]=on?200:0;img.data[i+2]=on?255:8;img.data[i+3]=255;}}"
         "cx.putImageData(img,0,0);}catch(e){}setTimeout(frame,250);}frame();"
         "function press(k,l){fetch('/btn?k='+k+'&l='+(l?1:0));}"
         "document.querySelectorAll('.pad button').forEach(b=>{let t;"
         "const down=e=>{e.preventDefault();t=Date.now();},up=e=>{e.preventDefault();if(t){press(b.dataset.k,Date.now()-t>700);t=0;}};"
         "b.onpointerdown=down;b.onpointerup=up;b.onpointerleave=()=>{t=0;};});"
         "onkeydown=e=>{const m={ArrowUp:0,ArrowLeft:0,ArrowDown:1,ArrowRight:1,Enter:2,Escape:3,Backspace:3}[e.key];if(m!=null){press(m,false);e.preventDefault();}};"
         "</script></body></html>");
  portalSrv->send(200, "text/html; charset=utf-8", h);
}

void portalScreenBin() {
  if (!portalAuth()) return;
  static uint8_t copy[1024];
  size_t n = 8 * u8g2.getBufferTileWidth() * u8g2.getBufferTileHeight();
  if (n > sizeof copy) n = sizeof copy;
  memcpy(copy, u8g2.getBufferPtr(), n);
  portalSrv->setContentLength(n);
  portalSrv->sendHeader("Cache-Control", "no-store");
  portalSrv->send(200, "application/octet-stream", "");
  portalSrv->sendContent((const char*)copy, n);
}

// ---- Tarea del portal ----
void portalTaskFn(void*) {
  while (portalRunFlag) {
    portalDns->processNextRequest();
    portalSrv->handleClient();
    if (millis() - portalHistT >= 10000) { portalHistT = millis(); portalSample(); }
    vTaskDelay(pdMS_TO_TICKS(2));
  }
  portalSrv->stop();
  delete portalSrv; portalSrv = nullptr;
  portalDns->stop();
  delete portalDns; portalDns = nullptr;
  portalTask = nullptr;
  vTaskDelete(nullptr);
}

bool portalStart() {
  if (portalActive()) return true;
  uint8_t mac[6];
  WiFi.macAddress(mac);
  snprintf(portalSsid, sizeof portalSsid, "S3-OS-%02X%02X", mac[4], mac[5]);
  snprintf(portalPass, sizeof portalPass, "%08lu", (unsigned long)(esp_random() % 100000000UL));
  drawDialog("Iniciando portal...", portalSsid, "");

  portalScanOpts = "";                         // redes cercanas para el desplegable (antes del AP)
  autoAbort();
  WiFi.mode(WIFI_STA);
  int n = WiFi.scanNetworks(false, false);
  for (int i = 0; i < n && i < 15; i++) {
    String sname = WiFi.SSID(i);
    if (sname.length()) portalScanOpts += "<option value='" + htmlEsc(sname.c_str()) + "'>";
  }
  WiFi.scanDelete();

  WiFi.mode(WIFI_AP_STA);
  if (!WiFi.softAP(portalSsid, portalPass)) { popup("No pudo crear", "la red del portal", 0); WiFi.mode(WIFI_STA); return false; }
  delay(200);
  IPAddress apIp = WiFi.softAPIP();
  portalDns = new DNSServer();
  portalDns->start(53, "*", apIp);              // todo nombre -> S3-OS (asi el celular abre el portal solo)
  portalSrv = new WebServer(80);
  portalSrv->on("/", HTTP_GET, portalPage);
  portalSrv->on("/save", HTTP_POST, portalSave);
  portalSrv->on("/dash", HTTP_GET, portalDash);
  portalSrv->on("/remote", HTTP_GET, portalRemote);
  portalSrv->on("/screen.bin", HTTP_GET, portalScreenBin);
  portalSrv->on("/api/state", HTTP_GET, portalApiState);
  portalSrv->on("/api/hist", HTTP_GET, portalApiHist);
  portalSrv->on("/update", HTTP_POST, portalUploadDone, portalUpload);
  portalSrv->on("/btn", HTTP_GET, []() {
    if (!portalAuth()) return;
    remoteButton(portalSrv->arg("k").toInt(), portalSrv->arg("l") == "1");
    portalSrv->send(200, "text/plain", "ok");
  });
  portalSrv->on("/log", HTTP_GET, []() {
    if (!portalAuth()) return;
    String lg = logTail(16000);
    portalSrv->send(200, "text/plain; charset=utf-8", lg.length() ? lg : String("(registro vacio)"));
  });
  portalSrv->on("/wifidel", HTTP_GET, []() {
    if (!portalAuth()) return;
    int i = portalSrv->arg("i").toInt();
    if (i >= 0 && i < savedCount) { portalMsg = String("Red borrada: ") + saved[i].ssid; savedDel(i); }
    portalRedirect();
  });
  portalSrv->on("/sw", HTTP_GET, []() {
    if (!portalAuth()) return;
    int k = portalSrv->arg("k").toInt();
    if (k >= 0 && k < itemsCount()) setSwitch(k, !items[k].on);
    needRedraw = true;
    if (portalSrv->hasArg("j")) portalSrv->send(200, "text/plain", "ok"); else portalRedirect();
  });
  portalSrv->on("/reboot", HTTP_GET, []() {
    if (!portalAuth()) return;
    portalSrv->send(200, "text/html; charset=utf-8", "<meta charset='utf-8'><body style='font-family:sans-serif'>Reiniciando S3-OS...</body>");
    delay(500);
    ESP.restart();
  });
  portalSrv->onNotFound(portalRedirect);
  portalSrv->begin();
  portalReqs = 0;
  portalRunFlag = true;
  xTaskCreatePinnedToCore(portalTaskFn, "portal", 10240, nullptr, 1, &portalTask, 1);
  logEvent("Portal web activo: red %s, http://%s", portalSsid, apIp.toString().c_str());
  return true;
}

void portalStop() {
  if (!portalActive()) return;
  portalRunFlag = false;
  uint32_t t0 = millis();
  while (portalTask && millis() - t0 < 2000) delay(10);   // la tarea cierra el servidor y termina
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  autoT = millis() - 60000;
  logEvent("Portal web detenido");
}

// Pantalla del portal: datos para conectarse. BACK sale y el portal SIGUE activo.
void portalMenu() {
  if (!portalActive() && !portalStart()) return;
  uint32_t tDraw = 0;
  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress) break;
    if (btn[B_ENTER].evLong) {
      if (confirm("Detener el portal?", "")) { portalStop(); break; }
      tDraw = 0;
    }
    if (tDraw == 0 || millis() - tDraw > 500) {
      tDraw = millis();
      char b[32];
      u8g2.clearBuffer();
      drawStatusBar("PORTAL WEB", false);
      u8g2.setFont(u8g2_font_5x7_tr);
      snprintf(b, sizeof b, "Red %s", portalSsid);
      u8g2.drawStr(1, 19, b);
      u8g2.setFont(u8g2_font_6x10_tr);
      snprintf(b, sizeof b, "Clave: %s", portalPass);
      u8g2.drawStr(1, 29, b);
      u8g2.setFont(u8g2_font_5x7_tr);
      snprintf(b, sizeof b, "http://%s", WiFi.softAPIP().toString().c_str());
      u8g2.drawStr(1, 38, b);
      if (WiFi.status() == WL_CONNECTED) {
        snprintf(b, sizeof b, "http://%s", WiFi.localIP().toString().c_str());
        u8g2.drawStr(1, 46, b);
      }
      snprintf(b, sizeof b, "%u conect. %lu pag.", WiFi.softAPgetStationNum(), (unsigned long)portalReqs);
      u8g2.drawStr(1, 55, b);
      u8g2.setFont(u8g2_font_4x6_tr);
      u8g2.drawStr(1, 63, "BACK: salir (sigue activo)  ENTER lrg: detener");
      u8g2.sendBuffer();
    }
    delay(10);
  }
  needRedraw = true;
}
