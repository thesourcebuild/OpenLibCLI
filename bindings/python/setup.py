"""Build the openlibcli package around the OpenLibCLI engine.

The engine is compiled from the repository's cli/ (../../cli from here), the one copy of
it, into a plain shared library that the package loads with ctypes. An sdist cannot
reference files outside its own folder, so the sdist command puts the engine into the
archive under engine/, and a build from that sdist compiles it from there.

The library uses no Python API, so it is not a Python extension module: it is not tied to
a Python version, and the wheel is tagged py3-none-<platform>, one per platform for every
Python 3. The metadata, version included, is in pyproject.toml.
"""

from __future__ import annotations

import copy
import os
import sys

from setuptools import Extension, setup
from setuptools.command.bdist_wheel import bdist_wheel
from setuptools.command.build_ext import build_ext
from setuptools.command.sdist import sdist

HERE = os.path.dirname(os.path.abspath(__file__))
REPO_ENGINE_DIR = os.path.normpath(os.path.join(HERE, "..", "..", "cli"))
SDIST_ENGINE_DIR = os.path.join(HERE, "engine")

# What the core's library target builds (CMakeLists.txt, Makefile), and what it includes
ENGINE_SOURCES = ("cli.c", "utils/cli_args_parse.c")
ENGINE_HEADERS = ("cli.h", "cli_env_detect.h", "cli_version.h", "config/cli_config.h",
                  "utils/cli_args_parse.h")
HELPER_SOURCES = ["csrc/cli_py_helper.c"]

# The library's file name, as src/openlibcli/_binding.py loads it
LIBRARY = "openlibcli.dll" if sys.platform == "win32" else "libopenlibcli.so"


def engine_dir() -> str:
    """The engine to build: the one an sdist carries, else the repository's cli/."""
    found = ""
    for candidate in (SDIST_ENGINE_DIR, REPO_ENGINE_DIR):
        if not found and os.path.isfile(os.path.join(candidate, "cli.c")):
            found = candidate
    if not found:
        raise RuntimeError(
            f"OpenLibCLI engine sources not found: expected {REPO_ENGINE_DIR} (a checkout "
            f"of the OpenLibCLI repository) or {SDIST_ENGINE_DIR} (an sdist)"
        )
    return found


class BuildExt(build_ext):
    """Builds the engine as a plain shared library, not a Python extension module.

    The engine sources are not part of the declared Extension: other commands (sdist,
    egg_info, editable_wheel) list an extension's sources as files of this folder, and
    these live outside it. Each build compiles a copy of the Extension that has them.
    """

    def get_ext_filename(self, fullname):
        # LIBRARY in the extension's package, instead of a module name with the running
        # Python's suffix (e.g. .cp313-win_amd64.pyd). Called with the full dotted name and
        # with its last part alone.
        return os.path.join(*fullname.split(".")[:-1], LIBRARY)

    def get_export_symbols(self, ext):
        # The library exports its own API (OPENLIBCLI_API, CLI_PY_API); it has no module
        # init function for the linker to export.
        return ext.export_symbols

    def build_extension(self, ext):
        engine = engine_dir()
        with_engine = copy.copy(ext)
        with_engine.sources = HELPER_SOURCES + [os.path.join(engine, s) for s in ENGINE_SOURCES]
        with_engine.include_dirs = [engine, os.path.join(engine, "config"),
                                    os.path.join(engine, "utils")]
        super().build_extension(with_engine)


class BdistWheel(bdist_wheel):
    """Tags the wheel py3-none-<platform>: the library is loaded with ctypes, so the wheel
    suits every Python 3 on that platform."""

    def get_tag(self):
        _, _, platform = super().get_tag()
        return "py3", "none", platform


class Sdist(sdist):
    """Puts the engine into the archive under engine/."""

    def make_release_tree(self, base_dir, files):
        super().make_release_tree(base_dir, files)
        engine = engine_dir()
        for name in ENGINE_SOURCES + ENGINE_HEADERS:
            dest = os.path.join(base_dir, "engine", name)
            self.mkpath(os.path.dirname(dest))
            self.copy_file(os.path.join(engine, name), dest)


# Same as the core's shared-library build
define_macros: list[tuple[str, str | None]] = [
    ("CLI_SHARED", "1"),
    ("BUILD_LIB_SHARED", "1"),
]

libraries = []
if sys.platform == "win32":
    libraries.append("ws2_32")

ext = Extension(
    "openlibcli.libopenlibcli",
    sources=HELPER_SOURCES,
    define_macros=define_macros,
    libraries=libraries,
)

setup(
    ext_modules=[ext],
    cmdclass={"build_ext": BuildExt, "bdist_wheel": BdistWheel, "sdist": Sdist},
)
