#!/usr/bin/env python3
"""
Check that the Arduino library's copies match their sources.

Usage:
    python scripts/diagnostics/check_arduino_sync.py

The Arduino library (examples-embedded/Arduino/OpenLibCLI) carries copies that the
Arduino IDE needs inside the library, made by scripts/package-helpers/sync_arduino_lib.py:

- src/ is cli/ with the embedded configuration as config/cli_config.h (the config swap);
- the Telnet sketch's src/ holds the WiFi connection manager (the openwifilink
  submodule's src/ and the two owlink_cli files) and OpenTelnet (the opentelnet
  submodule's src/ and the two files of the Telnet transport, libs/cli_transport_telnet),
  and nothing else.

It also checks that every version record matches the version file: cli/cli_version.h,
the root library.properties and library.json, and the Arduino library's
library.properties and library.json.

Files are compared after line-ending normalisation (a CRLF checkout holds the same text).
The exit status is 0 when everything matches, 1 otherwise, with every difference listed.
This module also gives sync_arduino_lib.py the layout it writes (expected_*()).
"""

import os
import re
import sys


SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
PROJECT_ROOT = os.path.normpath(os.path.join(SCRIPT_DIR, "..", ".."))

CLI_DIR = os.path.join(PROJECT_ROOT, "cli")
VERSION_FILE = os.path.join(PROJECT_ROOT, "version")
VERSION_HEADER = os.path.join(CLI_DIR, "cli_version.h")
ROOT_PROPERTIES = os.path.join(PROJECT_ROOT, "library.properties")
ROOT_JSON = os.path.join(PROJECT_ROOT, "library.json")

EMBEDDED_DIR = os.path.join(PROJECT_ROOT, "examples-embedded")
ARDUINO_LIB = os.path.join(EMBEDDED_DIR, "Arduino", "OpenLibCLI")
ARDUINO_SRC = os.path.join(ARDUINO_LIB, "src")
ARDUINO_PROPERTIES = os.path.join(ARDUINO_LIB, "library.properties")
ARDUINO_JSON = os.path.join(ARDUINO_LIB, "library.json")
SKETCH_SRC = os.path.join(ARDUINO_LIB, "examples", "telnet", "src")

WIFI_MGR_SRC = os.path.join(EMBEDDED_DIR, "libs", "openwifilink", "src")
WIFI_MGR_CLI = os.path.join(EMBEDDED_DIR, "libs", "owlink_cli")
WIFI_MGR_CLI_FILES = ("owlink_cli.c", "owlink_cli.h")

OTELNET_SRC = os.path.join(PROJECT_ROOT, "libs", "opentelnet", "src")
TELNET_ADAPTER = os.path.join(PROJECT_ROOT, "libs", "cli_transport_telnet")
TELNET_ADAPTER_FILES = ("cli_transport_telnet.c", "cli_transport_telnet.h")

# The submodules the Telnet sketch's copies come from: (path for the message, a file that
# a checked-out submodule has).
SKETCH_SUBMODULES = (
    ("examples-embedded/libs/openwifilink", os.path.join(WIFI_MGR_SRC, "owlink.h")),
    ("libs/opentelnet", os.path.join(OTELNET_SRC, "otelnet_core.h")),
)

# The configuration swap: the Arduino copy's config/cli_config.h is the embedded one, and
# the embedded file itself is not copied.
CONFIG_DESKTOP = "config/cli_config.h"
CONFIG_EMBEDDED = "config/cli_embedded_config.h"

# Folders in the Arduino library that are not part of it (PlatformIO's build output).
LIBRARY_EXCLUDED_DIRS = (".pio",)

VERSION_PATTERN = re.compile(r"^\d+\.\d+\.\d+$")
PROPERTIES_VERSION = re.compile(r"(?m)(?<=^version=)[^\r\n]*")
JSON_VERSION = re.compile(r'(?<="version")(\s*:\s*")([^"]*)(?=")')
HEADER_PART = r"(?m)^[ \t]*#[ \t]*define[ \t]+CLI_VERSION_{}[ \t]+(\d+)\b"


def relative_files(root, excluded_dirs=()):
    """Every file under root, as '/'-separated paths relative to it, without the folders
    named in excluded_dirs (at any depth)."""
    files = []
    for folder, dirs, names in os.walk(root):
        dirs[:] = sorted(d for d in dirs if d not in excluded_dirs)
        rel_folder = os.path.relpath(folder, root)
        for name in sorted(names):
            rel = name if rel_folder == "." else os.path.join(rel_folder, name)
            files.append(rel.replace(os.sep, "/"))
    return files


def expected_arduino_src():
    """{path in the Arduino library's src/: source file}: cli/ after the config swap."""
    mapping = {}
    for rel in relative_files(CLI_DIR):
        if rel not in (CONFIG_DESKTOP, CONFIG_EMBEDDED):
            mapping[rel] = os.path.join(CLI_DIR, rel)
    mapping[CONFIG_DESKTOP] = os.path.join(CLI_DIR, CONFIG_EMBEDDED)
    return mapping


