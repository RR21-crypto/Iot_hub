# Build and flash the app plus otadata reset over the USB cable (preserves NVS, assets, and user partitions).
# Usage (PowerShell, from the project folder):  .\tools\flash_app.ps1 [-Port COM3]
# Writing ota_data_initial.bin ensures the board boots ota_0 even if it was previously running ota_1.
param([string]$Port = "COM3")
. C:\Espressif\tools\Microsoft.v6.1.PowerShell_profile.ps1 *> $null
Set-Location (Split-Path $PSScriptRoot -Parent)
idf.py build
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
idf.py -p $Port app-flash
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
idf.py -p $Port otadata-flash
exit $LASTEXITCODE
