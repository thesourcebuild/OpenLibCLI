#!/usr/bin/env pwsh
# package_src.ps1 — Create the source-drop package (copy-paste install)
# Package name: OpenLibCLI-<version>-src
# Output: install/OpenLibCLI-<version>-src/{cli/ (the library source tree), libs/, LICENSE, README.md, version}
#   libs/opentelnet/          OpenTelnet's protocol (src/) and LICENSE, for Telnet
#   libs/cli_transport_telnet OpenLibCLI's Telnet transport over it

# Any failed step (e.g. a Copy-Item) must end the script with an error, not be skipped.
$ErrorActionPreference = 'Stop'

pushd $PSScriptRoot/../..

try {
    if (-not (Test-Path "libs/opentelnet/src/otelnet_core.c")) {
        throw "OpenTelnet (the git submodule libs/opentelnet) is missing: run git submodule update --init"
    }
    $VERSION = (Get-Content ./version).Trim()
    $PKG_NAME = "OpenLibCLI-$VERSION-src"
    $INSTALL_DIR = "install/$PKG_NAME"
    if (Test-Path $INSTALL_DIR) { Remove-Item -Path $INSTALL_DIR -Recurse -Force }
    New-Item -ItemType Directory -Path $INSTALL_DIR -Force | Out-Null

    # Copy the entire cli directory recursively (including subfolders like 'config')
    Copy-Item -Path "cli" -Destination "$INSTALL_DIR" -Recurse -Force

    # Telnet: OpenTelnet's protocol and LICENSE, and OpenLibCLI's transport over it
    New-Item -ItemType Directory -Path "$INSTALL_DIR/libs/opentelnet", "$INSTALL_DIR/libs/cli_transport_telnet" -Force | Out-Null
    Copy-Item -Path "libs/opentelnet/src" -Destination "$INSTALL_DIR/libs/opentelnet" -Recurse -Force
    Copy-Item -Path "libs/opentelnet/LICENSE" -Destination "$INSTALL_DIR/libs/opentelnet/"
    Copy-Item -Path "libs/cli_transport_telnet/cli_transport_telnet.c", "libs/cli_transport_telnet/cli_transport_telnet.h" `
        -Destination "$INSTALL_DIR/libs/cli_transport_telnet/"

    Copy-Item LICENSE           $INSTALL_DIR
    Copy-Item README.md         $INSTALL_DIR
    Copy-Item version           $INSTALL_DIR

    Write-Host "Source package ready at $PWD/$INSTALL_DIR"
    popd
    exit 0
} catch {
    Write-Host "Error: $_"
    popd
    exit 1
}
