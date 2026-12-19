# Build and flash only the program (not the gallery pictures) over the USB cable.
# Usage (PowerShell, from the project folder):  .\tools\flash_app.ps1 [-Port COM3]
# Run a full "idf.py flash" once first, so the board boots from the first program slot.
param([string]$Port = "COM3")
. C:\Espressif\tools\Microsoft.v6.1.PowerShell_profile.ps1 *> $null
Set-Location (Split-Path $PSScriptRoot -Parent)
idf.py build
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
idf.py -p $Port app-flash
exit $LASTEXITCODE
