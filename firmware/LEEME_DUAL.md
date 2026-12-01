# Arranque dual S3-OS + Meshtastic (Fase 7)

La placa queda con **los dos firmwares instalados** y eliges cual arranca:

- **Al encender**, S3-OS muestra 3 s: `ENTER` (o no tocar nada) = S3-OS, `BACK` = Meshtastic.
- **Desde S3-OS**: Sistema > *Arrancar Meshtastic*.
- Si hay **PIN de bloqueo**, se pide antes (tambien para pasar a Meshtastic).

## Tabla de particiones (`os_s3/partitions_dual.csv`)

| Particion | Tamano | Para que |
|---|---|---|
| app0 / app1 | 3.5 MB c/u | S3-OS (A/B: el OTA escribe en el que no esta corriendo, **nunca** en `mesh`) |
| mesh | 3.5 MB | App de Meshtastic |
| spiffs | 3 MB | LittleFS de Meshtastic |
| s3data | 2.4 MB | LittleFS de S3-OS (registro) |
| nvs | 20 KB | compartida (cada firmware usa sus propios nombres) |

## Pasos (la primera vez)

> **Cambiar de tabla borra la flash entera**: se pierden las redes WiFi, la config, el PIN y los
> horarios. Despues los vuelves a cargar rapido desde el **Portal web**.

1. Cierra el monitor serie (libera el puerto).
2. Borra la flash y sube S3-OS con la tabla dual:
   ```
   pio run -d os_s3 -e os_s3_dual -t erase
   pio run -d os_s3 -e os_s3_dual -t upload
   ```
3. Saca la app de tu `.factory.bin` de Meshtastic y grabala en la particion `mesh`
   (cambia `COM5` por tu puerto):
   ```
   %USERPROFILE%\.platformio\penv\Scripts\python.exe os_s3\tools\extract_app.py C:\ruta\a\firmware-xxx.factory.bin --flash COM5
   ```
   Tambien se puede instalar desde el **Portal web** (seccion Meshtastic) con la URL de un
   `-app.bin` ya extraido.
4. Reinicia: aparece el selector de arranque.

## Volver de Meshtastic a S3-OS

El firmware de Meshtastic no sabe que existe S3-OS, asi que hay dos formas:

- **Con el parche (recomendado)**: copia `meshtastic_patch/s3os_return.cpp` a la carpeta de tu
  variante de Meshtastic y recompilalo. Queda asi:
  - **BACK apretado al encender** -> vuelve a S3-OS.
  - **3 reinicios por error seguidos** en Meshtastic -> vuelve solo a S3-OS (anti-bootloop).
- **Sin parche**: por USB, borra la seleccion de arranque (arranca `app0`):
  ```
  %USERPROFILE%\.platformio\penv\Scripts\python.exe -m esptool --chip esp32s3 --port COM5 erase_region 0xE000 0x2000
  ```

## Cuidado

- **No uses la actualizacion OTA desde la app de Meshtastic**: escribiria en la particion
  "siguiente", que puede ser la de S3-OS. Para actualizar Meshtastic repite el paso 3 con el
  `.bin` nuevo.
- El OTA de S3-OS (`make_manifest.py`) ahora exige que el `.bin` quepa en 3.5 MB (sirve para las
  dos tablas). Hoy pesa ~1.7 MB.
- Para volver a la tabla normal (solo S3-OS): `pio run -d os_s3 -t erase` y `pio run -d os_s3 -t upload`.
