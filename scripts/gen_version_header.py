#!/usr/bin/env python3
"""
Generate cli/cli_version.h from the version file.

Usage:
    python scripts/gen_version_header.py

Reads <project-root>/version (format "X.Y.Z") and writes <project-root>/cli/cli_version.h,
its copy in the Arduino library (examples-embedded/Arduino/OpenLibCLI/src), and the version
fields of library.properties and library.json, the root's and the Arduino library's. The
output depends only on the version file, and a file is written only when its content
changes: the header is tracked in git and included by every source, so a build must not
rewrite it.
"""

import os
import re
import sys


SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
PROJECT_ROOT = os.path.normpath(os.path.join(SCRIPT_DIR, ".."))
VERSION_FILE = os.path.join(PROJECT_ROOT, "version")
OUTPUT_FILE = os.path.join(PROJECT_ROOT, "cli", "cli_version.h")
ARDUINO_LIB = os.path.join(PROJECT_ROOT, "examples-embedded", "Arduino", "OpenLibCLI")
ARDUINO_HEADER = os.path.join(ARDUINO_LIB, "src", "cli_version.h")
COPYRIGHT = "Copyright (c) 2026 Muhammad Hassaan Shah"

PROPERTIES_VERSION = re.compile(r"(?m)^(version=)[^\r\n]*()")
JSON_VERSION = re.compile(r'(?m)^(\s*"version"\s*:\s*")[^"]*(")')

# The version fields: the root's library.properties and library.json, and the Arduino
# library's.
VERSION_RECORDS = (
    (os.path.join(PROJECT_ROOT, "library.properties"), PROPERTIES_VERSION),
    (os.path.join(PROJECT_ROOT, "library.json"), JSON_VERSION),
    (os.path.join(ARDUINO_LIB, "library.properties"), PROPERTIES_VERSION),
    (os.path.join(ARDUINO_LIB, "library.json"), JSON_VERSION),
)


def parse_version_file(path):
    with open(path, "r") as f:
        line = f.readline().strip()
    parts = line.split(".")
    if len(parts) != 3:
        print(f"error: version file '{path}' does not contain <major>.<minor>.<revision>", file=sys.stderr)
        print(f"  got: '{line}'", file=sys.stderr)
        sys.exit(1)
    major, minor, revision = parts
    if not (major.isdigit() and minor.isdigit() and revision.isdigit()):
        print(f"error: version components must be numeric, got '{line}'", file=sys.stderr)
        sys.exit(1)
    return int(major), int(minor), int(revision)


def update_version_record(path, pattern, version_str):
    """Write the version into the one version field of path; every other byte, line endings
    included, is kept. A file that isn't there (a package without it) is skipped."""
    if os.path.exists(path):
        with open(path, "r", encoding="utf-8", newline="") as f:
            text = f.read()
        new, count = pattern.subn(r"\g<1>" + version_str + r"\g<2>", text)
        if count != 1:
            print(f"error: '{path}' must have one version field, found {count}", file=sys.stderr)
            sys.exit(1)
        if new != text:
            with open(path, "w", encoding="utf-8", newline="") as f:
                f.write(new)
            print(f"  Updated  : {os.path.relpath(path, PROJECT_ROOT)} -> {version_str}")


