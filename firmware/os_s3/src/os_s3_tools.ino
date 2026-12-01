// ======================= Fase 4: Herramientas =======================
// Parte de S3-OS (va junto a os_s3.ino; el IDE/PlatformIO une todos los .ino en uno).
//
//   Sensores I2C   escanea el bus (SDA 8 / SCL 9), identifica chips comunes y lee en vivo:
//                  BME280/BMP280, SHT3x, AHT10/20, BH1750, MPU6050, INA219, DS3231, MLX90614
//   Probador GPIO  entrada (nivel, flancos y forma de onda), salida (alternar) o analogico (mV)
//   Generador PWM  LEDC: frecuencia 1 Hz .. 10 MHz (1-2-5 + ajuste fino) y ciclo de trabajo
//   Frecuencimetro cuenta flancos por hardware (PCNT): Hz/kHz/MHz, periodo y grafico
//   Temporizadores (Energia) apagar en X, encender por X, ciclo ON/OFF u horario diario
//
// PINES: en esta placa casi todos los GPIO ya tienen dueno (radios, OLED, botones). El selector
// muestra que hace cada uno y pide confirmacion si esta en uso. Pines de la flash/PSRAM
// (26-37) no aparecen. Al terminar con un pin "ocupado", reinicia si algo deja de responder.

#include "os_s3.h"                     // tipos y funciones compartidas (para el IntelliSense de VS Code)

// ---------------- Pines ----------------
const char* gpioRole(uint8_t p) {
  switch (p) {
    case 0:  return "BOOT";
    case 1:  return "EN nRF #1";
    case 2:  return "EN nRF #2";
    case 3:  return "E22 DIO1";
    case 4:  return "EN USB host";
    case 5:  return "EN E22";
    case 6:  return "nRF1 CSN";
    case 7:  return "nRF1 CE";
    case 8:  return "conector I2C SDA";
    case 9:  return "conector I2C SCL";
    case 10: return "nRF2 CE";
    case 11: return "SPI MOSI";
    case 12: return "SPI SCK";
    case 13: return "SPI MISO";
    case 14: return "nRF2 CSN";
    case 15: return "E22 NSS";
    case 16: return "E22 RST";
    case 17: return "Boton UP";
    case 18: return "Boton ENTER";
    case 19: return "USB D-";
    case 20: return "USB D+";
    case 21: return "Boton BACK";
    case 38: return "Boton DOWN";
    case 39: return "OLED CS";
    case 40: return "OLED DC";
    case 41: return "OLED RES";
    case 42: return "E22 BUSY";
    case 43: return "UART TX (serie)";
    case 44: return "UART RX (serie)";
    case 47: return "E22 TXEN";
    case 48: return "E22 RXEN";
    default: return nullptr;
  }
}

// Pines del CONECTOR I2C (8 y 9): los unicos accesibles desde fuera en esta placa. Se pueden usar
// libremente para las herramientas si no hay un sensor I2C conectado en ese momento.
// (GPIO45/46 estan libres en el ESP32-S3 pero no salen a ningun conector: no se listan.)
bool gpioSoft(uint8_t p) { return p == 8 || p == 9; }

// Primero los del conector; el resto solo sirve para probar pines internos (con confirmacion)
const uint8_t GPIO_LIST[] = {8, 9, 1, 2, 3, 4, 5, 6, 7, 10, 14, 15, 16, 42, 47, 48, 43, 44, 0,
                             11, 12, 13, 17, 18, 21, 38, 39, 40, 41, 19, 20};
constexpr uint8_t N_GPIO_LIST = sizeof(GPIO_LIST) / sizeof(GPIO_LIST[0]);

// Elegir un GPIO de la lista. adcOnly = solo pines con ADC (1..20). Devuelve -1 si se cancela.
int pickGpio(const char* title, bool adcOnly) {
  static char labels[N_GPIO_LIST][28];
  uint8_t map[N_GPIO_LIST];
  uint8_t n = 0;
  for (uint8_t i = 0; i < N_GPIO_LIST; i++) {
    uint8_t p = GPIO_LIST[i];
    if (adcOnly && (p < 1 || p > 20)) continue;
    const char* r = gpioRole(p);
    if (gpioSoft(p)) snprintf(labels[n], 28, "GPIO%-2u conector %s", p, p == 8 ? "SDA" : "SCL");
    else             snprintf(labels[n], 28, "GPIO%-2u %s !", p, r ? r : "interno");
    map[n++] = p;
  }
  int r = pickMenu(title, labels, n, 0);
  if (r < 0) return -1;
  uint8_t p = map[r];
  const char* role = gpioRole(p);
  if (!gpioSoft(p)) {
    char l2[24];
    snprintf(l2, sizeof l2, "%.19s", role ? role : "pin interno");
    if (!confirm("Pin interno, en uso:", l2)) return -1;
  }
  return p;
}

// Restaura un pin al salir de una herramienta
void gpioRelease(uint8_t p) {
  pinMode(p, INPUT);
  if (!gpioSoft(p)) popup("Pin del sistema", "Reinicia si falla algo", 2500);
}

