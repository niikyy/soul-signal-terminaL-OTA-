#!/usr/bin/env python3
"""
extract_app.py - saca la imagen de la APP de un .factory.bin de Meshtastic (o valida un .bin de app)
y opcionalmente la graba en la particion "mesh" del arranque dual de S3-OS.

Un .factory.bin trae bootloader (0x0) + tabla de particiones (0x8000) + app (0x10000). Para el
arranque dual solo sirve la APP: la tabla y el bootloader son los de S3-OS.

Uso:
  py extract_app.py firmware-niky-s3-2.8.3.factory.bin              -> crea ...-app.bin
  py extract_app.py firmware.factory.bin --flash COM5               -> ademas la graba en 0x710000

Graba con el esptool que trae PlatformIO (ejecuta este script con el python de PlatformIO:
  %USERPROFILE%\\.platformio\\penv\\Scripts\\python.exe extract_app.py ...).
"""
import argparse, os, struct, subprocess, sys

MESH_OFFSET = 0x710000      # particion "mesh" en partitions_dual.csv
MESH_SIZE   = 0x380000
APP_DESC_MAGIC = 0xABCD5432


def image_length(data, start):
    """Largo exacto de una imagen ESP32 que empieza en 'start' (incluye checksum y hash SHA-256)."""
    if data[start] != 0xE9:
        raise ValueError("no hay una imagen ESP32 (magia 0xE9) en 0x%X" % start)
    nseg = data[start + 1]
    hash_appended = data[start + 23] == 1
    off = start + 24
    for _ in range(nseg):
        _addr, length = struct.unpack_from("<II", data, off)
        off += 8 + length
    off += 1                                   # byte de checksum
    off = (off - start + 15) // 16 * 16 + start  # relleno a 16 bytes
    if hash_appended:
        off += 32
    return off - start


def is_app(data, start):
    return len(data) > start + 0x24 and struct.unpack_from("<I", data, start + 0x20)[0] == APP_DESC_MAGIC


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("bin", help=".factory.bin o .bin de app de Meshtastic")
    ap.add_argument("--out", help="archivo de salida (por defecto <nombre>-app.bin)")
    ap.add_argument("--flash", metavar="PUERTO", help="grabar en la particion mesh (ej. COM5)")
    a = ap.parse_args()

    data = open(a.bin, "rb").read()
    if is_app(data, 0):
        start = 0
        print("Es una imagen de app.")
    elif len(data) > 0x10024 and is_app(data, 0x10000):
        start = 0x10000
        print("Es un .factory.bin: se extrae la app de 0x10000.")
    else:
        sys.exit("ERROR: no encuentro una imagen de app (ni en 0x0 ni en 0x10000)")

    n = image_length(data, start)
    app = data[start:start + n]
    ver = app[0x30:0x50].split(b"\0")[0].decode(errors="replace")    # esp_app_desc_t.version
    name = app[0x50:0x70].split(b"\0")[0].decode(errors="replace")   # esp_app_desc_t.project_name
    print("App: proyecto '%s', version '%s', %d bytes (%.2f MB)" % (name, ver, n, n / 1048576))
    if n > MESH_SIZE:
        sys.exit("ERROR: no cabe en la particion mesh (%d > %d bytes)" % (n, MESH_SIZE))

    out = a.out or os.path.splitext(a.bin)[0].replace(".factory", "") + "-app.bin"
    open(out, "wb").write(app)
    print("-> %s" % out)

    if a.flash:
        cmd = [sys.executable, "-m", "esptool", "--chip", "esp32s3", "--port", a.flash, "--baud", "921600",
               "write_flash", hex(MESH_OFFSET), out]
        print(" ".join(cmd))
        sys.exit(subprocess.call(cmd))


if __name__ == "__main__":
    main()
