// ======================================================================
//  s3os_return.cpp - parche para la variante de Meshtastic de tu placa (arranque dual con S3-OS)
// ======================================================================
// Copia este archivo a la carpeta de tu variante de Meshtastic (la de "niky-s3", junto a su
// variant.h) y recompila Meshtastic con PlatformIO. Hace dos cosas al encender Meshtastic:
//
//   1. Si BACK (GPIO21) esta apretado, vuelve a S3-OS.
//   2. Anti-bootloop: si Meshtastic se reinicia por error (panic / watchdog / brownout) 3 veces
//      seguidas, vuelve solo a S3-OS.
//
// S3-OS guarda en NVS ("dual" / "s3slot") en que particion esta (app0 o app1); este codigo lo lee
// para saber a donde volver. Si no lo encuentra, usa app0.
//
// Meshtastic llama a earlyInitVariant() al principio de setup(). Si tu variante ya define esa
// funcion, mueve el contenido de s3osCheckReturn() dentro de la tuya en vez de duplicarla.
// (Revisa el nombre exacto del gancho en src/main.cpp de tu version de Meshtastic.)

#include <Arduino.h>
#include <Preferences.h>
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"

static constexpr uint8_t  S3OS_BTN_BACK = 21;          // boton BACK de la placa (activo en LOW)
static constexpr uint32_t S3OS_MAGIC    = 0x53334F53;  // "S3OS"
RTC_NOINIT_ATTR static uint32_t s3osMagic;
RTC_NOINIT_ATTR static uint32_t s3osCrashes;

static void s3osBootBack(const char* why) {
  Preferences p;
  p.begin("dual", true);
  String lbl = p.getString("s3slot", "app0");
  p.end();
  const esp_partition_t* s3 = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, lbl.c_str());
  esp_app_desc_t d;
  if (!s3 || esp_ota_get_partition_description(s3, &d) != ESP_OK) return;   // no hay S3-OS valido: seguir en Meshtastic
  Serial.printf("[s3os] volviendo a S3-OS (%s): %s\n", lbl.c_str(), why);
  s3osCrashes = 0;
  if (esp_ota_set_boot_partition(s3) == ESP_OK) { delay(100); esp_restart(); }
}

void s3osCheckReturn() {
  // contador de reinicios por error en memoria RTC (sobrevive al reinicio, no al corte de energia)
  esp_reset_reason_t r = esp_reset_reason();
  if (s3osMagic != S3OS_MAGIC) { s3osMagic = S3OS_MAGIC; s3osCrashes = 0; }
  bool crash = r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT || r == ESP_RST_BROWNOUT;
  s3osCrashes = crash ? s3osCrashes + 1 : 0;
  if (s3osCrashes >= 3) s3osBootBack("3 reinicios por error seguidos");

  pinMode(S3OS_BTN_BACK, INPUT_PULLUP);
  delay(20);
  if (digitalRead(S3OS_BTN_BACK) == LOW) s3osBootBack("BACK apretado al encender");
}

void earlyInitVariant() {
  s3osCheckReturn();
}