// ---------------- Ajustes numericos ----------------
// Tiempo en segundos (H:MM:SS). Pasos que aceleran al mantener: 10 s -> 1 min -> 10 min.
bool timeAdjust(const char* title, uint32_t* secs, uint32_t lo, uint32_t hi) {
  uint32_t v = *secs;
  bool redraw = true;
  while (true) {
    pollButtons();
    uint32_t held = 0;
    if (btn[B_UP].state) held = millis() - btn[B_UP].tDown;
    if (btn[B_DOWN].state) held = millis() - btn[B_DOWN].tDown;
    uint32_t st = held > 4000 ? 600 : held > 1500 ? 60 : 10;
    if (btn[B_UP].evStep)   { v = min(hi, v + st); redraw = true; }
    if (btn[B_DOWN].evStep) { v = (v > lo + st) ? v - st : lo; redraw = true; }
    if (btn[B_ENTER].evPress) { *secs = v; needRedraw = true; return true; }
    if (btn[B_BACK].evPress)  { needRedraw = true; return false; }
    if (redraw) {
      redraw = false;
      char b[20];
      u8g2.clearBuffer();
      drawStatusBar(title, false);
      u8g2.setFont(u8g2_font_helvB14_tr);
      snprintf(b, sizeof b, "%lu:%02lu:%02lu", (unsigned long)(v / 3600), (unsigned long)(v / 60 % 60), (unsigned long)(v % 60));
      u8g2.drawStr((128 - u8g2.getStrWidth(b)) / 2, 38, b);
      u8g2.setFont(u8g2_font_5x7_tr);
      u8g2.drawStr(1, 52, "mantener: pasos mas grandes");
      u8g2.drawStr(1, 62, "UP/DOWN  ENTER ok  BACK");
      u8g2.sendBuffer();
    }
    delay(5);
  }
}

// Hora del dia HH:MM en minutos (0..1439), pasos de 1 min (5 min al mantener)
bool clockAdjust(const char* title, uint16_t* mins) {
  int v = *mins;
  bool redraw = true;
  while (true) {
    pollButtons();
    uint32_t held = 0;
    if (btn[B_UP].state) held = millis() - btn[B_UP].tDown;
    if (btn[B_DOWN].state) held = millis() - btn[B_DOWN].tDown;
    int st = held > 1500 ? 5 : 1;
    if (btn[B_UP].evStep)   { v = (v + st) % 1440; redraw = true; }
    if (btn[B_DOWN].evStep) { v = (v - st + 1440) % 1440; redraw = true; }
    if (btn[B_ENTER].evPress) { *mins = v; needRedraw = true; return true; }
    if (btn[B_BACK].evPress)  { needRedraw = true; return false; }
    if (redraw) {
      redraw = false;
      char b[12];
      u8g2.clearBuffer();
      drawStatusBar(title, false);
      u8g2.setFont(u8g2_font_logisoso24_tn);
      snprintf(b, sizeof b, "%02d:%02d", v / 60, v % 60);
      u8g2.drawStr((128 - u8g2.getStrWidth(b)) / 2, 44, b);
      u8g2.setFont(u8g2_font_5x7_tr);
      u8g2.drawStr(1, 62, "UP/DOWN  ENTER ok  BACK");
      u8g2.sendBuffer();
    }
    delay(5);
  }
}

// ======================= Sensores I2C =======================
// enum I2cKind: en os_s3.h (lo usan las firmas de funciones y los prototipos automaticos)

bool i2cWr(uint8_t a, uint8_t reg, uint8_t v) {
  Wire.beginTransmission(a); Wire.write(reg); Wire.write(v);
  return Wire.endTransmission() == 0;
}
bool i2cRd(uint8_t a, uint8_t reg, uint8_t* buf, uint8_t n) {
  Wire.beginTransmission(a); Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(a, n) != n) return false;
  for (uint8_t i = 0; i < n; i++) buf[i] = Wire.read();
  return true;
}
bool i2cCmd(uint8_t a, const uint8_t* c, uint8_t n) {
  Wire.beginTransmission(a); Wire.write(c, n);
  return Wire.endTransmission() == 0;
}
bool i2cRaw(uint8_t a, uint8_t* buf, uint8_t n) {
  if (Wire.requestFrom(a, n) != n) return false;
  for (uint8_t i = 0; i < n; i++) buf[i] = Wire.read();
  return true;
}

uint8_t crc8sht(const uint8_t* d, uint8_t n) {
  uint8_t c = 0xFF;
  for (uint8_t i = 0; i < n; i++) { c ^= d[i]; for (uint8_t b = 0; b < 8; b++) c = (c & 0x80) ? (c << 1) ^ 0x31 : c << 1; }
  return c;
}

