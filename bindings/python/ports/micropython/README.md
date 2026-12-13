# OpenLibCLI — MicroPython port

Host interactive CLI sessions over UART, USB CDC, or TCP on any MicroPython
board (RP2040, ESP32, STM32, etc.). The engine is this repository's
[`cli/`](../../../../cli); both forms below compile it.

| Form | How it gets on the board | Notes |
|------|--------------------------|-------|
| **Firmware module** (`USER_C_MODULES`) | Built into the MicroPython firmware | Recommended |
| **Native module** (`natmod/`, `.mpy`) | Copy one `.mpy` file, no firmware rebuild | Python exceptions in callbacks end the session (see below) |

---

## Usage

```python
import sys
import openlibcli

class SerialTransport:
    def available(self):          # bytes waiting (any positive count), 0 for none, < 0 on error
        ...
    def read(self):               # one byte, 0..255; called only after available() > 0
        ...
    def write(self, data):        # data is bytes; return the count written (or None: all)
        return sys.stdout.buffer.write(data)

def show_version(session, cmd, argc, argv):    # argv[0] is the command word
    session.cli_println("OpenLibCLI Library version: " + openlibcli.ENGINE_VERSION)

s = openlibcli.Session("mycli", SerialTransport(), 64)     # hostname, transport, command pool size
s.cli_add_builtin_commands()
show = s.cli_add_command(openlibcli.CLI_CMD_ROOT, "show", None,          # None: a submenu
                         openlibcli.PRIV_USER, openlibcli.MODE_ANY, "Show information")
s.cli_add_command(show, "version", show_version,
                  openlibcli.PRIV_USER, openlibcli.MODE_ANY, "Show software version")
s.cli_start()

while True:
    if s.cli_session_engine() != openlibcli.CLI_OK:
        s.cli_start()       # a serial line cannot reconnect: start again at the banner
```

- `exit` and `quit` start the session again at the banner and login (`RESET_SESSION`): a
  serial line is never closed. Change it with `cli_set_exit_root_policy()` /
  `cli_set_quit_policy()`.

- `write()` receives `bytes`: the engine may cut a long line inside a UTF-8 character, which a
  `str` could not hold.
- A command handler returns an int (`CLI_OK`, `CLI_ERR`, …) or `None` (`CLI_OK`).
- Every command keeps its own handler, also commands with the same name under different
  parents (`show interface` / `debug interface`).
- Methods: `cli_start`, `cli_session_engine`, `cli_done` / `cli_free`,
  `cli_get_session_state`, `cli_add_builtin_commands`,
  `cli_add_command(parent, name, handler, privilege, mode, help)`, `cli_print` / `cli_write`,
  `cli_println`, `cli_error`, `cli_set_hostname`, `cli_set_banner`, `cli_set_enable_secret`,
  `cli_set_mode_name`, `cli_set_idle_timeout`, `cli_set_idle_timeout_mode`,
  `cli_set_exit_root_policy`, `cli_set_quit_policy`, `cli_set_ansi_supported`,
  `cli_set_terminal_width` / `cli_get_terminal_width`, `cli_set_periodic_cb`,
  `cli_set_periodic_interval`, `cli_set_userdata` / `cli_get_userdata`, `cli_add_user`,
  `cli_require_authorization`, `cli_set_auth_failure_mode`, `cli_set_mode`,
  `cli_set_privilege`, `cli_get_mode`. Setters return the engine's result code.
- Constants: `CLI_OK`, `CLI_ERR`, `CLI_ERR_QUIT`, `CLI_ERR_AUTH`, `CLI_CMD_ROOT`,
  `CLI_CMD_BUILTIN`, `CLI_CMD_INVALID`, `PRIV_USER`, `PRIV_PRIVILEGED`, `MODE_ANY`,
  `MODE_EXEC`, `MODE_ENABLE`, `MODE_CONFIG`, `MODE_USER_BASE`, `SESSION_INIT` /
  `SESSION_SHOW_BANNER` / `SESSION_RUN` / `SESSION_STOP`, `EXIT_ROOT_POLICY_*` and
  `QUIT_POLICY_*` (`CLOSE_SESSION`, `RESET_SESSION`, `IGNORE`), `IDLE_TIMEOUT_MODE_*` (`CLOSE`, `RESET_SESSION`, `IGNORE`),
  `AUTH_FAILURE_MODE_CLOSE` / `AUTH_FAILURE_MODE_LOCKOUT`; `ENGINE_VERSION` is the engine's
  version.

