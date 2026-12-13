#!/usr/bin/env bash
# package_src.sh — Create the source-drop package (copy-paste install)
# Package name: OpenLibCLI-<version>-src
# Output: install/OpenLibCLI-<version>-src/{cli/, libs/, LICENSE, README.md, version}
#   libs/opentelnet/          OpenTelnet's protocol (src/) and LICENSE, for Telnet
#   libs/cli_transport_telnet OpenLibCLI's Telnet transport over it

set -euo pipefail
cd "$(dirname "$0")/../.."

if [ ! -f version ]; then
  echo "Error: version file not found"
  exit 1
fi
if [ ! -f libs/opentelnet/src/otelnet_core.c ]; then
  echo "Error: OpenTelnet (the git submodule libs/opentelnet) is missing: run git submodule update --init"
  exit 1
fi

VERSION=$(tr -d '[:space:]' < version)
PKG_NAME="OpenLibCLI-$VERSION-src"
INSTALL_DIR="install/$PKG_NAME"
rm -rf "$INSTALL_DIR"
mkdir -p "$INSTALL_DIR"

cp -r cli "$INSTALL_DIR/"
mkdir -p "$INSTALL_DIR/libs/opentelnet" "$INSTALL_DIR/libs/cli_transport_telnet"
cp -r libs/opentelnet/src "$INSTALL_DIR/libs/opentelnet/"
cp libs/opentelnet/LICENSE "$INSTALL_DIR/libs/opentelnet/"
cp libs/cli_transport_telnet/cli_transport_telnet.c libs/cli_transport_telnet/cli_transport_telnet.h \
  "$INSTALL_DIR/libs/cli_transport_telnet/"
cp LICENSE README.md version "$INSTALL_DIR/"

echo "Source package ready at $(pwd)/$INSTALL_DIR"
