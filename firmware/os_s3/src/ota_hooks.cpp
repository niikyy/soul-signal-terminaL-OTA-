// Parte de S3-OS (va junto a os_s3.ino). Esta separado para que el IDE no lo confunda con prototipos.
#include <Arduino.h>
#include "sdkconfig.h"

// TLS necesita mas pila que los 8 KB por defecto de la tarea loop()
#ifdef SET_LOOP_TASK_STACK_SIZE
SET_LOOP_TASK_STACK_SIZE(16 * 1024);
#endif

// Con rollback activo el core valida la imagen solo al arrancar. Devolver true lo deja para mas tarde:
// os_s3.ino la valida (otaValidateTick) cuando lleva 15 s funcionando bien.
#ifdef CONFIG_APP_ROLLBACK_ENABLE
extern "C" bool verifyRollbackLater() { return true; }
#endif
