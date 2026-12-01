// ======================= Recepcion en segundo plano + avisos =======================
// Parte de S3-OS (va junto a os_s3.ino; el IDE/PlatformIO une todos los .ino en uno).
//
// Radio > Segundo plano: deja escuchando, mientras usas cualquier otra parte de S3-OS,
//   - LoRa     mensajes del chat (Radio > LoRa E22 > Mensajes): se confirman (ACK) solos
//   - ESP-NOW  mensajes, "hola" y ping de otros equipos
// Cada mensaje llega a la BANDEJA (Radio > Bandeja) y la barra de estado muestra un sobre con
// la cantidad sin leer. Tambien queda en el registro y sale por MQTT (<base>/msg).
//
// El E22 es uno solo: cuando abres una herramienta LoRa (espectro, enlace, TX continuo...),
// esa herramienta lo toma y la escucha de fondo se pausa sola (ver struct LoraFg en os_s3.h).

#include "os_s3.h"                     // tipos y funciones compartidas (para el IntelliSense de VS Code)

bool bgLoraOn = false, bgEspNowOn = false;
constexpr uint8_t NOTIF_MAX = 12;
Notif    notifs[NOTIF_MAX];
uint8_t  notifCount = 0, notifUnreadN = 0;
portMUX_TYPE notifMux = portMUX_INITIALIZER_UNLOCKED;
std::atomic<int>  bgLoraPause{0};
std::atomic<bool> bgLoraIdle{true};
uint32_t bgLoraPkts = 0, bgEnPkts = 0;
TaskHandle_t bgTask = nullptr;

void notifyPush(const char* src, const char* text) {
  portENTER_CRITICAL(&notifMux);
  if (notifCount == NOTIF_MAX) { memmove(notifs, notifs + 1, sizeof(Notif) * (NOTIF_MAX - 1)); notifCount--; }
  Notif &n = notifs[notifCount++];
  snprintf(n.src, sizeof n.src, "%s", src);
  snprintf(n.text, sizeof n.text, "%s", text);
  n.t = millis();
  if (notifUnreadN < 99) notifUnreadN++;
  portEXIT_CRITICAL(&notifMux);
  char m[72];
  snprintf(m, sizeof m, "%s: %s", src, text);
  mqttPublishEvent("msg", m);
  needRedraw = true;                           // para que el sobre aparezca en la barra de estado
}

uint8_t notifyUnread() { return notifUnreadN; }

void bgLoraSuspend() {
  bgLoraPause++;
  if (!bgLoraOn) return;
  uint32_t t0 = millis();                      // espera a que la tarea suelte el E22
  while (!bgLoraIdle.load() && millis() - t0 < 300) delay(5);
}

void bgLoraResume() {
  if (bgLoraPause.load() > 0) bgLoraPause--;
}

void bgSave() {
  Preferences p;
  p.begin("bg", false);
  p.putBool("lora", bgLoraOn);
  p.putBool("en", bgEspNowOn);
  p.end();
}

