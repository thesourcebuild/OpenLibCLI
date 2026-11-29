#!/usr/bin/env bash
# Build MicroPython's unix port with the openlibcli module (ports/micropython), to run the
# module and Telnet transport tests on Linux / WSL.
#   scripts/build_micropython_unix.sh <path_to_micropython>
# <path_to_micropython> is the MicroPython source: a release's source package from
# micropython.org/download, extracted, or a git clone with its submodules. It is only read:
# mpy-cross and the port are built in ports/micropython/build/linux/micropython-<version>
# (git-ignored), the port in unix/micropython. Needs gcc, make and python3.
set -euo pipefail

if [ $# -ne 1 ]; then
    echo "Usage: $0 <path_to_micropython>" >&2
    echo "Example: $0 ~/micropython-1.29.0" >&2
    exit 1
fi
MPY_DIR="$1"
if [ ! -d "$MPY_DIR/ports/unix" ]; then
    echo "Error: could not find ports/unix in $MPY_DIR" >&2
    exit 1
fi

SCRIPTS="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
. "$SCRIPTS/micropython_version.sh"
VERSION="$(micropython_version "$MPY_DIR")"
MOD_DIR="$(cd "$SCRIPTS/../ports/micropython" && pwd)"
OUT="$MOD_DIR/build/linux/micropython-$VERSION"
# MicroPython's build scripts are Python: no bytecode caches in the MicroPython tree
export PYTHONDONTWRITEBYTECODE=1

echo "MicroPython $VERSION: $MPY_DIR"
echo "=== mpy-cross ($OUT/mpy-cross) ==="
make -C "$MPY_DIR/mpy-cross" -j"$(nproc)" BUILD="$OUT/mpy-cross"

# Optional features the module does not use are left out: they need system libraries (FFI)
# or, in a git clone, further submodules.
echo "=== unix port ($OUT/unix) ==="
make -C "$MPY_DIR/ports/unix" -j"$(nproc)" BUILD="$OUT/unix" \
     MICROPY_MPYCROSS="$OUT/mpy-cross/mpy-cross" USER_C_MODULES="$MOD_DIR" \
     MICROPY_PY_FFI=0 MICROPY_PY_BTREE=0 MICROPY_PY_SSL=0 MICROPY_SSL_MBEDTLS=0

echo "MicroPython: $OUT/unix/micropython"
