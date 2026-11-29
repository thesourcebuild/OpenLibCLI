#!/usr/bin/env bash
# Build openlibcli as a shared library for the Python ctypes binding.
# Run this from bindings/python/   e.g.  bash scripts/build_shared_lib.sh
# The engine comes from the repository's cli/.
set -euo pipefail

ENGINE="../../cli"

echo "Compiling openlibcli shared library ..."

gcc -std=c99 -O2 \
    -fPIC -DCLI_SHARED -DBUILD_LIB_SHARED \
    -I"$ENGINE" -I"$ENGINE/config" -I"$ENGINE/utils" \
    -shared \
    -o src/openlibcli/libopenlibcli.so \
    "$ENGINE/cli.c" "$ENGINE/utils/cli_args_parse.c" csrc/cli_py_helper.c

echo "Shared library created at src/openlibcli/libopenlibcli.so"
