#!/usr/bin/env bash
# Build picolibc for the MicroPython natmod (ports/micropython/natmod).
#
# A natmod links its own C library. The engine's number parsing (strtod, strtoll, sscanf,
# ...) needs one that does not allocate, picolibc, and the natmod linker (mpy_ld) cannot
# link thread-local data, so picolibc is built here without thread-local storage (one of
# its supported configurations), for the natmod's ARM targets only.
#
# Run on Linux / WSL. Needs arm-none-eabi-gcc, meson, ninja, curl and xz.
# Output: ports/micropython/natmod/picolibc (git-ignored), used by natmod/Makefile.
set -euo pipefail

VERSION=1.8.6
SHA256=9549aac02bef6b2761af124392a7ffc6bbc8dfc8541b698ac032567b516c9b34 # upstream's .sha256sum
URL=https://github.com/picolibc/picolibc/releases/download/$VERSION/picolibc-$VERSION.tar.xz
# gcc multilib directories of the natmod targets: armv6m, armv7m, armv7emsp, armv7emdp
MULTILIBS=thumb/v6-m/nofp,thumb/v7-m/nofp,thumb/v7e-m+fp/hard,thumb/v7e-m+dp/hard

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PREFIX="$ROOT/ports/micropython/natmod/picolibc"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

cd "$WORK"
curl -fsSL -o picolibc.tar.xz "$URL"
echo "$SHA256  picolibc.tar.xz" | sha256sum -c --quiet -
tar -xJf picolibc.tar.xz
cd "picolibc-$VERSION"

# The upstream cross file runs the compiler through ccache, which this build does not need.
sed "s/'ccache', //" scripts/cross-arm-none-eabi.txt > "$WORK/cross.txt"

meson setup build --cross-file "$WORK/cross.txt" \
    -Dprefix="$PREFIX" -Dlibdir=lib -Dincludedir=include -Dspecsdir="$PREFIX" \
    -Dmultilib-list="$MULTILIBS" \
    -Dthread-local-storage=false \
    -Dnewlib-multithread=false -Dnewlib-retargetable-locking=false \
    -Dpicocrt=false -Dpicocrt-lib=false -Dsemihost=false -Dtests=false
ninja -C build

rm -rf "$PREFIX"
ninja -C build install
echo "picolibc $VERSION (no thread-local storage) installed in $PREFIX"