// Identifica que hay en una direccion
I2cKind i2cIdentify(uint8_t a, const char** name) {
  uint8_t v[3];
  if (a == 0x76 || a == 0x77) {
    if (i2cRd(a, 0xD0, v, 1)) {
      if (v[0] == 0x60) { *name = "BME280 temp/hum/pres"; return IK_BME280; }
      if (v[0] == 0x58) { *name = "BMP280 temp/presion"; return IK_BMP280; }
      if (v[0] == 0x61) { *name = "BME680 (solo ident.)"; return IK_OTHER; }
    }
    *name = "Bosch? (0x76/77)"; return IK_OTHER;
  }
  if (a == 0x68 || a == 0x69) {
    if (i2cRd(a, 0x75, v, 1) && (v[0] == 0x68 || v[0] == 0x70 || v[0] == 0x71 || v[0] == 0x73 || v[0] == 0x98)) {
      *name = "MPU6050/6500 IMU"; return IK_MPU;
    }
    if (a == 0x68) { *name = "DS3231/DS1307 reloj"; return IK_DS3231; }
  }
  if (a == 0x44 || a == 0x45) {                // SHT3x responde el estado con CRC valido
    const uint8_t c[2] = {0xF3, 0x2D};
    if (i2cCmd(a, c, 2)) { delay(2); if (i2cRaw(a, v, 3) && crc8sht(v, 2) == v[2]) { *name = "SHT3x temp/humedad"; return IK_SHT3X; } }
  }
  if (a >= 0x40 && a <= 0x45) {                // INA219: registro de config ~0x399F tras reset
    if (i2cRd(a, 0x00, v, 2) && ((v[0] << 8) | v[1]) != 0 && ((v[0] << 8) | v[1]) != 0xFFFF) { *name = "INA219 V / corriente"; return IK_INA219; }
    if (a == 0x40) { *name = "HTU21D/Si7021?"; return IK_OTHER; }
  }
  if (a == 0x38) { *name = "AHT10/AHT20 temp/hum"; return IK_AHT; }
  if (a == 0x23 || a == 0x5C) { *name = "BH1750 luz (lux)"; return IK_BH1750; }
  if (a == 0x5A) { *name = "MLX90614 temp IR"; return IK_MLX; }
  if (a == 0x3C || a == 0x3D) { *name = "Pantalla OLED"; return IK_OTHER; }
  if (a >= 0x20 && a <= 0x27) { *name = "Expansor PCF8574/MCP"; return IK_OTHER; }
  if (a >= 0x48 && a <= 0x4B) { *name = "ADC ADS1115/PCF8591"; return IK_OTHER; }
  if (a >= 0x50 && a <= 0x57) { *name = "EEPROM 24Cxx"; return IK_OTHER; }
  if (a == 0x29) { *name = "VL53L0X / TSL2591"; return IK_OTHER; }
  if (a == 0x39) { *name = "APDS9960 / TSL2561"; return IK_OTHER; }
  if (a == 0x53) { *name = "ADXL345 acelerom."; return IK_OTHER; }
  if (a == 0x1E) { *name = "HMC5883 brujula"; return IK_OTHER; }
  if (a == 0x0D) { *name = "QMC5883 brujula"; return IK_OTHER; }
  if (a == 0x60) { *name = "MCP4725 / Si5351"; return IK_OTHER; }
  if (a == 0x70) { *name = "TCA9548A multiplex."; return IK_OTHER; }
  *name = "Desconocido";
  return IK_OTHER;
}

// ---- BME280 / BMP280 (compensacion oficial de Bosch, enteros) ----
struct Bme {
  uint16_t T1, P1; int16_t T2, T3, P2, P3, P4, P5, P6, P7, P8, P9;
  uint8_t H1, H3; int16_t H2, H4, H5; int8_t H6;
  int32_t tFine;
};
Bme bme;

bool bmeInit(uint8_t a, bool hum) {
  uint8_t c[26];
  if (!i2cRd(a, 0x88, c, 26)) return false;
  bme.T1 = c[0] | c[1] << 8;  bme.T2 = c[2] | c[3] << 8;  bme.T3 = c[4] | c[5] << 8;
  bme.P1 = c[6] | c[7] << 8;  bme.P2 = c[8] | c[9] << 8;  bme.P3 = c[10] | c[11] << 8;
  bme.P4 = c[12] | c[13] << 8; bme.P5 = c[14] | c[15] << 8; bme.P6 = c[16] | c[17] << 8;
  bme.P7 = c[18] | c[19] << 8; bme.P8 = c[20] | c[21] << 8; bme.P9 = c[22] | c[23] << 8;
  bme.H1 = c[25];
  if (hum) {
    uint8_t h[7];
    if (!i2cRd(a, 0xE1, h, 7)) return false;
    bme.H2 = h[0] | h[1] << 8; bme.H3 = h[2];
    bme.H4 = (int16_t)(h[3] << 4 | (h[4] & 0x0F));
    bme.H5 = (int16_t)(h[5] << 4 | h[4] >> 4);
    bme.H6 = (int8_t)h[6];
    i2cWr(a, 0xF2, 0x01);                      // humedad x1 (antes de ctrl_meas)
  }
  i2cWr(a, 0xF5, 0xA0);                        // standby 1 s
  i2cWr(a, 0xF4, 0x27);                        // temp x1, presion x1, modo normal
  return true;
}

bool bmeRead(uint8_t a, bool hum, float* t, float* p, float* h) {
  uint8_t d[8];
  if (!i2cRd(a, 0xF7, d, hum ? 8 : 6)) return false;
  int32_t adcP = (int32_t)d[0] << 12 | d[1] << 4 | d[2] >> 4;
  int32_t adcT = (int32_t)d[3] << 12 | d[4] << 4 | d[5] >> 4;
  int32_t v1 = ((((adcT >> 3) - ((int32_t)bme.T1 << 1))) * bme.T2) >> 11;
  int32_t v2 = (((((adcT >> 4) - (int32_t)bme.T1) * ((adcT >> 4) - (int32_t)bme.T1)) >> 12) * bme.T3) >> 14;
  bme.tFine = v1 + v2;
  *t = ((bme.tFine * 5 + 128) >> 8) / 100.0f;
  int64_t q1 = (int64_t)bme.tFine - 128000, q2 = q1 * q1 * bme.P6;
  q2 += (q1 * bme.P5) << 17;
  q2 += (int64_t)bme.P4 << 35;
  q1 = ((q1 * q1 * bme.P3) >> 8) + ((q1 * bme.P2) << 12);
  q1 = ((((int64_t)1) << 47) + q1) * bme.P1 >> 33;
  if (q1) {
    int64_t pp = 1048576 - adcP;
    pp = (((pp << 31) - q2) * 3125) / q1;
    q1 = ((int64_t)bme.P9 * (pp >> 13) * (pp >> 13)) >> 25;
    q2 = ((int64_t)bme.P8 * pp) >> 19;
    pp = ((pp + q1 + q2) >> 8) + ((int64_t)bme.P7 << 4);
    *p = pp / 25600.0f;                        // hPa
  } else *p = NAN;
  *h = NAN;
  if (hum) {
    int32_t adcH = (int32_t)d[6] << 8 | d[7];
    int32_t x = bme.tFine - 76800;
    x = (((((adcH << 14) - ((int32_t)bme.H4 << 20) - ((int32_t)bme.H5 * x)) + 16384) >> 15) *
         (((((((x * bme.H6) >> 10) * (((x * bme.H3) >> 11) + 32768)) >> 10) + 2097152) * bme.H2 + 8192) >> 14));
    x = x - (((((x >> 15) * (x >> 15)) >> 7) * bme.H1) >> 4);
    x = x < 0 ? 0 : (x > 419430400 ? 419430400 : x);
    *h = (x >> 12) / 1024.0f;
  }
  return true;
}

