#!/usr/bin/env python3
"""
Bring the Arduino library's copies up to date, install the library into the Arduino IDE,
and check the result.

Usage (normally through sync_arduino_lib.ps1, .sh or .bat, which pick the IDE folder):
    python scripts/package-helpers/sync_arduino_lib.py --install-to <Arduino libraries folder>

Steps, each only when the previous ones succeeded:
1. scripts/gen_version_header.py: cli/cli_version.h and its copy in the Arduino library's
   src/, and the version fields of library.properties and library.json (the root's and the
   Arduino library's), from the version file.
2. The checks that need nothing written: the version file's format, cli/cli_version.h,
   one version field each in the Arduino library's library.properties and library.json,
   and the openwifilink and opentelnet submodules being checked out.
3. examples-embedded/Arduino/OpenLibCLI/src mirrors cli/ with the config swap (the
   embedded configuration as config/cli_config.h).
4. The Arduino library's library.properties and library.json get the version (only the
   version is rewritten; every other byte is kept).
5. The Telnet sketch's src/ mirrors the WiFi connection manager, and OpenTelnet with the
   Telnet transport (libs/cli_transport_telnet).
6. <libraries folder>/OpenLibCLI mirrors the Arduino library.
7. scripts/diagnostics/check_arduino_sync.py.

"Mirrors" means the destination ends up holding exactly the expected files: changed ones
are copied, missing ones added, and files with no source removed. Nothing is removed until
the destination is checked to be one of the folders this script owns.
"""

import argparse
import importlib.util
import os
import shutil
import subprocess
import sys


SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
PROJECT_ROOT = os.path.normpath(os.path.join(SCRIPT_DIR, "..", ".."))
GEN_VERSION_HEADER = os.path.join(PROJECT_ROOT, "scripts", "gen_version_header.py")
CHECK_SCRIPT = os.path.join(PROJECT_ROOT, "scripts", "diagnostics", "check_arduino_sync.py")
INSTALLED_NAME = "OpenLibCLI"


def load_layout():
    """The check script as a module: it defines the layout this script writes and the
    comparison it is checked with, so the two can't disagree."""
    spec = importlib.util.spec_from_file_location("check_arduino_sync", CHECK_SCRIPT)
    module = importlib.util.module_from_spec(spec)
    # No __pycache__ left in the repository's scripts/diagnostics
    sys.dont_write_bytecode = True
    spec.loader.exec_module(module)
    return module


layout = load_layout()


class SyncError(Exception):
    """A step failed; the message says which and why."""


def is_inside(path, folder):
    """Whether path is folder or lies inside it."""
    path = os.path.normcase(os.path.realpath(path))
    folder = os.path.normcase(os.path.realpath(folder))
    return path == folder or path.startswith(folder + os.sep)


def mirror(dest_root, mapping):
    """Make dest_root hold exactly mapping ({relative path: source file}). Returns
    (copied, removed) counts."""
    copied = 0
    removed = 0
    os.makedirs(dest_root, exist_ok=True)
    present = set(layout.relative_files(dest_root))

    for rel in sorted(present - set(mapping)):
        os.remove(os.path.join(dest_root, rel))
        removed += 1
    # Folders left empty by the removals (or by an earlier layout), deepest first
    for folder, _dirs, _names in os.walk(dest_root, topdown=False):
        if folder != dest_root and not os.listdir(folder):
            os.rmdir(folder)

    for rel in sorted(mapping):
        dest = os.path.join(dest_root, rel)
        source = mapping[rel]
        stale = (not os.path.exists(dest)
                 or layout.read_text_bytes(dest) != layout.read_text_bytes(source))
        if stale:
            os.makedirs(os.path.dirname(dest), exist_ok=True)
            shutil.copyfile(source, dest)
            copied += 1
    return copied, removed


def run_gen_version_header():
    """cli/cli_version.h, its Arduino copy and the version fields, from the version file."""
    result = subprocess.run([sys.executable, GEN_VERSION_HEADER], cwd=PROJECT_ROOT,
                            check=False)
    if result.returncode != 0:
        raise SyncError("scripts/gen_version_header.py failed")


def read_latin1(path):
    """The file as text, one character per byte, line endings untouched."""
    with open(path, "r", encoding="latin-1", newline="") as f:
        return f.read()


