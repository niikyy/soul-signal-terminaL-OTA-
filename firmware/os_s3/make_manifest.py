#!/usr/bin/env python3
"""
Genera el manifest.json que lee el S3-OS (Red > Actualizar OTA).

Uso simple (deja este script junto a os_s3.ino; lee la version del .ino y busca el .bin solo):
  py make_manifest.py --notes "Texto corto"
Uso completo:
  py make_manifest.py [os_s3.ino.bin] [--version 0.2.1] [--url https://...] [--notes "..."] [--out manifest.json]

El .bin sale de Arduino IDE: Sketch > Export Compiled Binary (usa el archivo SIN ".merged" ni "bootloader").
Sube el .bin y el manifest.json al mismo servidor HTTPS y pon la URL del manifest.json en el equipo.
"""
import argparse, hashlib, json, os, re, struct, sys

# Tu repositorio de GitHub (rama main). Los archivos se sirven desde raw.githubusercontent.com
BASE_URL = "https://raw.githubusercontent.com/niikyy/soul-signal-terminaL-OTA-/main"
SLOT_SIZE = 0x380000          # slot mas chico de las dos tablas (partitions_dual.csv: 3.5 MB); sirve para ambas
CHIP_ESP32S3 = 9

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("bin", nargs="?", help="el .bin; si no lo das, usa el de build/ o el de esta carpeta")
    ap.add_argument("--version", help="a.b.c; si no lo das, se lee OS_VERSION del .ino")
    ap.add_argument("--url", help="URL del .bin; por defecto la de tu repo de GitHub (BASE_URL)")
    ap.add_argument("--notes", default="")
    ap.add_argument("--ino", default=os.path.join("src", "os_s3.ino"), help="se usa para leer/verificar OS_VERSION (por defecto src/os_s3.ino)")
    ap.add_argument("--out", default="manifest.json")
    a = ap.parse_args()

    here = os.path.dirname(os.path.abspath(__file__))
    ino = a.ino if os.path.isabs(a.ino) else os.path.join(here, a.ino)
    if not a.version:
        if not os.path.exists(ino):
            sys.exit("ERROR: no encuentro os_s3.ino para leer la version; usa --version")
        m0 = re.search(r'#define\s+OS_VERSION\s+"([^"]+)"', open(ino, encoding="utf-8").read())
        if not m0:
            sys.exit("ERROR: no encontre OS_VERSION en el .ino; usa --version")
        a.version = m0.group(1)
    if not a.bin:
        for c in (os.path.join(here, ".pio", "build", "os_s3", "os_s3.bin"),     # PlatformIO (pio run)
                  os.path.join(here, ".pio", "build", "os_s3_dual", "os_s3.bin"),  # arranque dual
                  os.path.join(here, "build", "esp32.esp32.esp32s3", "os_s3.ino.bin"),
                  os.path.join(here, "os_s3.ino.bin")):
            if os.path.exists(c):
                a.bin = c
                break
        else:
            sys.exit("ERROR: no encuentro el .bin (compila con 'pio run' -> .pio/build/os_s3/os_s3.bin) o indicalo como argumento")
    if not a.url:
        a.url = BASE_URL + "/" + os.path.basename(a.bin)
    if not re.fullmatch(r"\d+\.\d+\.\d+", a.version):
        sys.exit("ERROR: la version debe ser a.b.c (por ejemplo 0.2.1)")
    if not a.url.startswith(("https://", "http://")):
        sys.exit("ERROR: la URL debe empezar con https:// o http://")

    data = open(a.bin, "rb").read()
    if len(data) < 100000:
        sys.exit("ERROR: el .bin pesa menos de 100 KB; no parece un firmware completo")
    if len(data) > SLOT_SIZE:
        sys.exit(f"ERROR: el .bin ({len(data)} bytes) no cabe en el slot de {SLOT_SIZE} bytes")
    if data[0] != 0xE9:
        sys.exit("ERROR: no es una imagen de ESP32 (falta el byte magico 0xE9)")
    chip = struct.unpack_from("<H", data, 12)[0]
    if chip != CHIP_ESP32S3:
        sys.exit(f"ERROR: la imagen es para otro chip (id {chip}); se esperaba ESP32-S3 (9)")
    if struct.unpack_from("<I", data, 32)[0] != 0xABCD5432:
        sys.exit("ERROR: no es una imagen de aplicacion (puede ser el .merged.bin o el bootloader). "
                 "Usa el .bin normal de 'Export Compiled Binary'.")
    name = data[48:80].split(b"\0")[0].decode(errors="replace")
    when = (data[96:112].split(b"\0")[0] + b" " + data[80:96].split(b"\0")[0]).decode(errors="replace")

    if os.path.exists(ino):
        m = re.search(r'#define\s+OS_VERSION\s+"([^"]+)"', open(ino, encoding="utf-8").read())
        if m and m.group(1) != a.version:
            sys.exit(f"ERROR: el .ino dice OS_VERSION {m.group(1)} pero --version es {a.version}. "
                     "Si el equipo se instala con otra version interna, el OTA se repetiria en bucle.")

    manifest = {
        "version": a.version,
        "url": a.url,
        "sha256": hashlib.sha256(data).hexdigest(),
        "size": len(data),
        "notes": a.notes[:39],
    }
    with open(a.out, "w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=2)
        f.write("\n")
    print(f"Imagen: {name}, compilada {when}")
    print(json.dumps(manifest, indent=2))
    print(f"-> {os.path.abspath(a.out)}")

if __name__ == "__main__":
    main()
