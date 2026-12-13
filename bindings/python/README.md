# OpenLibCLI — Python Bindings

Thin [ctypes](https://docs.python.org/3/library/ctypes.html) wrapper around the
[OpenLibCLI](https://github.com/thesourcebuild/OpenLibCLI) C library.

**OpenLibCLI** — A command-line interface library written in pure C99 with 100 % static memory allocation. Runs on Windows, Linux/macOS, and MCUs (AVR, ARM, RISC-V) with any byte-stream transport (Telnet, TCP, serial, pipes, UNIX sockets, or custom).

The bindings live in the OpenLibCLI repository (`bindings/python`) and compile the
repository's engine (`cli/`): there is no separate copy of the C sources here.

## Prerequisites

- Python 3.9+
- A C compiler (MSVC / MinGW-w64 for Windows, GCC/Clang for Linux/macOS)

## Install

From a checkout of the OpenLibCLI repository:

```bash
pip install ./bindings/python
```

Or straight from GitHub:

```bash
pip install "git+https://github.com/thesourcebuild/OpenLibCLI#subdirectory=bindings/python"
```

Either way the engine is compiled from the repository's `cli/`. A source distribution
(`python -m build --sdist bindings/python`) carries the engine with it under `engine/`, so
it builds without the repository.

`openlibcli.ENGINE_VERSION` is the version of the compiled engine;
`openlibcli.__version__` is the version of this package.

## Development

Work in a virtual environment inside `bindings/python` with an editable install, which
compiles the engine next to the Python sources (`venv/` and `venv-wsl/` are git-ignored):

```bash
cd bindings/python
python -m venv venv                  # Windows: venv\Scripts\python.exe below
venv/bin/python -m pip install -e . pytest build
venv/bin/python -m pytest tests
```

On Windows with WSL, use `venv` from Windows and `venv-wsl` from WSL; each builds its own
library (`openlibcli.dll` / `libopenlibcli.so`) and they do not get in each other's way. Re-run the editable
install after a change to the engine (`cli/`) or `csrc/`.

The examples (`examples/`) import the package from `src/`, so run them with the
development environment's Python.

## Usage

Below is a basic example of how to implement a TCP socket transport and host a CLI session over telnet:

```python
import select
import socket
import openlibcli as cli
from openlibcli.transports import BaseTransport

# Define a custom transport to communicate over a TCP socket
class SocketTransport(BaseTransport):
    def __init__(self, client_socket: socket.socket) -> None:
        super().__init__()
        self.sock = client_socket

    def _available(self) -> int:
        # Anything to read? Wait up to 50 ms, so the session loop does not spin.
        readable, _, _ = select.select([self.sock], [], [], 0.05)
        return 1 if readable else 0

    def _read_into(self, buf: bytearray) -> int:
        # Called only when _available() said so. 0 (the client closed the
        # connection) ends the session.
        data = self.sock.recv(len(buf))
        buf[:len(data)] = data
        return len(data)

    def _write(self, data: bytes) -> int:
        self.sock.sendall(data)
        return len(data)

# Start a basic TCP server on port 2323
server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
server.bind(("0.0.0.0", 2323))
server.listen(1)

print("Telnet/TCP CLI Server listening on port 2323...")
print("Connect with: telnet localhost 2323")
client, addr = server.accept()
print(f"Connection from {addr}")

# Initialize the transport and session
transport = SocketTransport(client)
session = cli.Session("router", transport, cmd_pool_size=256)
session.cli_add_builtin_commands()

# Register commands: "show", then "show version" under it
@session.cli_command(name="show", help="Show information")
def cmd_show(s, cmd, argc, argv):
    s.cli_println("Show what? Try: show version")

@session.cli_command("show", "version", help="Show version")
def cmd_version(s, cmd, argc, argv):
    s.cli_println(f"OpenLibCLI Library version: {cli.ENGINE_VERSION}")

session.cli_set_enable_secret("cisco")
session.cli_set_banner("Welcome to OpenLibCLI (Python)")

# Start the session loop
session.cli_start()
try:
    session.cli_loop()
finally:
    session.cli_free()
    client.close()
    server.close()
```

A transport implements `_available()` (bytes waiting: at least 1 if any, 0 if none,
negative on error), `_read_into()` and `_write()`. Exceptions raised in a transport or in
a callback (command handler, authorization, …) are raised from the call that ran the
engine (`cli_session_engine()`, `cli_exec()`); the engine itself sees an error result,
and an authorization or enable callback that raises, or returns anything but an int,
refuses the login.

The example above is a plain TCP transport: it does no Telnet negotiation. The
[examples/](examples) directory has complete transports (how to run them:
[examples/README.md](examples/README.md)):

- **Telnet server** (Windows, Linux): [examples/win_linux/telnet](examples/win_linux/telnet).
  The Telnet protocol and the sockets are [OpenTelnet](https://github.com/thesourcebuild/OpenTelnet)'s
  Python package, `otelnet`, with its CPython port: the repository's `libs/opentelnet`, a git
  submodule (clone with `--recurse-submodules`, or run `git submodule update --init`; or
  `pip install "git+https://github.com/thesourcebuild/OpenTelnet#subdirectory=python"`). The
  MicroPython example uses OpenTelnet too. The example's transport makes the connection the
  session's transport.
  - Option negotiation (RFC 854, RFC 1143): server-side echo, suppress go-ahead, window
    width (NAWS).
  - Telnet editing commands (erase character, erase line, are you there).
  - Dead-client detection (TCP keepalive).
- **Serial** (stdin/stdout, Windows, Linux): [examples/win_linux/serial](examples/win_linux/serial).
  Uses a raw-mode POSIX terminal or a Windows console with VT100 output; pipes and files
  also work.
- **Named pipes** (Windows named pipes, POSIX FIFOs): [examples/win_linux/pipe](examples/win_linux/pipe)
- **UNIX domain socket** (Linux): [examples/linux/unix_socket](examples/linux/unix_socket)

## MicroPython

[ports/micropython](ports/micropython) builds the same engine for MicroPython boards (RP2040,
ESP32, STM32, ...):

- as a firmware module (`USER_C_MODULES`);
- as a native `.mpy` module, copied to the board without a firmware rebuild.

The board examples are in [examples-micropython](examples-micropython): `serial/` and
`telnet/`, each a transport and a demo to copy to the board (how to run them:
[examples-micropython/README.md](examples-micropython/README.md)).
Building and testing are in [its README](ports/micropython/README.md).

## Project Layout

```text
bindings/python/
├── Docs/
│   └── create_a_issue.md      How to report an issue
├── csrc/
│   └── cli_py_helper.c        Helper C functions for the binding
├── examples/                  Example servers and their transports
│   ├── linux/unix_socket/     UNIX domain socket (Linux)
│   ├── shared/                Demo commands shared by the examples
│   └── win_linux/             Windows and Linux: serial, telnet, pipe
├── examples-micropython/      MicroPython board examples
│   ├── serial/                Serial console (USB CDC, UART): transport and demo
│   └── telnet/                Telnet over WiFi: transport and demo
├── ports/micropython/         MicroPython firmware and native modules (see its README)
├── scripts/                   Build helper scripts
│   ├── build_shared_lib.*     Build the shared library by hand (.bat Windows, .sh POSIX)
│   ├── build_micropython_*    MicroPython with the module: unix, Windows, rp2 firmware
│   ├── build_natmod.*         MicroPython native module (.mpy)
│   ├── build_picolibc_natmod.sh  The native module's C library (picolibc)
│   └── micropython_version.sh    Version of a MicroPython source (for the build scripts)
├── src/openlibcli/            Python library package
│   ├── __init__.py            Public API exports
│   ├── _binding.py            Low-level ctypes glue
│   ├── session.py             Session wrapper
│   ├── version.py             The package version (from the version file)
│   ├── py.typed               Marks the package as typed (PEP 561)
│   └── transports/            Transport implementations
│       └── __init__.py        Transport base class and logic
├── tests/                     Tests (pytest)
├── LICENSE                    MIT License
├── MANIFEST.in                Files of the source distribution
├── pyproject.toml             Build system configuration
├── requirements.txt           Development install (editable)
├── setup.py                   Package build & extension setup script (engine from ../../cli)
├── version                    The package version
└── README.md                  Project documentation
```

## Contributions

Contributions of all sizes are warmly welcome! Please feel free to:

- Report issues using [the issue guide](Docs/create_a_issue.md)
- Submit pull requests
- Improve documentation
- Suggest new features
- Start a discussion

Let's make the library better for everyone.

---

## License

MIT License — see ['LICENSE'](LICENSE) file and source file headers.

---

## Author

Muhammad Hassaan Shah

- GitHub: [@thesourcebuild](https://github.com/thesourcebuild)
- Project: [github.com/thesourcebuild/OpenLibCLI](https://github.com/thesourcebuild/OpenLibCLI)
