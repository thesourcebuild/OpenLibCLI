# Sourced by the MicroPython build scripts. micropython_version <path_to_micropython> prints
# the version of that MicroPython source (from py/mpconfig.h), such as 1.29.0, or
# 1.30.0-preview for a git clone between releases. The builds are kept per version: one build
# folder never mixes two MicroPython trees.
micropython_version() {
    local header="$1/py/mpconfig.h" major minor micro prerelease
    major="$(sed -n 's/^#define MICROPY_VERSION_MAJOR \([0-9][0-9]*\).*/\1/p' "$header")"
    minor="$(sed -n 's/^#define MICROPY_VERSION_MINOR \([0-9][0-9]*\).*/\1/p' "$header")"
    micro="$(sed -n 's/^#define MICROPY_VERSION_MICRO \([0-9][0-9]*\).*/\1/p' "$header")"
    prerelease="$(sed -n 's/^#define MICROPY_VERSION_PRERELEASE \([0-9][0-9]*\).*/\1/p' "$header")"
    if [ -z "$major" ] || [ -z "$minor" ] || [ -z "$micro" ]; then
        echo "Error: could not read the MicroPython version from $header" >&2
        return 1
    fi
    if [ "$prerelease" = 1 ]; then
        echo "$major.$minor.$micro-preview"
    else
        echo "$major.$minor.$micro"
    fi
}
