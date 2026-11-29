"""The version of this package: of the code that is actually running."""

import sys
from pathlib import Path


def _get_version() -> str:
    version = None

    if getattr(sys, "frozen", False):
        # A frozen application ships the version file next to its executable.
        version_file = Path(sys.executable).resolve().parent / "version"
        if version_file.exists():
            version = version_file.read_text(encoding="utf-8").strip()

    if version is None:
        # Run from a checkout of bindings/python (src/ on sys.path, or an editable install).
        checkout = Path(__file__).resolve().parents[2]
        if (checkout / "setup.py").exists() and (checkout / "version").exists():
            version = (checkout / "version").read_text(encoding="utf-8").strip()

    if version is None:
        # Installed: the version it was installed as.
        from importlib.metadata import PackageNotFoundError, version as installed_version

        try:
            version = installed_version("openlibcli")
        except PackageNotFoundError:
            version = "unknown"

    return version


__version__ = _get_version()