def write_latin1(path, text):
    """Write text back byte for byte (the inverse of read_latin1())."""
    with open(path, "w", encoding="latin-1", newline="") as f:
        f.write(text)


def planned_version_updates(version):
    """{file: new text} for the Arduino library's two version records, after checking
    each has exactly one version field. Read and written as latin-1 without newline
    translation, so only the version's own bytes change."""
    updates = {}
    records = (
        (layout.ARDUINO_PROPERTIES, layout.PROPERTIES_VERSION, version),
        (layout.ARDUINO_JSON, layout.JSON_VERSION, r"\g<1>" + version),
    )
    for path, pattern, replacement in records:
        text = read_latin1(path) if os.path.exists(path) else ""
        found = len(pattern.findall(text))
        if found != 1:
            raise SyncError(f"{os.path.relpath(path, PROJECT_ROOT)} must have exactly one "
                            f"version field (found {found})")
        updates[path] = pattern.sub(replacement, text)
    return updates


def preflight():
    """Everything checked before anything is written. Returns (version, version updates)."""
    version = layout.read_version()
    if version is None:
        raise SyncError("the version file does not hold <major>.<minor>.<revision>")
    header = layout.header_version()
    if header != version:
        raise SyncError(f"cli/cli_version.h is {header}, the version file {version}")
    updates = planned_version_updates(version)
    needed = [probe for _name, probe in layout.SKETCH_SUBMODULES]
    needed.extend(os.path.join(layout.WIFI_MGR_CLI, n) for n in layout.WIFI_MGR_CLI_FILES)
    needed.extend(os.path.join(layout.TELNET_ADAPTER, n) for n in layout.TELNET_ADAPTER_FILES)
    missing = [p for p in needed if not os.path.isfile(p)]
    if missing:
        raise SyncError("missing: " + ", ".join(os.path.relpath(p, PROJECT_ROOT) for p in missing)
                        + " (for a submodule: git submodule update --init)")
    return version, updates


def install_target(libraries):
    """<libraries>/OpenLibCLI, after checking it is safe to mirror into: the libraries
    folder resolves (it is created when missing, as on a first install), the target is
    not the repository's library or inside the repository, and the repository is not
    inside it."""
    libraries = os.path.abspath(os.path.expanduser(libraries))
    if os.path.exists(libraries) and not os.path.isdir(libraries):
        raise SyncError(f"{libraries} is not a folder")
    os.makedirs(libraries, exist_ok=True)
    target = os.path.join(os.path.realpath(libraries), INSTALLED_NAME)
    if is_inside(target, PROJECT_ROOT) or is_inside(PROJECT_ROOT, target):
        raise SyncError(f"refusing to install into {target}: it overlaps the repository")
    return target


def sync(libraries):
    """Every step, in order (see the module's docstring); raises SyncError on failure."""
    run_gen_version_header()
    version, updates = preflight()
    target = install_target(libraries)

    steps = (
        ("Arduino src", layout.ARDUINO_SRC, layout.expected_arduino_src),
        ("Telnet sketch src", layout.SKETCH_SRC, layout.expected_sketch_src),
    )
    for label, dest, expected in steps:
        copied, removed = mirror(dest, expected())
        print(f"{label}: {copied} copied, {removed} removed")

    for path, text in updates.items():
        if read_latin1(path) != text:
            write_latin1(path, text)
            print(f"{os.path.relpath(path, PROJECT_ROOT)}: version {version}")

    # Installed after the library's src/ and versions are written, so it holds this version
    copied, removed = mirror(target, layout.expected_library())
    print(f"Installed {target}: {copied} copied, {removed} removed")

    problems = layout.check()
    problems.extend(layout.compare_tree(target, layout.expected_library(), "installed"))
    for problem in problems:
        print(f"  {problem}")
    if problems:
        raise SyncError("the check failed after the sync")
    print(f"Arduino library {version}: in sync and installed")


def main():
    """Exit status 0 when synced, installed and checked; 1 on any failure."""
    parser = argparse.ArgumentParser(description="Sync and install the Arduino library.")
    parser.add_argument("--install-to", required=True, metavar="LIBRARIES",
                        help="the Arduino IDE's libraries folder")
    args = parser.parse_args()
    status = 0
    try:
        sync(args.install_to)
    except (SyncError, OSError) as e:
        print(f"Error: {e}", file=sys.stderr)
        status = 1
    return status


if __name__ == "__main__":
    sys.exit(main())