**Exceptions.** In the firmware module, an exception raised in a transport method, a command
handler or the periodic callback is raised from the call that ran the engine
(`cli_session_engine()`, `cli_start()`, `cli_println()`, …); the engine itself sees an error
result and stays consistent. A native module cannot catch exceptions (MicroPython's dynamic
runtime has no `nlr_push()`): there the exception unwinds through the engine and leaves that
engine call unfinished — end the session (`cli_done()`) after one.

### Demos

Each folder of [`examples-micropython/`](../../examples-micropython) is a complete example:
copy its two files to the board and run the `openlibcli_*.py` one. Both have commands such as
`hostname`, `show`, `led`, `calc` and `reboot`. The steps, with mpremote, are in
[`examples-micropython/README.md`](../../examples-micropython/README.md).

| Folder | Transport | Connect with |
|--------|-----------|--------------|
| [`serial/`](../../examples-micropython/serial) | `cli_transport_serial.py`: the serial console (USB CDC or UART), MicroPython's stdin and stdout | A serial terminal at 115200 baud |
| [`telnet/`](../../examples-micropython/telnet) | `cli_transport_telnet.py`: Telnet over WiFi (Pico W, Pico 2 W, ESP32) or the unix port's network, with the Telnet protocol, [OpenTelnet](https://github.com/thesourcebuild/OpenTelnet)'s `otelnet` package and `otelnet_port_mp.py` (from the submodule `libs/opentelnet`), and the WiFi connection manager `wifi_conn_mgr.py` (from the [wifi_conn_mgr](https://github.com/thesourcebuild/wifi_conn_mgr) submodule); set `WIFI_SSID` and `WIFI_PASSWORD` in `openlibcli_telnet.py` | `telnet <board address> 2323` |

Like the C embedded demos, both start the session again on `exit`, `quit` and the idle
timeout, and lock the input after failed logins (`AUTH_FAILURE_MODE_LOCKOUT`). Between keys
they wait for input (`select.poll`) instead of spinning.

- **Serial:** a session that ends starts again at the banner. Ctrl+C stays MicroPython's: it
  ends the program and gives the REPL back (mpremote and Thonny rely on it);
  `micropython.kbd_intr(-1)` passes it to the CLI instead.
- **Telnet:** one client at a time; a client that connects while a session runs is turned
  away. A client that goes silent is probed with Telnet NOPs, so a dead connection ends its
  session. `wifi_conn_mgr.py` keeps the WiFi connection (retries with backoff, radio restart
  after repeated failures, `show wifi`); see the
  [examples README](../../examples-micropython/README.md#3-telnet-example-wifi-boards).

---

## Firmware module (`USER_C_MODULES`)

| Path | Purpose |
|------|---------|
| `micropython.cmake` | Lists the modules in this folder for CMake-based ports |
| `openlibcli/micropython.mk` | Build rules for Makefile-based ports (`unix`, `windows`, `stm32`) |
| `openlibcli/micropython.cmake` | Build rules for CMake-based ports (`rp2`, `esp32`) |
| `openlibcli/modopenlibcli.c` | The module: `Session` type and constants |
| `tests/test_openlibcli.py` | Module tests, run with a MicroPython that has the module |
| `tests/test_telnet_transport.py` | Tests of the example Telnet transport over OpenTelnet (a port with sockets: unix) |

The Telnet protocol is [OpenTelnet](https://github.com/thesourcebuild/OpenTelnet) (the repository's `libs/opentelnet`, a git submodule), whose own tests cover it, MicroPython included.

The WiFi manager's tests are in the [wifi_conn_mgr](https://github.com/thesourcebuild/wifi_conn_mgr) library, with the manager.

### Building

The builds need the **MicroPython source**: a release's source package from
[micropython.org/download](https://micropython.org/download/) (`micropython-<version>.tar.xz`,
verified with 1.29.0), extracted anywhere, or a git clone with its submodules. The build
scripts take its folder as their first argument and only read it. The builds go to `build/`
in this folder (git-ignored), by build host and MicroPython version, for example
`build/linux/micropython-1.29.0/`. Each also builds its own `mpy-cross` there, which
MicroPython would otherwise build in its own tree.

MicroPython builds its firmware on Linux, so on Windows the rp2 build runs in WSL:

```bash
# Linux / WSL: build/linux/micropython-1.29.0/rp2-RPI_PICO_W/firmware.uf2
scripts/build_micropython_rp2.sh ~/micropython-1.29.0 RPI_PICO_W
```

```bat
:: Windows: the same build, run in WSL
scripts\build_micropython_rp2.bat C:\micropython\micropython-1.29.0 RPI_PICO_W
```

It needs a C and C++ compiler, make, CMake, Python 3 and the Arm GNU Toolchain with newlib. On
Ubuntu / WSL:

```bash
sudo apt install build-essential cmake python3 git gcc-arm-none-eabi libnewlib-arm-none-eabi \
     libstdc++-arm-none-eabi-newlib
```

Verified on Ubuntu 24.04 (WSL) with arm-none-eabi-gcc 13.2.1 and CMake 3.28.3. The first build
of a MicroPython version also fetches (with git, so it needs network access) and builds the
picotool release its Pico SDK names, in the build folder: the Pico SDK building its own would
touch `ports/rp2/CMakeLists.txt` in the MicroPython tree.

For another port, keep the build out of the MicroPython tree the same way: the port's build
folder elsewhere (`BUILD=<folder>`, or CMake's `-B <folder>`), an `mpy-cross` built elsewhere
(`make -C micropython/mpy-cross BUILD=<folder>`, passed as `MICROPY_MPYCROSS`) and
`PYTHONDONTWRITEBYTECODE=1`. Make-based ports take this folder as `USER_C_MODULES`,
CMake-based ones its `micropython.cmake`:

```bash
# Makefile port (STM32)
export PYTHONDONTWRITEBYTECODE=1
make -C micropython/mpy-cross BUILD=/path/to/build/mpy-cross
make -C micropython/ports/stm32 BOARD=PYBV11 BUILD=/path/to/build/stm32 \
     MICROPY_MPYCROSS=/path/to/build/mpy-cross/mpy-cross \
     USER_C_MODULES=/path/to/OpenLibCLI/bindings/python/ports/micropython
```

(The ESP32 port's build also writes into its own folder: ESP-IDF's component manager keeps
its downloads and lock file there.)

### Testing

Build MicroPython's unix (or Windows) port with the module and run the tests. The Windows
port has no sockets, so it skips the Telnet transport tests:

```bash
# Linux / WSL (gcc, make, python3); in WSL a folder on drive C: is /mnt/c/...
scripts/build_micropython_unix.sh ~/micropython-1.29.0
cd ports/micropython/tests
../build/linux/micropython-1.29.0/unix/micropython test_openlibcli.py
../build/linux/micropython-1.29.0/unix/micropython test_telnet_transport.py
```

```bat
:: Windows (MinGW-w64: gcc and mingw32-make on PATH, and Python 3)
scripts\build_micropython_windows.bat C:\micropython\micropython-1.29.0
cd ports\micropython\tests
..\build\win32\micropython-1.29.0\windows\micropython.exe test_openlibcli.py
```

---

## Native module (`natmod/`, `.mpy`)

Copy a single `.mpy` file to the board — **no firmware rebuild needed**:

```bash
mpremote cp ports/micropython/natmod/dist/openlibcli-armv6m.mpy :openlibcli.mpy
mpremote run ports/micropython/natmod/examples/basic.py
```

| File | Architecture | CPUs (examples) |
|------|--------------|-----------------|
| `openlibcli-armv6m.mpy` | `armv6m` | Cortex-M0/M0+ (RP2040: Pico, Pico W; STM32F0/G0/L0); also the RP2350's Arm firmware (Pico 2, Pico 2 W) |
| `openlibcli-armv7m.mpy` | `armv7m` | Cortex-M3 (STM32L1) |
| `openlibcli-armv7emsp.mpy` | `armv7emsp` | Cortex-M4F, Cortex-M33 and Cortex-M7 with a single-precision FPU (STM32F4, G4, L4, WB, H5, U5, F72x to F75x, H723) |
| `openlibcli-armv7emdp.mpy` | `armv7emdp` | Cortex-M7 with a double-precision FPU (STM32F765/F767/F769, H743/H747/H750/H753, H7A3/H7B3) |

The `.mpy` files are build output (`natmod/dist/`, git-ignored): build them for the
MicroPython release your board runs (see [Building](#building-1)). Which file fits which
board, by board family (Raspberry Pi Pico, ESP32, STM32):
[examples-micropython/README.md](../../examples-micropython/README.md).

### Requirements

**On the board**

- MicroPython on an **ARM Cortex-M** board whose firmware can import native `.mpy` code
  (the `rp2` and `stm32` ports can, except a few small STM32 boards whose firmware leaves
  native code out). Use the file for the architecture the firmware reports, with two
  exceptions: the RP2350's firmware reports `armv7emsp` but passes floating-point values the
  `softfp` way, which the hard-float `armv7emsp` file does not match, so it takes `armv6m`;
  and `armv7em` (a Cortex-M4 without FPU) takes `armv7m`.

  ```python
  import sys
  arch = [None, 'x86', 'x64', 'armv6', 'armv6m', 'armv7m', 'armv7em', 'armv7emsp', 'armv7emdp',
          'xtensa', 'xtensawin', 'rv32imc', 'rv64imc'][(sys.implementation._mpy >> 10) & 0x0F]
  print(arch)
  ```

- The **same MicroPython release** as the source the `.mpy` was built from. A
  native `.mpy` must match the firmware's `.mpy` version and sub-version (6.3 for v1.23 and
  later), or the import fails with `ValueError: incompatible .mpy file`; and it calls the
  firmware through the function table MicroPython exports to native modules, which only a
  build from the same release is sure to match.

**On the build machine**

- **Linux, or WSL on Windows** (`scripts\build_natmod.ps1` runs the build there): the natmod's C
  library, picolibc, is built on Linux.
- `arm-none-eabi-gcc`, `make`, `meson`, `ninja`, `curl`, `xz` and Python 3 with `venv`. On
  Ubuntu / WSL:

  ```bash
  sudo apt install gcc-arm-none-eabi make meson ninja-build curl xz-utils python3-venv
  ```

  Verified with arm-none-eabi-gcc 13.2.1, meson 1.3.2 and ninja 1.11.1.
- The **MicroPython source** of the release the board runs: its source package from
  [micropython.org/download](https://micropython.org/download/), extracted, or a git clone of
  it. It is only read.
- **Network access on the first build**: the picolibc 1.8.6 source (checksum-verified) and the
  `pyelftools` and `ar` Python packages that MicroPython's natmod linker (`tools/mpy_ld.py`)
  needs.
- Not the `picolibc-arm-none-eabi` package: that picolibc keeps `errno` in thread-local
  storage, which the natmod linker cannot link (MicroPython's natmod documentation notes the
  same).

### Limitations

- **A Python exception in a callback ends the session.** A native module cannot catch Python
  exceptions (MicroPython's dynamic runtime has no `nlr_push()`). An exception raised in a
  transport method, a command handler or the periodic callback — `KeyboardInterrupt` (Ctrl+C)
  included — unwinds through the engine and leaves that engine call unfinished: call
  `cli_done()` and start a new `Session` after one. The firmware module catches them, keeps the
  engine consistent and raises them once the engine call returns.
- **ARM Cortex-M only.** Not built for ESP32 / ESP32-S3 (`xtensawin`), ESP8266 (`xtensa`) or
  RISC-V boards such as ESP32-C3 / C6 (`rv32imc`): use the firmware module there.
- **Tied to one MicroPython release.** Rebuild the `.mpy` files when the board's firmware
  changes release (see Requirements).
- **Smaller buffers than the firmware module**, to keep stack use low in native code: a printed
  line is cut at 127 characters (`CLI_MAX_OUTPUT_BUF=128`), the hostname is at most 31
  characters (`CLI_MAX_PROMPT_LEN=32`), a mode name at most 15 (`CLI_MAX_MODE_NAME_LEN=16`)
  and the banner at most 127 (`CLI_MAX_BANNER_LEN=128`).

### Building

A native module links its own C library. The engine's number parsing (`strtod`, `strtoll`,
`sscanf`, …) needs one that does not allocate, picolibc, and MicroPython's natmod linker
(`mpy_ld`) cannot link thread-local data, so picolibc is built for the natmod without
thread-local storage (one of its supported configurations). See
[Requirements](#requirements) for what the build needs.

```bash
# Linux / WSL
scripts/build_natmod.sh ~/micropython-1.29.0 armv6m     # or armv7m, armv7emsp, armv7emdp
scripts/build_natmod.sh ~/micropython-1.29.0 arm-all    # all four, into natmod/dist/
```

```powershell
# Windows: the same build, run in WSL
scripts\build_natmod.ps1 C:\micropython\micropython-1.29.0 arm-all
```

The first build also runs `scripts/build_picolibc_natmod.sh` (picolibc 1.8.6, checksum
verified, into `natmod/picolibc/`) and creates `natmod/.venv` with the tools MicroPython's
`mpy_ld.py` needs (`pyelftools`, `ar`). Both, and the build output, are git-ignored.

### Files

| File | Role |
|------|------|
| `natmod/modopenlibcli.c` | Module entry point, `Session` type |
| `natmod/Makefile` | Build config: engine sources, picolibc, `py/dynruntime.mk` |
| `natmod/examples/basic.py` | Minimal example |
| `natmod/dist/*.mpy` | Built modules for the ARM architectures |
