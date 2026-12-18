# Baut (und flasht optional) die Überschlagmelder-Firmware.
#   .\build_melder.ps1                 nur bauen
#   .\build_melder.ps1 -Port COM14     bauen und flashen
# Erwartet ESP-IDF auf dem Commit aus firmware-targets.json (esp32).
param(
    [string]$Port = "",
    [string]$Idf = "$env:USERPROFILE\esp\esp-idf-sdr",
    [string]$Tools = "$env:USERPROFILE\.espressif-sdr"
)
$env:IDF_TOOLS_PATH = $Tools
. "$Idf\export.ps1" 2>&1 | Out-Null
if (-not (Get-Command idf.py -ErrorAction SilentlyContinue)) { throw "ESP-IDF-Umgebung nicht aktiv ($Idf)" }
Set-Location $PSScriptRoot
$build = "build-melder"
$idfArgs = @("-B", $build, "-D", "SDKCONFIG=$build/sdkconfig",
             "-D", "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.melder")
if (-not (Test-Path "$build/sdkconfig")) { idf.py @idfArgs set-target esp32 }
if ($Port) { idf.py @idfArgs -p $Port build flash } else { idf.py @idfArgs build }