// Lee un sensor y deja hasta 4 lineas de texto. Devuelve false si fallo la lectura.
bool i2cReadSensor(uint8_t a, I2cKind k, char lines[4][26], bool first) {
  for (uint8_t i = 0; i < 4; i++) lines[i][0] = 0;
  uint8_t d[14];
  switch (k) {
    case IK_BME280: case IK_BMP280: {
      bool hum = (k == IK_BME280);
      if (first && !bmeInit(a, hum)) return false;
      float t, p, h;
      if (!bmeRead(a, hum, &t, &p, &h)) return false;
      snprintf(lines[0], 26, "Temp     %.2f C", t);
      snprintf(lines[1], 26, "Presion  %.1f hPa", p);
      if (hum) snprintf(lines[2], 26, "Humedad  %.1f %%", h);
      snprintf(lines[3], 26, "Altitud~ %.0f m", 44330.0f * (1.0f - powf(p / 1013.25f, 0.1903f)));
      return true;
    }
    case IK_SHT3X: {
      const uint8_t c[2] = {0x24, 0x00};       // medicion unica, repetibilidad alta
      if (!i2cCmd(a, c, 2)) return false;
      delay(16);
      if (!i2cRaw(a, d, 6) || crc8sht(d, 2) != d[2] || crc8sht(d + 3, 2) != d[5]) return false;
      snprintf(lines[0], 26, "Temp     %.2f C", -45 + 175 * ((d[0] << 8) | d[1]) / 65535.0f);
      snprintf(lines[1], 26, "Humedad  %.1f %%", 100 * ((d[3] << 8) | d[4]) / 65535.0f);
      return true;
    }
    case IK_AHT: {
      if (first) { const uint8_t ini[3] = {0xBE, 0x08, 0x00}; i2cCmd(a, ini, 3); delay(20); }
      const uint8_t c[3] = {0xAC, 0x33, 0x00};
      if (!i2cCmd(a, c, 3)) return false;
      delay(85);
      if (!i2cRaw(a, d, 6) || (d[0] & 0x80)) return false;     // bit 7 = ocupado
      uint32_t rh = ((uint32_t)d[1] << 12) | ((uint32_t)d[2] << 4) | (d[3] >> 4);
      uint32_t rt = (((uint32_t)d[3] & 0x0F) << 16) | ((uint32_t)d[4] << 8) | d[5];
      snprintf(lines[0], 26, "Temp     %.2f C", rt * 200.0f / 1048576.0f - 50);
      snprintf(lines[1], 26, "Humedad  %.1f %%", rh * 100.0f / 1048576.0f);
      return true;
    }
    case IK_BH1750: {
      if (first) { const uint8_t on[1] = {0x01}, mode[1] = {0x10}; i2cCmd(a, on, 1); i2cCmd(a, mode, 1); delay(180); }
      if (!i2cRaw(a, d, 2)) return false;
      snprintf(lines[0], 26, "Luz      %.1f lux", ((d[0] << 8) | d[1]) / 1.2f);
      return true;
    }
    case IK_MPU: {
      if (first) i2cWr(a, 0x6B, 0x00);         // despertar
      if (!i2cRd(a, 0x3B, d, 14)) return false;
      auto s16 = [&](uint8_t i) { return (int16_t)((d[i] << 8) | d[i + 1]); };
      snprintf(lines[0], 26, "Acc g %+.2f %+.2f %+.2f", s16(0) / 16384.0f, s16(2) / 16384.0f, s16(4) / 16384.0f);
      snprintf(lines[1], 26, "Gir %+.0f %+.0f %+.0f d/s", s16(8) / 131.0f, s16(10) / 131.0f, s16(12) / 131.0f);
      snprintf(lines[2], 26, "Temp chip %.1f C", s16(6) / 340.0f + 36.53f);
      return true;
    }
    case IK_INA219: {
      if (!i2cRd(a, 0x02, d, 2)) return false;
      float bus = (((d[0] << 8) | d[1]) >> 3) * 0.004f;
      if (!i2cRd(a, 0x01, d + 2, 2)) return false;
      float shunt = (int16_t)((d[2] << 8) | d[3]) * 0.01f;          // mV
      snprintf(lines[0], 26, "Bus      %.3f V", bus);
      snprintf(lines[1], 26, "Shunt    %.2f mV", shunt);
      snprintf(lines[2], 26, "I (R 0.1) %.1f mA", shunt / 0.1f);
      return true;
    }
    case IK_DS3231: {
      if (!i2cRd(a, 0x00, d, 7)) return false;
      auto bcd = [](uint8_t v) { return (v >> 4) * 10 + (v & 0x0F); };
      snprintf(lines[0], 26, "Hora     %02d:%02d:%02d", bcd(d[2] & 0x3F), bcd(d[1]), bcd(d[0] & 0x7F));
      snprintf(lines[1], 26, "Fecha    %02d/%02d/20%02d", bcd(d[4]), bcd(d[5] & 0x1F), bcd(d[6]));
      if (i2cRd(a, 0x11, d, 2)) snprintf(lines[2], 26, "Temp     %.2f C", (int8_t)d[0] + (d[1] >> 6) * 0.25f);
      return true;
    }
    case IK_MLX: {
      if (!i2cRd(a, 0x07, d, 3)) return false;
      float obj = ((d[1] << 8) | d[0]) * 0.02f - 273.15f;
      if (!i2cRd(a, 0x06, d, 3)) return false;
      float amb = ((d[1] << 8) | d[0]) * 0.02f - 273.15f;
      snprintf(lines[0], 26, "Objeto   %.2f C", obj);
      snprintf(lines[1], 26, "Ambiente %.2f C", amb);
      return true;
    }
    default:
      strcpy(lines[0], "Solo identificado");
      strcpy(lines[1], "(sin lector todavia)");
      return true;
  }
}

