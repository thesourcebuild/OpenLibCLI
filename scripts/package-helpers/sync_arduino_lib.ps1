#!/usr/bin/env pwsh
# sync_arduino_lib.ps1 — Bring the Arduino library's copies up to date, install the library
# into the Arduino IDE, and check the result (sync_arduino_lib.py does the work).
#
# Usage:
#   ./scripts/package-helpers/sync_arduino_lib.ps1                    # the IDE's own folder
#   ./scripts/package-helpers/sync_arduino_lib.ps1 -InstallTo D:\Arduino\libraries
#
# -InstallTo is the Arduino IDE's libraries folder. By default it is
# <Documents>\Arduino\libraries, where Documents is the folder Windows reports (also when
# OneDrive has moved it). Run it before committing a change to cli/, the version file, or
# the WiFi connection manager.

param(
    [string]$InstallTo = ""
)

$ErrorActionPreference = 'Stop'

$python = Get-Command python -ErrorAction SilentlyContinue
if ($null -eq $python) {
    Write-Host "Error: python is not on PATH (it runs scripts/gen_version_header.py and the check)"
    exit 1
}

if ($InstallTo -eq "") {
    $InstallTo = Join-Path ([Environment]::GetFolderPath('MyDocuments')) "Arduino\libraries"
}

& $python.Source (Join-Path $PSScriptRoot "sync_arduino_lib.py") --install-to $InstallTo
exit $LASTEXITCODE
