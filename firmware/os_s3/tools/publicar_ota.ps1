# ======================================================================
#  publicar_ota.ps1 - publica una version de S3-OS en tu repo de GitHub para el OTA
# ======================================================================
# Repo: https://github.com/niikyy/soul-signal-terminaL-OTA-  (rama main)
# El equipo lee manifest.json desde raw.githubusercontent.com y de ahi baja os_s3.bin.
#
# Uso (desde la carpeta os_s3):
#   powershell -ExecutionPolicy Bypass -File tools\publicar_ota.ps1 -Notas "lo nuevo de esta version"
#   agrega -SinPush para dejar el commit hecho pero sin subirlo (para revisarlo antes)
#
# Que hace:
#   1. compila S3-OS (pio run -e os_s3)
#   2. clona/actualiza el repo en bitacor\ota_repo
#   3. copia os_s3.bin y genera manifest.json (version, URL, SHA-256, tamano) con make_manifest.py
#   4. commit "vX.Y.Z - fecha" y push (Git te pide iniciar sesion en GitHub la primera vez)
param(
  [string]$Notas = "",
  [switch]$SinPush
)
$ErrorActionPreference = "Stop"
$here   = Split-Path -Parent $PSScriptRoot                 # carpeta os_s3
$repo   = Join-Path (Split-Path -Parent $here) "ota_repo"  # bitacor\ota_repo
$url    = "https://github.com/niikyy/soul-signal-terminaL-OTA-.git"
$git    = "C:\Program Files\Git\cmd\git.exe"
$pio    = Join-Path $env:USERPROFILE ".platformio\penv\Scripts\pio.exe"
$py     = Join-Path $env:USERPROFILE ".platformio\penv\Scripts\python.exe"

if (-not (& $git config user.name)) {
  Write-Host "Falta configurar tu nombre en git (una sola vez):" -ForegroundColor Yellow
  Write-Host '  git config --global user.name "tu nombre"'
  Write-Host '  git config --global user.email "tu-correo-de-github"'
  exit 1
}

Write-Host "1/4 Compilando S3-OS..." -ForegroundColor Cyan
& $pio run -d $here -e os_s3
if ($LASTEXITCODE -ne 0) { throw "La compilacion fallo" }
$bin = Join-Path $here ".pio\build\os_s3\os_s3.bin"

Write-Host "2/4 Repo de GitHub..." -ForegroundColor Cyan
if (Test-Path (Join-Path $repo ".git")) { & $git -C $repo pull --ff-only }
else { & $git clone $url $repo }
if ($LASTEXITCODE -ne 0) { throw "No se pudo clonar/actualizar el repo" }

Write-Host "3/4 Copiando el .bin y generando manifest.json..." -ForegroundColor Cyan
Copy-Item $bin (Join-Path $repo "os_s3.bin") -Force
$mm = @("-I", (Join-Path $here "make_manifest.py"), (Join-Path $repo "os_s3.bin"), "--out", (Join-Path $repo "manifest.json"))
if ($Notas) { $mm += @("--notes", $Notas) }
& $py @mm
if ($LASTEXITCODE -ne 0) { throw "make_manifest.py fallo" }
$ver = (Get-Content (Join-Path $repo "manifest.json") -Raw | ConvertFrom-Json).version

Write-Host "4/4 Commit v$ver..." -ForegroundColor Cyan
& $git -C $repo add os_s3.bin manifest.json
& $git -C $repo commit -m "v$ver - $(Get-Date -Format yyyy-MM-dd)$(if ($Notas) { " - $Notas" })"
if ($SinPush) { Write-Host "Commit listo en $repo (sin subir). Para subirlo: git -C `"$repo`" push" -ForegroundColor Yellow; exit 0 }
& $git -C $repo push
if ($LASTEXITCODE -ne 0) { throw "El push fallo (revisa que hayas iniciado sesion en GitHub)" }
Write-Host "Publicado v$ver. En el equipo: Sistema > Actualizar > Buscar update." -ForegroundColor Green
