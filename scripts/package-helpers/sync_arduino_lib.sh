#!/usr/bin/env bash
# sync_arduino_lib.sh — Bring the Arduino library's copies up to date, install the library
# into the Arduino IDE, and check the result (sync_arduino_lib.py does the work).
#
# Usage:
#   ./scripts/package-helpers/sync_arduino_lib.sh                      # the IDE's own folder
#   ./scripts/package-helpers/sync_arduino_lib.sh --install-to ~/Arduino/libraries
#
# --install-to is the Arduino IDE's libraries folder. By default it is
# ~/Documents/Arduino/libraries on macOS and ~/Arduino/libraries elsewhere. Run it before
# committing a change to cli/, the version file, or the WiFi connection manager.

set -euo pipefail

INSTALL_TO=""
while [ $# -gt 0 ]; do
  case "$1" in
    --install-to)
      if [ $# -lt 2 ]; then
        echo "Error: --install-to needs a folder" >&2
        exit 2
      fi
      INSTALL_TO="$2"
      shift 2
      ;;
    *)
      echo "usage: $0 [--install-to <Arduino libraries folder>]" >&2
      exit 2
      ;;
  esac
done

if ! command -v python3 > /dev/null 2>&1; then
  echo "Error: python3 is not on PATH (it runs scripts/gen_version_header.py and the check)" >&2
  exit 1
fi

if [ -z "$INSTALL_TO" ]; then
  if [ "$(uname -s)" = "Darwin" ]; then
    INSTALL_TO="$HOME/Documents/Arduino/libraries"
  else
    INSTALL_TO="$HOME/Arduino/libraries"
  fi
fi

exec python3 "$(dirname "$0")/sync_arduino_lib.py" --install-to "$INSTALL_TO"