void i2cSensors() {
  static const char* const KEYS[] = {"UP/DN|elegir equipo", "ENTER|leer en vivo", "BACK|volver / salir",
                                     "Bus|SDA 8  SCL 9"};
  if (!modeIntro("SENSORES I2C", KEYS, 4, 1500, "Escaneando bus")) return;
  Wire.begin(8, 9, 100000);               // I2C de la placa: SDA 8, SCL 9
  uint8_t addrs[24];
  I2cKind kinds[24];
  const char* names[24];
  uint8_t n = 0;
  for (uint8_t a = 0x08; a < 0x78 && n < 24; a++) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) {
      addrs[n] = a;
      kinds[n] = i2cIdentify(a, &names[n]);
      Serial.printf("I2C 0x%02X: %s\n", a, names[n]);
      n++;
    }
  }
  if (!n) { Wire.end(); popup("Sin equipos I2C", "SDA 8 / SCL 9", 0); return; }

  static char labels[24][28];
  for (uint8_t i = 0; i < n; i++) snprintf(labels[i], 28, "%02X %s", addrs[i], names[i]);
  uint8_t sel = 0;
  while (true) {
    int r = pickMenu("SENSORES I2C", labels, n, sel);
    if (r < 0) break;
    sel = r;
    char lines[4][26];
    bool first = true, ok = false;
    uint32_t tRead = 0, nRead = 0, nFail = 0;
    while (true) {
      pollButtons();
      if (btn[B_BACK].evPress) break;
      if (millis() - tRead > 500) {
        tRead = millis();
        ok = i2cReadSensor(addrs[r], kinds[r], lines, first);
        first = false;
        if (ok) nRead++; else nFail++;
        char b[30];
        u8g2.clearBuffer();
        snprintf(b, sizeof b, "0x%02X %.16s", addrs[r], names[r]);
        drawStatusBar(b, false);
        u8g2.setFont(u8g2_font_6x10_tr);
        if (!ok) { u8g2.drawStr(1, 30, "Error de lectura"); first = true; }
        else for (uint8_t i = 0; i < 4; i++) if (lines[i][0]) u8g2.drawStr(1, 23 + i * 11, lines[i]);
        u8g2.setFont(u8g2_font_4x6_tr);
        snprintf(b, sizeof b, "%lu ok %lu err", (unsigned long)nRead, (unsigned long)nFail);
        u8g2.drawStr(127 - u8g2.getStrWidth(b), 63, b);
        u8g2.sendBuffer();
      }
      delay(5);
    }
  }
  Wire.end();
  needRedraw = true;
}

