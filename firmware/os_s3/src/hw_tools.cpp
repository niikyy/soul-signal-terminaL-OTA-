// ======================================================================
//  hw_tools.cpp - frecuencimetro (PCNT) y temporizadores de los switches
// ======================================================================
// En un .cpp porque usa el driver de PCNT de ESP-IDF 5 (callbacks con tipos propios) y una
// tarea de FreeRTOS. La interfaz esta en os_s3.h.

#include "os_s3.h"
#include "driver/pulse_cnt.h"
#include "esp_timer.h"

// ---------------- Frecuencimetro ----------------
// PCNT cuenta flancos de subida por hardware (hasta decenas de MHz, sin cargar la CPU). Con
// accum_count el driver suma solo cada vez que el contador de 16 bits llega al limite, asi que
// pcnt_unit_get_count devuelve el total acumulado.
static pcnt_unit_handle_t    fUnit = nullptr;
static pcnt_channel_handle_t fChan = nullptr;
static constexpr int F_LIMIT = 30000;

bool freqBegin(uint8_t pin, bool pulldown) {
  freqEnd();
  pcnt_unit_config_t uc = {};
  uc.low_limit = -F_LIMIT;
  uc.high_limit = F_LIMIT;
  uc.flags.accum_count = 1;
  if (pcnt_new_unit(&uc, &fUnit) != ESP_OK) { fUnit = nullptr; return false; }
  pcnt_chan_config_t cc = {};
  cc.edge_gpio_num = pin;
  cc.level_gpio_num = -1;
  if (pcnt_new_channel(fUnit, &cc, &fChan) != ESP_OK) { freqEnd(); return false; }
  pcnt_channel_set_edge_action(fChan, PCNT_CHANNEL_EDGE_ACTION_INCREASE, PCNT_CHANNEL_EDGE_ACTION_HOLD);
  pcnt_unit_add_watch_point(fUnit, F_LIMIT);
  pcnt_unit_add_watch_point(fUnit, -F_LIMIT);
  if (pulldown) gpio_pulldown_en((gpio_num_t)pin); else gpio_pulldown_dis((gpio_num_t)pin);
  pcnt_unit_enable(fUnit);
  pcnt_unit_clear_count(fUnit);
  pcnt_unit_start(fUnit);
  return true;
}

int64_t freqCount() {
  int v = 0;
  if (fUnit) pcnt_unit_get_count(fUnit, &v);
  return v;
}

void freqEnd() {
  if (fUnit) {
    pcnt_unit_stop(fUnit);
    pcnt_unit_disable(fUnit);
  }
  if (fChan) { pcnt_del_channel(fChan); fChan = nullptr; }
  if (fUnit) { pcnt_del_unit(fUnit); fUnit = nullptr; }
}

// ---------------- Temporizadores de los switches ----------------
// Una tarea revisa cada segundo los 4 temporizadores y prende/apaga con setSwitch(). Corre
// aparte del bucle principal, asi funciona aunque estes dentro de cualquier modo (radio, etc.).
// Solo el horario diario se guarda en NVS ("swt"): sobrevive a reinicios. Los de cuenta
// regresiva y ciclo son de la sesion.
SwTimer swTimers[4] = {};
static TaskHandle_t swTask = nullptr;

static int minuteOfDay() {
  if (!timeValid()) return -1;
  time_t now = time(nullptr);
  struct tm t;
  localtime_r(&now, &t);
  return t.tm_hour * 60 + t.tm_min;
}

// true si a esta hora el horario diario dice "encendido" (soporta horarios que cruzan medianoche)
static bool dailyWantsOn(const SwTimer &t, int m) {
  if (t.onMin == t.offMin) return false;
  if (t.onMin < t.offMin) return m >= t.onMin && m < t.offMin;
  return m >= t.onMin || m < t.offMin;
}

static void swTick() {
  uint32_t now = millis();
  int m = minuteOfDay();
  for (uint8_t i = 0; i < 4 && i < itemsCount(); i++) {
    SwTimer &t = swTimers[i];
    switch (t.mode) {
      case SWT_OFF_AFTER:
      case SWT_ON_FOR:
        if (now - t.t0 >= t.a * 1000UL) {
          setSwitch(i, false);
          Serial.printf("Temporizador: %s apagado (fin de cuenta)\n", items[i].name);
          t.mode = SWT_NONE;
        }
        break;
      case SWT_CYCLE: {
        uint32_t len = (t.phaseOn ? t.a : t.b) * 1000UL;
        if (now - t.t0 >= len) {
          t.phaseOn = !t.phaseOn;
          t.t0 = now;
          setSwitch(i, t.phaseOn);
        }
        break;
      }
      case SWT_DAILY:
        if (m >= 0) {
          bool want = dailyWantsOn(t, m);
          if (want != items[i].on) {
            setSwitch(i, want);
            Serial.printf("Horario: %s -> %s\n", items[i].name, want ? "ON" : "OFF");
          }
        }
        break;
    }
  }
}

static void swTaskFn(void*) {
  for (;;) {
    swTick();
    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}

void swTimersBegin() {
  Preferences p;
  p.begin("swt", true);
  for (uint8_t i = 0; i < 4; i++) {
    char k[4];
    snprintf(k, sizeof k, "d%u", i);
    uint32_t v = p.getULong(k, 0);             // 0 = sin horario; si no: (on << 16) | off, +1 para distinguir
    if (v) {
      swTimers[i].mode = SWT_DAILY;
      swTimers[i].onMin = ((v >> 16) & 0xFFFF) - 1;
      swTimers[i].offMin = (v & 0xFFFF) - 1;
    }
  }
  p.end();
  if (!swTask) xTaskCreatePinnedToCore(swTaskFn, "swtimer", 3072, nullptr, 1, &swTask, 1);
}

void swTimerSet(uint8_t i, const SwTimer &tIn) {
  if (i >= 4) return;
  SwTimer t = tIn;
  t.t0 = millis();
  if (t.mode == SWT_ON_FOR) setSwitch(i, true);
  if (t.mode == SWT_CYCLE) { t.phaseOn = true; setSwitch(i, true); }
  swTimers[i] = t;
  Preferences p;                               // solo el horario diario se guarda
  p.begin("swt", false);
  char k[4];
  snprintf(k, sizeof k, "d%u", i);
  if (t.mode == SWT_DAILY) p.putULong(k, ((uint32_t)(t.onMin + 1) << 16) | (uint32_t)(t.offMin + 1));
  else p.remove(k);
  p.end();
  swTick();                                    // aplica de inmediato (p. ej. horario ya en curso)
}

uint32_t swTimerRemaining(uint8_t i) {
  if (i >= 4) return 0;
  const SwTimer &t = swTimers[i];
  uint32_t el = (millis() - t.t0) / 1000;
  switch (t.mode) {
    case SWT_OFF_AFTER:
    case SWT_ON_FOR: return t.a > el ? t.a - el : 0;
    case SWT_CYCLE: { uint32_t len = t.phaseOn ? t.a : t.b; return len > el ? len - el : 0; }
    case SWT_DAILY: {
      int m = minuteOfDay();
      if (m < 0) return 0;
      int target = items[i].on ? t.offMin : t.onMin;
      int d = target - m;
      if (d <= 0) d += 1440;
      return (uint32_t)d * 60;
    }
  }
  return 0;
}
