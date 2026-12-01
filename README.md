# soul-signal-terminaL-OTA-

**S3-OS**: sistema para una placa ESP32-S3 (N16R8) con OLED SSD1309, 4 botones, 2 radios nRF24L01,
un LoRa E22-900M30S (SX1262), WiFi y BLE.

## Que hay en este repo

| Ruta | Para que |
|---|---|
| `manifest.json` + `os_s3.bin` | **OTA**: el equipo lee `manifest.json` (version, URL, SHA-256, tamano) y descarga el `.bin`. No moverlos de la raiz. |
| `os_s3.ino.bin` | binario de versiones anteriores (0.3.x) |
| `firmware/` | **codigo fuente** (proyectos PlatformIO) |

## Codigo fuente (`firmware/`)

- `os_s3/` - el firmware S3-OS (PlatformIO, core ESP32 Arduino 3.3.11 / pioarduino 55.03.311)
- `heltec_e22_echo/` - companero de pruebas para un Heltec WiFi LoRa 32 V3 (eco LoRa, chat, nodo ESP-NOW)
- `meshtastic_patch/` - parche para volver de Meshtastic a S3-OS en el arranque dual
- `LEEME_PLATFORMIO.md` - como compilar, subir y mapa de archivos
- `LEEME_DUAL.md` - arranque dual S3-OS + Meshtastic
- `LEEME_OTA.md` - como funciona el OTA

Compilar y subir (desde `firmware/os_s3`):

```
pio run              # compilar
pio run -t upload    # subir por USB
pio device monitor   # monitor serie
```

Publicar una version nueva para el OTA: `firmware/os_s3/tools/publicar_ota.ps1`.
