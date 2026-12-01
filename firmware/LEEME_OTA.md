# S3-OS v0.2.0 - WiFi, NTP y OTA

## 1. Primera carga (por el puente UART, como siempre)
1. Carpeta `os_s3/` con `os_s3.ino` y `partitions.csv` juntos (el IDE usa el csv solo).
2. Herramientas: ESP32S3 Dev Module, Flash 16MB, PSRAM OPI, **Erase All Flash Before Sketch Upload = Enabled** (solo esta vez, deja limpio otadata).
3. Subir con el puente. Desde ahi la placa tiene 2 slots (app0 y app1) y se puede actualizar sola.
   Si prefieres el menu: Partition Scheme "Default 16MB with spiffs (6.25MB APP/3.43MB SPIFFS)" es la misma tabla.

## 2. WiFi y hora
- Red > Buscar redes: lista ordenada por senal (`*` = con clave). ENTER elige; si tiene clave sale el teclado.
- Al conectar se guarda la red (hasta 5). Red > Redes guardadas: conectar / cambiar clave / olvidar.
- Red > Red oculta: escribes el nombre a mano. Red > WiFi auto: reconecta sola a la guardada con mejor senal.
- Red > Zona horaria: Chile trae el cambio de hora de verano (1er sabado de septiembre y de abril, 24:00).
- La hora aparece en la barra de estado del menu principal (sin hora, muestra la temperatura).
- Por serie tambien: `wifi MiRed|MiClave` y `url https://.../manifest.json`.

## 3. Publicar una actualizacion
1. Sube `OS_VERSION` en el .ino (ej. "0.2.1") y en el IDE: Sketch > Export Compiled Binary.
2. `python3 make_manifest.py os_s3.ino.bin --version 0.2.1 --url https://TU-SERVIDOR/os_s3.ino.bin --ino os_s3.ino --notes "cambios"`
   (calcula SHA-256 y tamano, y revisa que sea imagen de aplicacion para ESP32-S3).
3. Sube el .bin y el manifest.json a un servidor HTTPS (por ejemplo un repo de GitHub: URL "raw").
4. En el equipo: Red > Servidor OTA (o por serie `url ...`) y luego Red > Actualizar OTA.
5. Pantalla OTA: version actual vs disponible, slot actual > slot destino, ENTER instala con barra de progreso.

Prueba rapida sin internet: en la carpeta con los dos archivos `python3 -m http.server 8000` y usa
`http://IP-DEL-PC:8000/manifest.json` (sin HTTPS; el SHA-256 igual se verifica).

## 4. Seguridad: que protege cada cosa
- SHA-256: detecta descargas corruptas o truncadas. Se calcula mientras se escribe y solo se confirma la imagen si coincide.
- HTTPS validado: protege contra un servidor falso. Pega el certificado RAIZ de tu servidor en `OTA_ROOT_CA` (arriba del .ino).
  Si queda vacio, HTTPS se usa **sin validar** (cifra, pero no autentica). Sin validar, quien intercepte la red podria cambiar manifest y .bin a la vez.
  Obtenerlo: `openssl s_client -showcerts -connect HOST:443 </dev/null` y copiar el ULTIMO certificado.
- Las claves WiFi quedan en texto plano en la NVS (no hay cifrado de flash activado).

## 5. Rollback
- Tras instalar, la nueva version queda "en prueba". A los 15 s corriendo sin reiniciarse y con memoria sana se valida.
- Si se reinicia o se cuelga antes: si el bootloader trae rollback activado vuelve solo; ademas la app cuenta arranques sin validar
  y al 4.o vuelve a la particion anterior. (Espera ~15 s despues de un OTA antes de apagar.)
- Red > Version previa: vuelve a mano al build del otro slot.
- En la pantalla OTA, `RB:ON` = el core compilo con rollback del bootloader; `RB:app` = solo el respaldo de la app.