def expected_sketch_src():
    """{path in the Telnet sketch's src/: source file}: the WiFi connection manager, and
    OpenTelnet with the Telnet transport."""
    mapping = {}
    for rel in relative_files(WIFI_MGR_SRC):
        mapping["openwifilink/" + rel] = os.path.join(WIFI_MGR_SRC, rel)
    for name in WIFI_MGR_CLI_FILES:
        mapping["openwifilink/" + name] = os.path.join(WIFI_MGR_CLI, name)
    for rel in relative_files(OTELNET_SRC):
        mapping["opentelnet/" + rel] = os.path.join(OTELNET_SRC, rel)
    for name in TELNET_ADAPTER_FILES:
        mapping["opentelnet/" + name] = os.path.join(TELNET_ADAPTER, name)
    return mapping


def missing_submodules():
    """The submodules of the Telnet sketch's copies that aren't checked out."""
    return [name for name, probe in SKETCH_SUBMODULES if not os.path.isfile(probe)]


def expected_library():
    """{path in an installed copy of the Arduino library: source file}."""
    mapping = {}
    for rel in relative_files(ARDUINO_LIB, LIBRARY_EXCLUDED_DIRS):
        mapping[rel] = os.path.join(ARDUINO_LIB, rel)
    return mapping


def read_text_bytes(path):
    """The file's bytes with CRLF turned into LF."""
    with open(path, "rb") as f:
        data = f.read()
    return data.replace(b"\r\n", b"\n")


def compare_tree(dest_root, mapping, label):
    """Differences between dest_root and mapping ({relative path: source file}): files
    missing, extra or different. Returns a list of messages, empty when they match."""
    problems = []
    present = set(relative_files(dest_root)) if os.path.isdir(dest_root) else set()
    for rel in sorted(mapping):
        if rel not in present:
            problems.append(f"{label}: missing {rel}")
        elif read_text_bytes(os.path.join(dest_root, rel)) != read_text_bytes(mapping[rel]):
            source = os.path.relpath(mapping[rel], PROJECT_ROOT).replace(os.sep, "/")
            problems.append(f"{label}: {rel} differs from {source}")
    for rel in sorted(present - set(mapping)):
        problems.append(f"{label}: {rel} has no source (left over)")
    return problems


def read_version():
    """The version file's '<major>.<minor>.<revision>', leading zeros dropped as
    gen_version_header.py does, or None when it holds anything else."""
    text = ""
    if os.path.exists(VERSION_FILE):
        with open(VERSION_FILE, "r", encoding="utf-8") as f:
            text = f.readline().strip()
    version = None
    if VERSION_PATTERN.match(text):
        version = ".".join(str(int(part)) for part in text.split("."))
    return version


def header_version():
    """The version cli/cli_version.h defines, or None when it doesn't define each part
    exactly once."""
    text = ""
    if os.path.exists(VERSION_HEADER):
        with open(VERSION_HEADER, "r", encoding="utf-8") as f:
            text = f.read()
    parts = []
    for name in ("MAJOR", "MINOR", "REVISION"):
        found = re.findall(HEADER_PART.format(name), text)
        if len(found) == 1:
            parts.append(str(int(found[0])))
    return ".".join(parts) if len(parts) == 3 else None


def field_versions(path, pattern):
    """The values of every version field pattern finds in path (latin-1, so any byte
    reads back unchanged)."""
    values = []
    if os.path.exists(path):
        with open(path, "r", encoding="latin-1", newline="") as f:
            text = f.read()
        for match in pattern.finditer(text):
            values.append(match.group(match.lastindex) if match.lastindex else match.group(0))
    return values


def check_versions(version):
    """Every version record against the version file."""
    problems = []
    found = header_version()
    if found != version:
        problems.append(f"cli/cli_version.h is {found}, the version file {version}: "
                        "run python scripts/gen_version_header.py")
    records = (
        (ROOT_PROPERTIES, PROPERTIES_VERSION),
        (ROOT_JSON, JSON_VERSION),
        (ARDUINO_PROPERTIES, PROPERTIES_VERSION),
        (ARDUINO_JSON, JSON_VERSION),
    )
    for path, pattern in records:
        values = field_versions(path, pattern)
        name = os.path.relpath(path, PROJECT_ROOT).replace(os.sep, "/")
        if len(values) != 1:
            problems.append(f"{name}: expected one version field, found {len(values)}")
        elif values[0] != version:
            problems.append(f"{name} is {values[0]}, the version file {version}")
    return problems


def check():
    """Every check; returns the list of problems (empty when all is in sync)."""
    problems = []
    version = read_version()
    if version is None:
        problems.append("the version file does not hold <major>.<minor>.<revision>")
    else:
        problems.extend(check_versions(version))
    problems.extend(compare_tree(ARDUINO_SRC, expected_arduino_src(), "Arduino src"))
    missing = missing_submodules()
    if missing:
        for name in missing:
            problems.append(f"{name} is empty: run git submodule update --init")
    else:
        problems.extend(compare_tree(SKETCH_SRC, expected_sketch_src(), "Telnet sketch src"))
    return problems


def main():
    """Print the problems found; exit status 0 in sync, 1 not, 2 on bad usage."""
    status = 0
    if len(sys.argv) > 1:
        print(f"usage: {os.path.basename(sys.argv[0])}", file=sys.stderr)
        status = 2
    else:
        problems = check()
        for problem in problems:
            print(f"  {problem}")
        if problems:
            print("Arduino library: NOT in sync "
                  "(run scripts/package-helpers/sync_arduino_lib.ps1, or .sh)")
            status = 1
        else:
            print("Arduino library: in sync")
    return status


if __name__ == "__main__":
    sys.exit(main())