// ======================= Probador de GPIO =======================
// Modos (UP/DOWN): Entrada, Entrada pull-up, Entrada pull-down, Salida, Analogico.
// ENTER: en Salida alterna HIGH/LOW; en Entrada reinicia el contador de flancos.
void gpioTester() {
  int p = pickGpio("PROBAR GPIO", false);
  if (p < 0) return;
  static const char* const KEYS[] = {"UP/DN|cambiar modo", "ENTER|alternar / reiniciar", "BACK|salir",
                                     "Modos|ent/pull/sal/analog"};
  if (!modeIntro("PROBADOR GPIO", KEYS, 4, 1500, "Preparando pin")) return;
  const char* const MODES[5] = {"Entrada", "Entrada pull-up", "Entrada pull-down", "Salida", "Analogico"};
  uint8_t mode = 0;
  bool out = false, changed = true;
  constexpr uint8_t HN = 124;
  static int16_t hist[HN];                     // digital: 0/1; analogico: mV
  uint8_t hLen = 0;
  uint32_t edges = 0, tSample = 0, tDraw = 0, tRate = millis(), edgesRate = 0, rate = 0;
  int last = -1;
  bool adc = (p >= 1 && p <= 20);
  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress) break;
    if (btn[B_UP].evPress || btn[B_DOWN].evPress) {
      mode = (mode + (btn[B_UP].evPress ? 1 : 4)) % 5;
      if (mode == 4 && !adc) mode = btn[B_UP].evPress ? 0 : 3;   // sin ADC en este pin
      changed = true;
    }
    if (changed) {
      changed = false;
      hLen = 0; edges = 0; last = -1;
      switch (mode) {
        case 0: pinMode(p, INPUT); break;
        case 1: pinMode(p, INPUT_PULLUP); break;
        case 2: pinMode(p, INPUT_PULLDOWN); break;
        case 3: pinMode(p, OUTPUT); digitalWrite(p, out); break;
        case 4: pinMode(p, INPUT); analogSetPinAttenuation(p, ADC_11db); break;
      }
      tDraw = 0;
    }
    if (btn[B_ENTER].evPress) {
      if (mode == 3) { out = !out; digitalWrite(p, out); }
      else { edges = 0; hLen = 0; }
      tDraw = 0;
    }
    // muestreo: digital cada 5 ms (flancos por sondeo), analogico cada 50 ms
    uint32_t iv = (mode == 4) ? 50 : 5;
    if (millis() - tSample >= iv) {
      tSample = millis();
      int16_t v = (mode == 4) ? (int16_t)analogReadMilliVolts(p) : (int16_t)digitalRead(p);
      if (mode != 4) { if (last >= 0 && v != last) { edges++; edgesRate++; } last = v; }
      if (hLen < HN) hist[hLen++] = v;
      else { memmove(hist, hist + 1, (HN - 1) * sizeof(hist[0])); hist[HN - 1] = v; }
    }
    if (millis() - tRate >= 1000) { rate = edgesRate; edgesRate = 0; tRate = millis(); }
    if (tDraw == 0 || millis() - tDraw > 150) {
      tDraw = millis();
      char b[30];
      u8g2.clearBuffer();
      snprintf(b, sizeof b, "GPIO%u %s", p, MODES[mode]);
      drawStatusBar(b, false);
      int16_t cur = hLen ? hist[hLen - 1] : 0;
      u8g2.setFont(u8g2_font_helvB14_tr);
      if (mode == 4) snprintf(b, sizeof b, "%d mV", cur);
      else if (mode == 3) snprintf(b, sizeof b, "%s", out ? "HIGH" : "LOW");
      else snprintf(b, sizeof b, "%s", cur ? "HIGH" : "LOW");
      u8g2.drawStr(1, 31, b);
      u8g2.setFont(u8g2_font_5x7_tr);
      if (mode <= 2) {
        snprintf(b, sizeof b, "flancos %lu", (unsigned long)edges);   u8g2.drawStr(80, 21, b);
        snprintf(b, sizeof b, "~%lu/s", (unsigned long)rate);         u8g2.drawStr(80, 30, b);
      } else if (mode == 3) {
        u8g2.drawStr(78, 26, "ENTER cambia");
      } else {
        drawProgress(78, 22, 49, 8, (uint8_t)constrain(cur * 100 / 3100, 0, 100));
      }
      if (gpioRole(p)) { snprintf(b, sizeof b, "(%s)", gpioRole(p)); u8g2.drawStr(1, 39, b); }
      // forma de onda / grafico
      const int top = 42, bot = 62;
      u8g2.drawFrame(1, top - 1, 126, bot - top + 3);
      for (uint8_t i = 0; i < hLen; i++) {
        int x = 2 + i;
        int y = (mode == 4) ? bot - constrain((int)hist[i], 0, 3300) * (bot - top) / 3300
                            : (hist[i] ? top + 1 : bot);
        if (i && mode != 4 && hist[i] != hist[i - 1]) u8g2.drawVLine(x, top + 1, bot - top);   // flanco
        u8g2.drawPixel(x, y);
      }
      u8g2.sendBuffer();
    }
    delay(1);
  }
  gpioRelease(p);
  needRedraw = true;
}

// ======================= Generador PWM =======================
int     pwmPin = -1;                           // pin con PWM activo (puede quedar encendido al salir)
uint32_t pwmFreq = 1000;
uint8_t  pwmDuty = 50;

uint8_t pwmBits(uint32_t f) {                  // mayor resolucion que permite el reloj de 80 MHz
  uint8_t b = 14;
  while (b > 1 && (uint64_t)f << b > 80000000ULL) b--;
  return b;
}

bool pwmApply(uint8_t p, bool reattach) {
  uint8_t bits = pwmBits(pwmFreq);
  if (reattach) {
    ledcDetach(p);
    if (!ledcAttach(p, pwmFreq, bits)) return false;
  } else if (!ledcChangeFrequency(p, pwmFreq, bits)) return false;
  return ledcWrite(p, (uint32_t)(((1UL << bits) - 1) * pwmDuty / 100));
}

// Siguiente valor en la serie 1-2-5 (dir +1 / -1)
uint32_t step125(uint32_t f, int dir) {
  static const uint32_t S[] = {1, 2, 5};
  uint32_t dec = 1;
  while (dec * 10 <= f) dec *= 10;
  uint8_t i = 0;
  while (i < 2 && S[i + 1] * dec <= f) i++;
  if (dir > 0) { if (S[i] * dec > f) return S[i] * dec; return i < 2 ? S[i + 1] * dec : dec * 10; }
  if (S[i] * dec < f) return S[i] * dec;
  return i > 0 ? S[i - 1] * dec : (dec > 1 ? dec / 2 : 1);
}

String fmtHz(double f) {
  char b[16];
  if (f >= 1e6) snprintf(b, sizeof b, "%.3f MHz", f / 1e6);
  else if (f >= 1e3) snprintf(b, sizeof b, "%.3f kHz", f / 1e3);
  else snprintf(b, sizeof b, "%.1f Hz", f);
  return b;
}