void bgTaskFn(void*) {
  bool listening = false, enStarted = false;
  uint32_t tHello = 0, tCheck = 0;
  for (;;) {
    // ---- LoRa: escucha con startReceive() + bandera DIO1 ----
    if (bgLoraOn && bgLoraPause.load() == 0 && loraReady && items[3].on) {
      bgLoraIdle = false;
      if (!listening) { e22.startReceive(); listening = true; }
      if (digitalRead(3)) {                  // DIO1 del E22 (GPIO3): paquete recibido
        uint8_t buf[256];
        int16_t st = e22.readData(buf, 0);
        size_t len = min<size_t>(e22.getPacketLength(), 255);
        float rssi = e22.getRSSI();
        if (st == RADIOLIB_ERR_NONE) {
          bgLoraPkts++;
          if (len >= 4 && memcmp(buf, "S3L", 3) == 0) lmHandle(buf, len, rssi);   // chat: guarda, avisa y contesta ACK
          else Serial.printf("[fondo] LoRa %u bytes, %.0f dBm (no es del chat)\n", (unsigned)len, rssi);
        }
        e22.startReceive();
      }
    } else {
      listening = false;                       // al reanudar se vuelve a llamar a startReceive()
      bgLoraIdle = true;
      if (bgLoraOn && (!loraReady || !items[3].on) && bgLoraPause.load() == 0) {
        bgLoraOn = false;                      // apagaron el E22: se desactiva la escucha
        logEvent("Segundo plano: LoRa desactivado (E22 apagado)");
      }
    }

    // ---- ESP-NOW ----
    if (bgEspNowOn) {
      if (millis() - tCheck > 5000) {          // si alguien apago el WiFi, se vuelve a levantar ESP-NOW
        tCheck = millis();
        if (WiFi.getMode() == WIFI_OFF && enStarted) { netEspNowEnd(); enStarted = false; }
      }
      if (!enStarted) enStarted = netEspNowBegin(WiFi.status() == WL_CONNECTED ? WiFi.channel() : 1);
      if (enStarted && !enFgActive) {
        EnPacket p;
        while (netEspNowRecv(&p)) { bgEnPkts++; enHandle(p); }   // mensajes: bandeja; ping: responde
        if (millis() - tHello > 5000) {
          tHello = millis();
          uint8_t b[24];
          memcpy(b, "S3NH", 4);
          size_t n = min<size_t>(strlen(devName), sizeof b - 4);
          memcpy(b + 4, devName, n);
          const uint8_t bc[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
          netEspNowSend(bc, b, 4 + n);
        }
      }
    } else if (enStarted && !enFgActive) {
      netEspNowEnd();
      enStarted = false;
    }
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}

void bgBegin() {
  Preferences p;
  p.begin("bg", true);
  bool lora = p.getBool("lora", false);
  bgEspNowOn = p.getBool("en", false);
  p.end();
  if (lora && loraUp()) bgLoraOn = true;       // al encender: prende el E22 y queda escuchando
  if (!bgTask) xTaskCreatePinnedToCore(bgTaskFn, "bgrx", 6144, nullptr, 1, &bgTask, 1);
  if (bgLoraOn || bgEspNowOn) logEvent("Segundo plano: LoRa %s, ESP-NOW %s", bgLoraOn ? "on" : "off", bgEspNowOn ? "on" : "off");
}

void bgMenu() {
  static char lb[4][28];
  uint8_t sel = 0;
  while (true) {
    snprintf(lb[0], 28, "Escuchar LoRa: %s", bgLoraOn ? "Si" : "No");
    snprintf(lb[1], 28, "Escuchar ESP-NOW: %s", bgEspNowOn ? "Si" : "No");
    snprintf(lb[2], 28, "Recibidos L%lu E%lu", (unsigned long)bgLoraPkts, (unsigned long)bgEnPkts);
    snprintf(lb[3], 28, "Bandeja (%u sin leer)", notifUnreadN);
    int r = pickMenu("SEGUNDO PLANO", lb, 4, sel);
    if (r < 0) return;
    sel = r;
    if (r == 0) {
      if (!bgLoraOn) { if (loraUp()) { bgLoraOn = true; popup("LoRa escuchando", "en segundo plano", 1500); } }
      else bgLoraOn = false;
      bgSave();
      logEvent("Segundo plano LoRa: %s", bgLoraOn ? "on" : "off");
    } else if (r == 1) {
      bgEspNowOn = !bgEspNowOn;
      bgSave();
      logEvent("Segundo plano ESP-NOW: %s", bgEspNowOn ? "on" : "off");
      if (bgEspNowOn && WiFi.status() == WL_CONNECTED && WiFi.channel() != 1)
        popup("ESP-NOW en canal", "de tu WiFi (otros igual)", 0);
    } else if (r == 3) {
      inboxView();
    }
  }
}

// Bandeja: lo mas nuevo arriba. ENTER largo la vacia.
void inboxView() {
  notifUnreadN = 0;
  uint8_t top = 0;
  bool redraw = true;
  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress) break;
    if (btn[B_UP].evStep && top > 0) { top--; redraw = true; }
    if (btn[B_DOWN].evStep && top + 1 < notifCount) { top++; redraw = true; }
    if (btn[B_ENTER].evLong) {
      portENTER_CRITICAL(&notifMux); notifCount = 0; notifUnreadN = 0; portEXIT_CRITICAL(&notifMux);
      redraw = true;
    }
    if (notifUnreadN) { notifUnreadN = 0; redraw = true; }   // llego algo mientras se mira
    if (redraw) {
      redraw = false;
      char b[32];
      u8g2.clearBuffer();
      snprintf(b, sizeof b, "BANDEJA  %u", notifCount);
      drawStatusBar(b, false);
      u8g2.setFont(u8g2_font_5x7_tr);
      if (!notifCount) {
        u8g2.drawStr(1, 26, "Sin mensajes");
        u8g2.drawStr(1, 36, "Activa Radio > Segundo");
        u8g2.drawStr(1, 44, "plano para recibir");
      }
      // cada aviso ocupa 2 renglones: "origen  hace X" y el texto
      for (uint8_t r = 0; r < 3 && top + r < notifCount; r++) {
        const Notif &n = notifs[notifCount - 1 - (top + r)];
        uint32_t ago = (millis() - n.t) / 1000;
        int y = 19 + r * 16;
        if (ago < 3600) snprintf(b, sizeof b, "%s  hace %lum", n.src, (unsigned long)(ago / 60));
        else snprintf(b, sizeof b, "%s  hace %luh", n.src, (unsigned long)(ago / 3600));
        u8g2.drawBox(0, y - 6, 3, 13);
        u8g2.drawStr(5, y, b);
        snprintf(b, sizeof b, "%.24s", n.text);
        u8g2.drawStr(5, y + 7, b);
      }
      u8g2.setFont(u8g2_font_4x6_tr);
      u8g2.drawStr(1, 64, "UP/DN mover  ENTER largo: vaciar");
      u8g2.sendBuffer();
    }
    delay(20);
  }
  needRedraw = true;
}
