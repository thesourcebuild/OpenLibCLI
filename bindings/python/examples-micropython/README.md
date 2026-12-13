# OpenLibCLI — MicroPython examples

Two examples for a MicroPython board. Each folder is one demo and its transport; copy the
folder's files to the board.

| Folder | Files | Connect with |
|--------|-------|--------------|
| [`serial/`](serial) | `openlibcli_serial.py`, `cli_transport_serial.py` | The board's USB serial port (the REPL's): mpremote's terminal, PuTTY, Tera Term, ... at 115200 baud |
| [`telnet/`](telnet) | `openlibcli_telnet.py`, `cli_transport_telnet.py`, OpenTelnet (the Telnet protocol: the `otelnet` package and `otelnet_port_mp.py`, from the [OpenTelnet](https://github.com/thesourcebuild/OpenTelnet) submodule `libs/opentelnet`), and `wifi_conn_mgr.py` from the [wifi_conn_mgr](https://github.com/thesourcebuild/wifi_conn_mgr) submodule | `telnet <board address> 2323`, for a Pico W, Pico 2 W or ESP32 board |

The commands below use [mpremote](https://docs.micropython.org/en/latest/reference/mpremote.html)
(`pip install mpremote`) and are run from `bindings/python`. With one board plugged in,
mpremote finds it; otherwise name its port, for example `mpremote connect COM12 cp ...`.

## 1. Put `openlibcli` on the board

Use one of the two forms (see [ports/micropython](../ports/micropython/README.md) for how to
build them):

- **Native module (`.mpy`)**, on the board's stock MicroPython firmware of the release the
  `.mpy` files were built for (for example 1.29.0, from
  [micropython.org/download](https://micropython.org/download/)). Copy the file for the
  board's CPU as `openlibcli.mpy` (the tables below). Arm Cortex-M boards only.
- **Firmware module**: flash a MicroPython firmware built with the module. Remove an
  `openlibcli.mpy` left on the board (`mpremote rm :openlibcli.mpy`): the firmware's module is
  the one imported anyway.

### Raspberry Pi Pico

| Board | Native module |
|-------|---------------|
| Pico, Pico W (RP2040) | `openlibcli-armv6m.mpy` |
| Pico 2, Pico 2 W (RP2350, Arm firmware) | `openlibcli-armv6m.mpy` |
| Pico 2, Pico 2 W with the RISC-V firmware | None: use the firmware module |

```bash
mpremote cp ports/micropython/natmod/dist/openlibcli-armv6m.mpy :openlibcli.mpy
```

The Pico 2's firmware reports `armv7emsp`, but it passes floating-point values the `softfp`
way, which the `armv7emsp` file (hard float) does not match; `armv6m` code runs on every
Cortex-M.

Firmware module: build it with `scripts/build_micropython_rp2.bat` (Windows) or
`scripts/build_micropython_rp2.sh` (Linux) for the board (`RPI_PICO_W`, `RPI_PICO2_W`, ...),
then hold BOOTSEL while plugging the board in and copy `firmware.uf2` to the drive that
appears.

### ESP32 and ESP8266

No native module: the `.mpy` files are built for Arm Cortex-M, and ESP boards are other
architectures (ESP32, ESP32-S2 and ESP32-S3 are Xtensa, ESP32-C3 and ESP32-C6 RISC-V, ESP8266
Xtensa). Use a firmware built with the module: MicroPython's ESP32 port with this module
(see "For another port" under [Building](../ports/micropython/README.md#building)), flashed
as that port's documentation describes.

### STM32

| STM32 family | Native module |
|--------------|---------------|
| F0, G0, L0 (Cortex-M0/M0+) | `openlibcli-armv6m.mpy` |
| L1 (Cortex-M3) | `openlibcli-armv7m.mpy` |
| F4 (pyboard v1.x), G4, L4, WB, H5, U5; F72x to F75x; H723 (single-precision FPU) | `openlibcli-armv7emsp.mpy` |
| F765, F767, F769; H743, H747, H750, H753, H7A3, H7B3; N6 (double-precision FPU) | `openlibcli-armv7emdp.mpy` |

```bash
mpremote cp ports/micropython/natmod/dist/openlibcli-armv7emsp.mpy :openlibcli.mpy
```

The firmware of some small boards leaves native code out and cannot import a `.mpy`
(`NUCLEO_F091RC`, `NUCLEO_L073RZ`, `B_L072Z_LRWAN1`, `NUCLEO_L432KC`, `NUCLEO_WL55`,
`ESPRUINO_PICO`): use the firmware module there, MicroPython's STM32 port with this module
(see "For another port" under [Building](../ports/micropython/README.md#building)).

### Check it

```bash
mpremote exec "import openlibcli; print(openlibcli.ENGINE_VERSION)"
```

## 2. Serial example

```bash
mpremote cp examples-micropython/serial/cli_transport_serial.py examples-micropython/serial/openlibcli_serial.py :
mpremote repl
```

At the `>>>` prompt, start it:

```text
>>> import openlibcli_serial
```

The CLI now runs on the REPL's serial port: type at its `Username:` prompt, not Python.

- **Ctrl+C** ends it and gives the `>>>` prompt back.
- **Ctrl+D** (soft reset), then `import openlibcli_serial` again, starts it again. A second
  import without the reset does nothing: the module is already loaded.
- **Ctrl+]** leaves mpremote.

## 3. Telnet example (WiFi boards)

1. Set `WIFI_SSID` and `WIFI_PASSWORD` in `telnet/openlibcli_telnet.py`. Do not commit them.
2. Copy the transport, OpenTelnet (the Telnet protocol it uses: the `otelnet` package without
   `port_cpython.py`, and its MicroPython port) and the WiFi manager, and run the example.
   OpenTelnet comes from the git submodule `libs/opentelnet` and the manager from
   `examples-embedded/libs/wifi_conn_mgr` (clone with `--recurse-submodules`, or run
   `git submodule update --init`):

   ```bash
   mpremote mkdir :otelnet
   mpremote cp $(ls ../../libs/opentelnet/python/otelnet/*.py | grep -v port_cpython) :otelnet/
   mpremote cp examples-micropython/telnet/cli_transport_telnet.py ../../libs/opentelnet/micropython/otelnet_port_mp.py ../../examples-embedded/libs/wifi_conn_mgr/micropython/wifi_conn_mgr.py :
   mpremote run examples-micropython/telnet/openlibcli_telnet.py
   ```

   It prints `Connecting to <ssid> ...` and `Telnet server listening on port 2323`, then
   the WiFi events (`WIFI STARTED`, `WIFI JOINING`, `WIFI CONNECTED`) and
   `WiFi connected: <address> (telnet port 2323)`.
3. From the PC: `telnet <address> 2323`. On Windows, use PuTTY in Telnet mode, or turn on the
   "Telnet Client" optional feature.

One client at a time: a client that connects while a session runs is turned away. A client
that goes silent is probed, so a dead connection ends its session.

The WiFi connection is `wifi_conn_mgr.py`'s, the MicroPython twin of the C manager the
embedded demos use, both in the [wifi_conn_mgr](https://github.com/thesourcebuild/wifi_conn_mgr)
library (whose README describes the states and the transition table). It joins, and after a failure retries with
a growing delay (1 s, doubling up to 30 s, each ±50 %). After five failures a radio restart
can help with (a timeout, a refused association), it restarts the radio, which ends the
Telnet session. It never resets the board. `show wifi` shows the state, the address, the
signal, the last failure with its code and a hint, the counters and the next retry.

- **Boards:** the cyw43 driver (Pico W, Pico 2 W) and the ESP32 port's own. Other WiFi
  drivers (NINA, ESP-Hosted) report other status codes: the example stops with a
  `ValueError` naming the driver.
- **ESP32:** the manager sets `reconnects=0`, so MicroPython doesn't reconnect by itself.
  MicroPython keeps the previous attempt's failure code, and while it shows a "no access
  point" or "wrong password" code (201, 202, 205, 210 to 212) `status()` gives that code
  instead of "connecting". So when the next attempt fails with the same one of these codes,
  the failure is reported at the 20 s join timeout instead of at once; other codes are
  reported at once.

## Start at power-up

Copy a demo as `main.py`, with its transport:

```bash
mpremote cp examples-micropython/serial/cli_transport_serial.py :
mpremote cp examples-micropython/serial/openlibcli_serial.py :main.py
```

Ctrl+C over USB still stops it and gives the REPL back (mpremote relies on that).

## Logins and commands

| User | Password | Starts in |
|------|----------|-----------|
| `admin` | `admin` | Privileged mode (`PicoCLI#`) |
| `guest` | `guest` | User mode (`PicoCLI>`); `enable` with the secret `cisco` |

Type `help` for the commands. Among them: `show version` / `counters` / `interfaces` (and
`show wifi` in the Telnet example),
`led on` / `off`, `reboot` (a demo: it reboots nothing), `configure` then `hostname <name>`,
and `calc` (user mode) then `arith` then `add 2 3` / `sub 9 4`.

`exit`, `quit` and 60 seconds without input start the session again at the banner and login,
and failed logins lock the input for a while, as on the C embedded demos.

## Without a board

Both examples also run on MicroPython's unix port built with the module
(`scripts/build_micropython_unix.sh`), the Telnet one on the PC's own network, with OpenTelnet
and the WiFi manager on its import path:

```bash
cd examples-micropython/telnet
MICROPYPATH=../../../../libs/opentelnet/python:../../../../libs/opentelnet/micropython:../../../../examples-embedded/libs/wifi_conn_mgr/micropython \
  ../../ports/micropython/build/linux/micropython-1.29.0/unix/micropython openlibcli_telnet.py
```

## Native module notes

With the `.mpy`, a printed line is cut at 127 characters, and an exception raised in a
command handler or the transport (Ctrl+C included) ends the session instead of being
caught. See [ports/micropython](../ports/micropython/README.md) for the details.