void pwmGenerator() {
  int p = pickGpio("PIN DEL PWM", false);
  if (p < 0) return;
  static const char* const KEYS[] = {"ENTER|cambiar campo", "UP/DN|ajustar valor", "BACK|salir (dejar on?)",
                                     "Campos|frec/fino/duty/on"};
  if (!modeIntro("GENERADOR PWM", KEYS, 4, 1500, "Preparando LEDC")) return;
  if (pwmPin >= 0 && pwmPin != p) { ledcDetach(pwmPin); pinMode(pwmPin, INPUT); }
  bool on = true;
  if (!pwmApply(p, true)) { popup("LEDC fallo", "", 0); return; }
  pwmPin = p;
  uint8_t field = 0;                           // 0 frecuencia 1-2-5, 1 ajuste fino, 2 duty, 3 salida
  const char* const FN[4] = {"Frecuencia", "Ajuste fino", "Ciclo util", "Salida"};
  uint32_t tDraw = 0;
  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress) break;
    if (btn[B_ENTER].evPress) { field = (field + 1) % 4; tDraw = 0; }
    int dir = btn[B_UP].evStep ? 1 : btn[B_DOWN].evStep ? -1 : 0;
    if (dir) {
      bool re = false;
      switch (field) {
        case 0: pwmFreq = constrain(step125(pwmFreq, dir), 1UL, 10000000UL); break;
        case 1: { uint32_t st = max<uint32_t>(1, pwmFreq / 100); pwmFreq = constrain((int64_t)pwmFreq + dir * (int64_t)st, 1LL, 10000000LL); break; }
        case 2: pwmDuty = constrain((int)pwmDuty + dir * ((millis() - btn[dir > 0 ? B_UP : B_DOWN].tDown > 1500) ? 5 : 1), 0, 100); break;
        case 3: on = !on; re = true; break;
      }
      if (on) { if (!pwmApply(p, re || field == 3)) Serial.println("PWM: frecuencia no soportada"); }
      else { ledcDetach(p); pinMode(p, OUTPUT); digitalWrite(p, LOW); }
      tDraw = 0;
    }
    if (tDraw == 0 || millis() - tDraw > 300) {
      tDraw = millis();
      char b[30];
      uint32_t real = on ? ledcReadFreq(p) : 0;
      u8g2.clearBuffer();
      snprintf(b, sizeof b, "PWM GPIO%u %s", p, on ? "ON" : "OFF");
      drawStatusBar(b, false);
      u8g2.setFont(u8g2_font_helvB12_tr);
      u8g2.drawStr(1, 29, fmtHz(pwmFreq).c_str());
      u8g2.setFont(u8g2_font_5x7_tr);
      snprintf(b, sizeof b, "Duty %u%%  %u bits", pwmDuty, pwmBits(pwmFreq));
      u8g2.drawStr(1, 38, b);
      if (on && real && real != pwmFreq) { snprintf(b, sizeof b, "real %s", fmtHz(real).c_str()); u8g2.drawStr(64, 38, b); }
      // forma de onda: 3 periodos
      const int top = 42, bot = 53;
      int per = 40, hi = per * pwmDuty / 100;
      for (int k = 0; k < 3; k++) {
        int x0 = 4 + k * per;
        if (!on) { u8g2.drawHLine(x0, bot, per); continue; }
        if (hi > 0) { u8g2.drawVLine(x0, top, bot - top + 1); u8g2.drawHLine(x0, top, hi); }
        if (hi < per) { if (hi > 0) u8g2.drawVLine(x0 + hi, top, bot - top + 1); u8g2.drawHLine(x0 + hi, bot, per - hi); }
      }
      // campo que se esta editando
      snprintf(b, sizeof b, "> %s", FN[field]);
      u8g2.drawBox(0, 56, 128, 8);
      u8g2.setDrawColor(0);
      u8g2.drawStr(2, 63, b);
      u8g2.setDrawColor(1);
      u8g2.sendBuffer();
    }
    delay(5);
  }
  if (on && confirm("Dejar PWM activo?", "para medir con otro pin")) {
    Serial.printf("PWM sigue activo en GPIO%u: %lu Hz %u%%\n", p, (unsigned long)pwmFreq, pwmDuty);
  } else {
    ledcDetach(p);
    pwmPin = -1;
    gpioRelease(p);
  }
  needRedraw = true;
}

