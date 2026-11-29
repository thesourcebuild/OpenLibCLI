#!/usr/bin/env bash
# Build MicroPython rp2 firmware with the openlibcli module (ports/micropython) on Linux / WSL
# (from Windows, scripts\build_micropython_rp2.bat runs it in WSL).
#   scripts/build_micropython_rp2.sh <path_to_micropython> [board_name]
# <path_to_micropython> is the MicroPython source: a release's source package from
# micropython.org/download, extracted, or a git clone with its submodules. It is only read:
# mpy-cross and the firmware are built in ports/micropython/build/linux/micropython-<version>
# (git-ignored), the firmware in rp2-<board>/firmware.uf2.
# Needs gcc, g++, make, cmake, python3, git and arm-none-eabi-gcc with newlib, and network
# access on the first build of a MicroPython version (picotool's source).
set -euo pipefail

if [ $# -lt 1 ] || [ $# -gt 2 ]; then
    echo "Usage: $0 <path_to_micropython> [board_name]" >&2
    echo "Example: $0 ~/micropython-1.29.0 RPI_PICO_W" >&2
    exit 1
fi
MPY_DIR="$1"
BOARD="${2:-RPI_PICO}"
if [ ! -d "$MPY_DIR/ports/rp2" ]; then
    echo "Error: could not find ports/rp2 in $MPY_DIR" >&2
    exit 1
fi
for tool in gcc g++ make cmake python3 git arm-none-eabi-gcc; do
    if ! command -v "$tool" >/dev/null; then
        echo "Error: $tool not found in PATH" >&2
        exit 1
    fi
done

SCRIPTS="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
. "$SCRIPTS/micropython_version.sh"
VERSION="$(micropython_version "$MPY_DIR")"
MOD_DIR="$(cd "$SCRIPTS/../ports/micropython" && pwd)"
OUT="$MOD_DIR/build/linux/micropython-$VERSION"
BUILD="$OUT/rp2-$BOARD"
# MicroPython's build scripts are Python: no bytecode caches in the MicroPython tree
export PYTHONDONTWRITEBYTECODE=1

echo "MicroPython $VERSION: $MPY_DIR"
echo "=== mpy-cross ($OUT/mpy-cross) ==="
make -C "$MPY_DIR/mpy-cross" -j"$(nproc)" BUILD="$OUT/mpy-cross"
# Read by MicroPython's build instead of building mpy-cross in its own tree
export MICROPY_MPYCROSS="$OUT/mpy-cross/mpy-cross"

# The firmware build runs picotool, of the release that MicroPython's Pico SDK names. It is
# built here once per MicroPython version, as the Pico SDK would build it, and the SDK finds it
# installed: building its own, the SDK touches ports/rp2/CMakeLists.txt in the MicroPython tree.
SDK="$MPY_DIR/lib/pico-sdk"
sdk_version_field() {
    sed -n "s/^ *set(PICO_SDK_VERSION_$1 \([^)]*\)).*/\1/p" "$SDK/pico_sdk_version.cmake"
}
# A pre-release SDK names a picotool branch instead (as the SDK's Findpicotool.cmake does)
PICOTOOL_TAG="$(sdk_version_field PRE_RELEASE_ID)"
if [ -z "$PICOTOOL_TAG" ]; then
    PICOTOOL_TAG="$(sdk_version_field MAJOR).$(sdk_version_field MINOR).$(sdk_version_field REVISION)"
fi
PICOTOOL="$OUT/picotool"
if [ ! -x "$PICOTOOL/picotool" ]; then
    echo "=== picotool $PICOTOOL_TAG ($PICOTOOL) ==="
    rm -rf "$OUT/picotool-src" "$OUT/picotool-build"
    git -c advice.detachedHead=false clone --quiet --depth 1 --branch "$PICOTOOL_TAG" \
        https://github.com/raspberrypi/picotool.git "$OUT/picotool-src"
    cmake -S "$OUT/picotool-src" -B "$OUT/picotool-build" -DPICO_SDK_PATH="$SDK" \
          -DPICOTOOL_NO_LIBUSB=1 -DPICOTOOL_FLAT_INSTALL=1 -DCMAKE_INSTALL_PREFIX="$OUT"
    cmake --build "$OUT/picotool-build" -j"$(nproc)"
    cmake --install "$OUT/picotool-build"
fi

echo "=== rp2 $BOARD ($BUILD) ==="
cmake -S "$MPY_DIR/ports/rp2" -B "$BUILD" -DMICROPY_BOARD="$BOARD" \
      -DUSER_C_MODULES="$MOD_DIR/micropython.cmake" -DMICROPY_PY_BTREE=OFF \
      -Dpicotool_DIR="$PICOTOOL"
cmake --build "$BUILD" -j"$(nproc)"

echo "Firmware: $BUILD/firmware.uf2"
if command -v wslpath >/dev/null; then
    echo "Firmware (Windows path): $(wslpath -w "$BUILD/firmware.uf2")"
fi
