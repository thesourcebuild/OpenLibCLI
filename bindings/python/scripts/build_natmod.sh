#!/usr/bin/env bash
# Build the MicroPython native module (.mpy) on Linux / WSL.
#   scripts/build_natmod.sh [armv6m | armv7m | armv7emsp | armv7emdp | arm-all]
# MPY_DIR: the MicroPython source tree (default $HOME/micropython); only read.
set -euo pipefail

ARCH="${1:-armv6m}"
SCRIPTS="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DIR="$SCRIPTS/../ports/micropython/natmod"
MPY_DIR="${MPY_DIR:-$HOME/micropython}"
export MPY_DIR
# The MicroPython tree is only read: no Python bytecode caches are written into it.
export PYTHONDONTWRITEBYTECODE=1

# The natmod's C library, built once (scripts/build_picolibc_natmod.sh).
if [ ! -f "$DIR/picolibc/picolibc.specs" ]; then
    "$SCRIPTS/build_picolibc_natmod.sh"
fi

# MicroPython's natmod linker (tools/mpy_ld.py) needs pyelftools, and ar to read the .a
# libraries it links: kept in a venv of its own.
VENV="$DIR/.venv"
if [ ! -x "$VENV/bin/python" ]; then
    python3 -m venv "$VENV"
fi
"$VENV/bin/python" -m pip install --quiet --disable-pip-version-check 'pyelftools>=0.25' ar

cd "$DIR"

echo "=== Clean build openlibcli natmod (ARCH=$ARCH) ==="

if [ "$ARCH" = "arm-all" ]; then
    make PYTHON="$VENV/bin/python" arm-all
else
    make ARCH="$ARCH" clean
    make PYTHON="$VENV/bin/python" ARCH="$ARCH" "dist/openlibcli-$ARCH.mpy"
fi

echo "=== Done ==="