// ======================= Frecuencimetro =======================
void freqMeter() {
  int p = pickGpio("PIN A MEDIR", false);
  if (p < 0) return;
  if (p == pwmPin) { popup("Ese pin tiene PWM", "usa otro + cable", 0); return; }
  static const char* const KEYS[] = {"UP/DN|ventana 0.1/1/10 s", "ENTER|reiniciar grafico", "BACK|salir",
                                     "Prueba|PWM en otro pin"};
  if (!modeIntro("FRECUENCIMETRO", KEYS, 4, 1500, "Preparando contador")) return;
  if (!freqBegin(p, true)) { popup("PCNT fallo", "", 0); return; }
  const uint32_t GATE[3] = {100, 1000, 10000};
  uint8_t g = 1;
  int64_t c0 = freqCount();
  int64_t tStart = esp_timer_get_time();
  double f = -1;
  constexpr uint8_t HN = 124;
  static float hist[HN];
  uint8_t hLen = 0;
  uint32_t tDraw = 0;
  while (true) {
    pollButtons();
    if (btn[B_BACK].evPress) break;
    if (btn[B_UP].evPress || btn[B_DOWN].evPress) {
      g = (g + (btn[B_UP].evPress ? 1 : 2)) % 3;
      c0 = freqCount(); tStart = esp_timer_get_time(); tDraw = 0;
    }
    if (btn[B_ENTER].evPress) { hLen = 0; tDraw = 0; }
    int64_t now = esp_timer_get_time();
    if (now - tStart >= (int64_t)GATE[g] * 1000) {
      int64_t c1 = freqCount();
      f = (double)(c1 - c0) * 1e6 / (double)(now - tStart);
      c0 = c1; tStart = now;
      if (hLen < HN) hist[hLen++] = f;
      else { memmove(hist, hist + 1, (HN - 1) * sizeof(hist[0])); hist[HN - 1] = f; }
      Serial.printf("Frecuencia GPIO%u: %.3f Hz\n", p, f);
      tDraw = 0;
    }
    if (tDraw == 0 || millis() - tDraw > 300) {
      tDraw = millis();
      char b[30];
      u8g2.clearBuffer();
      snprintf(b, sizeof b, "FRECUENCIA GPIO%u", p);
      drawStatusBar(b, false);
      // progreso de la ventana
      int64_t el = esp_timer_get_time() - tStart;
      int w = (int)(el * 126 / ((int64_t)GATE[g] * 1000));
      u8g2.drawHLine(1, 13, constrain(w, 0, 126));
      u8g2.setFont(u8g2_font_helvB14_tr);
      u8g2.drawStr(1, 33, f < 0 ? "midiendo" : fmtHz(f).c_str());
      u8g2.setFont(u8g2_font_5x7_tr);
      if (f > 0) {
        double per = 1.0 / f;
        if (per >= 1) snprintf(b, sizeof b, "T %.3f s", per);
        else if (per >= 1e-3) snprintf(b, sizeof b, "T %.3f ms", per * 1e3);
        else snprintf(b, sizeof b, "T %.3f us", per * 1e6);
        u8g2.drawStr(1, 42, b);
      }
      snprintf(b, sizeof b, "ventana %s", g == 0 ? "0.1s" : g == 1 ? "1s" : "10s");
      u8g2.drawStr(127 - u8g2.getStrWidth(b), 42, b);
      float mx = 1;
      for (uint8_t i = 0; i < hLen; i++) if (hist[i] > mx) mx = hist[i];
      const int top = 45, bot = 63;
      for (int x = 2; x < 126; x += 3) u8g2.drawPixel(x, top);
      for (uint8_t i = 0; i < hLen; i++) {
        int h = (int)(hist[i] * (bot - top) / mx);
        if (h) u8g2.drawVLine(2 + i, bot - h, h);
      }
      u8g2.sendBuffer();
    }
    delay(5);
  }
  freqEnd();
  gpioRelease(p);
  needRedraw = true;
}

// ======================= Temporizadores de los switches =======================
String fmtDur(uint32_t s) {
  char b[16];
  if (s >= 3600) snprintf(b, sizeof b, "%luh%02lum", (unsigned long)(s / 3600), (unsigned long)(s / 60 % 60));
  else snprintf(b, sizeof b, "%lu:%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60));
  return b;
}

String swTimerLabel(uint8_t i) {
  const SwTimer &t = swTimers[i];
  char b[28];
  switch (t.mode) {
    case SWT_OFF_AFTER: snprintf(b, sizeof b, "OFF en %s", fmtDur(swTimerRemaining(i)).c_str()); break;
    case SWT_ON_FOR:    snprintf(b, sizeof b, "ON %s", fmtDur(swTimerRemaining(i)).c_str()); break;
    case SWT_CYCLE:     snprintf(b, sizeof b, "Ciclo %s", fmtDur(swTimerRemaining(i)).c_str()); break;
    case SWT_DAILY:     snprintf(b, sizeof b, "%02u:%02u-%02u:%02u", t.onMin / 60, t.onMin % 60, t.offMin / 60, t.offMin % 60); break;
    default:            strcpy(b, "-");
  }
  return b;
}

void swTimersMenu() {
  static char labels[4][28];
  uint8_t sel = 0;
  uint8_t n = min<uint8_t>(4, itemsCount());
  while (true) {
    for (uint8_t i = 0; i < n; i++)
      snprintf(labels[i], 28, "%-8.8s%s %s", items[i].name, items[i].on ? "*" : " ", swTimerLabel(i).c_str());
    int r = pickMenu("TEMPORIZADORES", labels, n, sel);
    if (r < 0) return;
    sel = r;
    static char acts[5][28] = {"Sin temporizador", "Apagar en...", "Encender por...", "Ciclo ON / OFF", "Horario diario"};
    int a = pickMenu(items[r].name, acts, 5, swTimers[r].mode);
    if (a < 0) continue;
    SwTimer t = {};
    t.mode = a;
    bool ok = true;
    switch (a) {
      case SWT_OFF_AFTER: t.a = 600; ok = timeAdjust("APAGAR EN", &t.a, 10, 24 * 3600); break;
      case SWT_ON_FOR:    t.a = 600; ok = timeAdjust("ENCENDER POR", &t.a, 10, 24 * 3600); break;
      case SWT_CYCLE:
        t.a = 60; t.b = 60;
        ok = timeAdjust("TIEMPO ENCENDIDO", &t.a, 10, 24 * 3600) && timeAdjust("TIEMPO APAGADO", &t.b, 10, 24 * 3600);
        break;
      case SWT_DAILY:
        if (!timeValid()) popup("Sin hora todavia", "Necesita NTP/WiFi", 0);
        t.onMin = swTimers[r].mode == SWT_DAILY ? swTimers[r].onMin : 8 * 60;
        t.offMin = swTimers[r].mode == SWT_DAILY ? swTimers[r].offMin : 20 * 60;
        ok = clockAdjust("ENCENDER A LAS", &t.onMin) && clockAdjust("APAGAR A LAS", &t.offMin);
        break;
    }
    if (!ok) continue;
    swTimerSet(r, t);
    Serial.printf("Temporizador %s: %s\n", items[r].name, swTimerLabel(r).c_str());
  }
}