def generate_header(major, minor, revision):
    version_str = f"{major}.{minor}.{revision}"

    lines = [
        "/**",
        " * @file cli_version.h",
        " * @brief Version information for the OpenLibCLI Library.",
        " *",
        " * AUTO-GENERATED — do not edit manually.",
        " * Source: version file",
        " *",
        " * Defines the library version as individual numeric components, as a packed",
        " * 32-bit word, and as a human-readable string.",
        " *",
        f" * @copyright {COPYRIGHT}",
        " *",
        " * SPDX-License-Identifier: MIT",
        " */",
        "",
        "#ifndef OPENLIBCLI_VERSION_H",
        "#define OPENLIBCLI_VERSION_H",
        "",
        "/* C++ detection */",
        "#ifdef __cplusplus",
        'extern "C" {',
        "#endif",
        "",
        "/*=======================================================================================",
        " * Includes",
        " *=======================================================================================*/",
        "",
        "/* No public includes required. */",
        "",
        "/*=======================================================================================",
        " * Public Defines",
        " *=======================================================================================*/",
        "",
        "/** @defgroup CLI_Version_Defines Version Defines",
        " *  @{",
        " */",
        "",
        "/** @brief Major version number. Incremented on breaking API changes. */",
        f"#define CLI_VERSION_MAJOR {major}",
        "",
        "/** @brief Minor version number. Incremented on backward-compatible additions. */",
        f"#define CLI_VERSION_MINOR {minor}",
        "",
        "/** @brief Revision / patch number. Incremented on bug-fix releases. */",
        f"#define CLI_VERSION_REVISION {revision}",
        "",
        "/**",
        " * @brief Packed version word: 0x00MMmmrr (major, minor, revision).",
        " *",
        " * Useful for compile-time comparisons:",
        " * @code",
        " *   #if CLI_VERSION >= 0x00010000",
        " * @endcode",
        " */",
        "#define CLI_VERSION ((CLI_VERSION_MAJOR << 16) | (CLI_VERSION_MINOR << 8) | CLI_VERSION_REVISION)",
        "",
        "/** @} */",
        "",
        "/*=======================================================================================",
        " * Public Macros",
        " *=======================================================================================*/",
        "",
        "/** @defgroup CLI_Version_Macros Version Macros",
        " *  @{",
        " */",
        "",
        "/**",
        " * @brief Stringify helper (step 1 of 2).",
        " * @param v Token to convert to a string literal.",
        " */",
        "#define CLI_VERSION_STR(v) #v",
        "",
        "/**",
        " * @brief Expand-then-stringify helper (step 2 of 2).",
        " * @param v Token to expand before stringification.",
        " */",
        "#define CLI_VERSION_XSTR(v) CLI_VERSION_STR(v)",
        "",
        "/**",
        f" * @brief Human-readable version string, for example @c \"{version_str}\".",
        " *",
        " * Built from the individual numeric components via the stringify helpers.",
        " */",
        "#define CLI_VERSION_STRING                                                                         \\",
        "  CLI_VERSION_XSTR(CLI_VERSION_MAJOR)                                                              \\",
        '  "." CLI_VERSION_XSTR(CLI_VERSION_MINOR) "." CLI_VERSION_XSTR(CLI_VERSION_REVISION)',
        "",
        "/** @} */",
        "",
        "/*=======================================================================================",
        " * Public Types",
        " *=======================================================================================*/",
        "",
        "/** @defgroup CLI_Version_Types Version Types",
        " *  @{",
        " */",
        "",
        "/* No public types declared in this header. */",
        "",
        "/** @} */",
        "",
        "/*=======================================================================================",
        " * External Data Variables",
        " *=======================================================================================*/",
        "",
        "/** @defgroup CLI_Version_ExternVars Version External Variables",
        " *  @{",
        " */",
        "",
        "/* No public external data variables. */",
        "",
        "/** @} */",
        "",
        "/*=======================================================================================",
        " * Public Function Prototypes",
        " *=======================================================================================*/",
        "",
        "/** @defgroup CLI_Version_Functions Version Public Functions",
        " *  @{",
        " */",
        "",
        "/* No public functions declared in this header. */",
        "",
        "/** @} */",
        "",
        "#ifdef __cplusplus",
        "}",
        "#endif",
        "",
        "#endif /* OPENLIBCLI_VERSION_H */",
        "",
        "/*################################### END OF FILE ######################################*/",
        "",
    ]
    return "\n".join(lines)


def write_header(content):
    """Write the header only when its content changes. When it is unchanged but older than
    the version file, its time is updated, so a build that compares the two does not run
    this script again."""
    old = None
    if os.path.exists(OUTPUT_FILE):
        # Read with newline translation: a CRLF checkout (git autocrlf) holds the same text.
        with open(OUTPUT_FILE, "r", encoding="utf-8") as f:
            old = f.read()
    if old != content:
        with open(OUTPUT_FILE, "w", newline="\n", encoding="utf-8") as f:
            f.write(content)
        print(f"[gen_version_header] Generated {OUTPUT_FILE}")
    else:
        if os.path.getmtime(OUTPUT_FILE) < os.path.getmtime(VERSION_FILE):
            os.utime(OUTPUT_FILE, None)
        print(f"[gen_version_header] Up to date: {OUTPUT_FILE}")


def write_arduino_header(content):
    """The Arduino library's copy of the header (its src/ mirrors cli/), when the library is
    there; written only when its content changes."""
    if os.path.isdir(os.path.dirname(ARDUINO_HEADER)):
        old = None
        if os.path.exists(ARDUINO_HEADER):
            with open(ARDUINO_HEADER, "r", encoding="utf-8") as f:
                old = f.read()
        if old != content:
            with open(ARDUINO_HEADER, "w", newline="\n", encoding="utf-8") as f:
                f.write(content)
            print(f"  Updated  : {os.path.relpath(ARDUINO_HEADER, PROJECT_ROOT)}")


def main():
    if len(sys.argv) > 1:
        print(f"usage: {os.path.basename(sys.argv[0])}", file=sys.stderr)
        sys.exit(2)

    if not os.path.exists(VERSION_FILE):
        print(f"error: version file not found at '{VERSION_FILE}'", file=sys.stderr)
        sys.exit(1)

    major, minor, revision = parse_version_file(VERSION_FILE)
    content = generate_header(major, minor, revision)
    write_header(content)
    write_arduino_header(content)

    version_str = f"{major}.{minor}.{revision}"
    for path, pattern in VERSION_RECORDS:
        update_version_record(path, pattern, version_str)
    print(f"  Version string : {version_str}")


if __name__ == "__main__":
    main()
