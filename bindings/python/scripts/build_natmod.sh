#!/usr/bin/env bash
# Build the MicroPython native module (.mpy) on Linux / WSL.
#   scripts/build_natmod.sh <path_to_micropython> [armv6m | armv7m | armv7emsp | armv7emdp | arm-all]
# <path_to_micropython> is the MicroPython source of the release the board runs: that
# release's source package from micropython.org/download, extracted, or a git clone of it.
# It is only read.
set -euo pipefail

if [ $# -lt 1 ] || [ $# -gt 2 ]; then
    echo "Usage: $0 <path_to_micropython> [armv6m | armv7m | armv7emsp | armv7emdp | arm-all]" >&2
    echo "Example: $0 ~/micropython-1.29.0 arm-all" >&2
    exit 1
fi
if [ ! -f "$1/py/dynruntime.mk" ]; then
    echo "Error: could not find py/dynruntime.mk in $1" >&2
    exit 1
fi
# Absolute: the build runs in the natmod folder
MPY_DIR="$(cd "$1" && pwd)"
export MPY_DIR
ARCH="${2:-armv6m}"
SCRIPTS="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DIR="$SCRIPTS/../ports/micropython/natmod"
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
