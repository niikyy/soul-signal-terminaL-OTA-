# bitacor en PlatformIO

Abre **`bitacor.code-workspace`** con VS Code (doble clic o *File > Open Workspace from File*).
Cada proyecto sale como una carpeta propia; la barra azul de PlatformIO (abajo) actua sobre
la carpeta del archivo que tengas abierto.

| Proyecto | Placa | Librerias |
|---|---|---|
| `os_s3/` | ESP32-S3 N16R8 (16 MB + PSRAM OPI), `partitions.csv` propia | U8g2 2.36.19, RF24 1.6.2, RadioLib 8.0.0 |
| `nrf24_range_test/` | misma placa que S3-OS | RF24 1.6.2 |
| `heltec_e22_echo/` | Heltec WiFi LoRa 32 V3 | RadioLib 8.0.0 |

Todos usan el core **ESP32 Arduino 3.3.11** (pioarduino `55.03.311`), el mismo que tenias en Arduino IDE.
Las librerias se descargan solas (`lib_deps`); no hace falta instalarlas a mano.

## Comandos (terminal en la carpeta del proyecto)

```
pio run                    # compilar
pio run -t upload          # compilar y subir
pio device monitor         # monitor serie (115200)
pio run -t erase           # borrar toda la flash (equivale a "Erase All Flash Before Sketch Upload")
```

## OTA de S3-OS

1. `pio run` en `os_s3/` -> el binario queda en `os_s3/.pio/build/os_s3/os_s3.bin`
2. `py make_manifest.py` dentro de `os_s3/` (lo encuentra solo y lee `OS_VERSION` de `src/os_s3.ino`)

Ojo: antes el archivo se llamaba `os_s3.ino.bin`; ahora es `os_s3.bin`, y la URL por defecto del manifest cambia igual.

## Archivos de S3-OS (`os_s3/src`)

| Archivo | Que tiene |
|---|---|
| `os_s3.h` | includes, tipos y declaraciones compartidas (lo usan todos) |
| `os_s3.ino` | nucleo: UI, menus, WiFi, OTA, nRF24, LoRa (chat y TX continuo), comandos de consola |
| `os_s3_ble.ino` | BLE: escaner, sensores, control multimedia (HID), consola, baliza |
| `os_s3_wifitools.ino` | WiFi: canales, medidor, monitor, diagnostico, dispositivos, puertos, ping, ESP-NOW |
| `os_s3_portal.ino` | portal web de configuracion, reloj y clima |
| `os_s3_tools.ino` | Fase 4: sensores I2C, GPIO, PWM, frecuencimetro, temporizadores |
| `os_s3_system.ino` | Fase 5/7: informe de errores, registro, energia, PIN, MQTT (pantalla), arranque dual |
| `ble_periph.cpp` | servidor BLE (Device Info + HID + consola UART) |
| `net_tools.cpp` | ARP, ping y ESP-NOW |
| `hw_tools.cpp` | frecuencimetro (PCNT) y tarea de temporizadores |
| `sys_log.cpp` | registro en LittleFS |
| `mqtt_client.cpp` | cliente MQTT (tarea propia) |

Arranque dual con Meshtastic: env `os_s3_dual` y la guia `LEEME_DUAL.md`.

## Notas

- El codigo sigue siendo `.ino` dentro de `src/`; PlatformIO genera los prototipos igual que Arduino IDE.
- `ota_hooks.cpp` va en `src/` junto al `.ino`.
