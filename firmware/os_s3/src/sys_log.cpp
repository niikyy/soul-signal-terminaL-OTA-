// ======================================================================
//  sys_log.cpp - registro de eventos de S3-OS en LittleFS
// ======================================================================
// Cada evento queda en /log.txt con fecha y hora (o tiempo desde el arranque si aun no hay
// NTP) y tambien sale por el monitor serie. Al pasar de 48 KB se rota a /log.old (asi nunca
// ocupa mas de ~96 KB). Se puede ver en Sistema > Registro, en el portal web (/log) y con el
// comando "log" de la consola.
//
// Particion: "spiffs" en la tabla normal; "s3data" en la tabla de arranque dual (Meshtastic usa
// "spiffs" para lo suyo). Lo elige el build flag S3_FS_LABEL.

#include "os_s3.h"
#include <LittleFS.h>
#include <stdarg.h>

#ifndef S3_FS_LABEL
#define S3_FS_LABEL "spiffs"
#endif

static bool              fsOk = false;
static SemaphoreHandle_t logMtx = nullptr;
static constexpr size_t  LOG_MAX = 48 * 1024;

bool logInit() {
  if (!logMtx) logMtx = xSemaphoreCreateMutex();
  fsOk = LittleFS.begin(true, "/fs", 5, S3_FS_LABEL);
  if (!fsOk) Serial.printf("LOG: no se pudo montar LittleFS (particion '%s')\n", S3_FS_LABEL);
  return fsOk;
}

bool logFsOk() { return fsOk; }

void logEvent(const char* fmt, ...) {
  char msg[160];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof msg, fmt, ap);
  va_end(ap);
  char ts[24];
  if (timeValid()) {
    time_t now = time(nullptr);
    struct tm t;
    localtime_r(&now, &t);
    strftime(ts, sizeof ts, "%m-%d %H:%M:%S", &t);
  } else {
    snprintf(ts, sizeof ts, "+%lus", (unsigned long)(millis() / 1000));
  }
  Serial.printf("[LOG %s] %s\n", ts, msg);
  mqttPublishEvent("log", msg);                // si MQTT esta conectado, tambien sale por <base>/log
  if (!fsOk || !logMtx) return;
  if (xSemaphoreTake(logMtx, pdMS_TO_TICKS(200)) != pdTRUE) return;
  File f = LittleFS.open("/log.txt", FILE_APPEND);
  if (f) {
    f.printf("%s %s\n", ts, msg);
    size_t sz = f.size();
    f.close();
    if (sz > LOG_MAX) {
      LittleFS.remove("/log.old");
      LittleFS.rename("/log.txt", "/log.old");
    }
  }
  xSemaphoreGive(logMtx);
}

String logTail(size_t maxBytes) {
  String out;
  if (!fsOk || !logMtx) return out;
  if (xSemaphoreTake(logMtx, pdMS_TO_TICKS(500)) != pdTRUE) return out;
  File f = LittleFS.open("/log.txt", FILE_READ);
  if (f) {
    size_t sz = f.size();
    size_t start = sz > maxBytes ? sz - maxBytes : 0;
    f.seek(start);
    if (start) f.readStringUntil('\n');        // descarta la linea cortada
    out.reserve(min(sz, maxBytes) + 1);
    while (f.available()) out += (char)f.read();
    f.close();
  }
  xSemaphoreGive(logMtx);
  return out;
}

void logClear() {
  if (!fsOk || !logMtx) return;
  if (xSemaphoreTake(logMtx, pdMS_TO_TICKS(500)) != pdTRUE) return;
  LittleFS.remove("/log.txt");
  LittleFS.remove("/log.old");
  xSemaphoreGive(logMtx);
}

size_t logSizeBytes() {
  if (!fsOk) return 0;
  File f = LittleFS.open("/log.txt", FILE_READ);
  size_t s = f ? f.size() : 0;
  if (f) f.close();
  return s;
}
