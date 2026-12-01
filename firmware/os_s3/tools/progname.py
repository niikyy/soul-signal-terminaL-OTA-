# Renombra el binario de salida: .pio/build/os_s3/os_s3.bin (lo usa make_manifest.py para el OTA)
Import("env")
env.Replace(PROGNAME="os_s3")
