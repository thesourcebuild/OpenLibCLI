# OpenLibCLI Embedded Demos

Embedded platform demos for [OpenLibCLI](../README.md) — a modern, pure-C99, 100% static-allocation CLI engine for desktop and embedded systems.

The ESP32, RPi Pico and STM32 projects build the engine from this repository's [`cli/`](../cli). The Arduino library carries its own copy in `Arduino/OpenLibCLI/src/`, kept in sync by [`scripts/package-helpers/sync_arduino_lib.ps1`](../scripts/package-helpers/sync_arduino_lib.ps1) (or `.sh`), so it can be installed on its own. Run it before committing a change to `cli/`, the `version` file or the WiFi connection manager; [`scripts/diagnostics/check_arduino_sync.py`](../scripts/diagnostics/check_arduino_sync.py) tells whether the copy is current.

The Telnet demos keep their WiFi connection with [wifi_conn_mgr](https://github.com/thesourcebuild/wifi_conn_mgr), a separate library in `libs/wifi_conn_mgr` (a git submodule); `show wifi` comes from [`libs/wifi_conn_mgr_cli`](libs/wifi_conn_mgr_cli). Clone with `git clone --recurse-submodules`, or run `git submodule update --init` in an existing clone. A **Download ZIP** of this repository doesn't include the submodule: the Telnet demos need `libs/wifi_conn_mgr` fetched separately.

## Table of Contents

- [Examples](#examples)
- [Demos](#demos)
- [Building from OpenLibCLI's folder](#building-from-openlibclis-folder)
- [License](#license)

## Examples

| Platform | Status | Transports | IDE/Framework |
|---|---|---|---|
| **Arduino** | Complete | Serial (UART), Telnet (WiFi) | Arduino IDE, PlatformIO |
| **STM32** (STM32F103RB) | Complete | Serial (UART) | STM32CubeIDE, Make, CMake, Keil, IAR |
| **ESP32** | Complete | Serial (UART, USB-Serial/JTAG), Telnet (WiFi) | ESP-IDF |
| **RPi Pico** | Complete | Serial (USB CDC), Telnet (WiFi) | Pico SDK |

## Demos

### Arduino (`Arduino/OpenLibCLI/`)

Two example sketches packaged as a proper Arduino library:

- **`examples/serial/`** — CLI over Arduino Serial (UART) at 115200 baud
- **`examples/telnet/`** — CLI over WiFi Telnet (port 2323) with IAC negotiation, on an ESP32 (Arduino ESP32 core 3.0 or later), a Pico W / Pico 2 W (arduino-pico) or an UNO R4 WiFi. The WiFi connection is kept by [`libs/wifi_conn_mgr`](libs/wifi_conn_mgr) (copied into the sketch's `src/wifi_conn_mgr/` by `sync_arduino_lib.ps1`, with `show wifi`): retries back off from 1 s to 30 s with jitter, repeated failures restart the radio, and `show wifi` shows the state, the last failure with a hint, and the counters.

Commands: `exit`, `help`, `history`, `clear`, `show version`, `led <on|off>`, `reboot`, `calc` submenu, `arith` sub-submenu, `add <a> <b>`, `sub <a> <b>`. Features: banner/MOTD, auth (admin/admin, enable secret), idle timeout, tab-completion, ANSI support toggle.

Install via Arduino IDE (ZIP import) or PlatformIO (`library.json` / `platformio.ini`).

### STM32 (`STM32/serial/`)

STM32CubeMX project targeting the **Nucleo-F103RB** board with RAM=20KB, ROM(Flash)=64KB/128KB, LED on PA5 (built-in). It builds the engine with its embedded profile: the project defines `CLI_BUILD_CONFIG_HEADER_ENABLED`, and `Core/Inc/cli_config.h` includes `cli/config/cli_embedded_config.h`. Supports multiple build systems:

- **Make** (`arm-none-eabi-gcc`, `-specs=nano.specs`)
- **CMake** (GCC ARM / Clang ARM toolchains)
- **Keil MDK-ARM** (`MDK-ARM/`)
- **IAR Embedded Workbench** (`EWARM/`)
- **STM32CubeIDE** (`.project`, `.cproject`)

### ESP32 (`ESP32/`)

Native ESP-IDF projects (`idf.py`, or VS Code with the ESP-IDF extension):

- **`serial/`** — CLI on the ESP-IDF console port: a UART (UART0 at 115200 baud by default) or the USB-Serial/JTAG port. Any ESP-IDF target (ESP32, ESP32-C3, ESP32-S3, ESP32-C6, …).
- **`telnet/`** — CLI over WiFi Telnet (port 2323) with BSD sockets (lwIP), one client at a time. Targets with WiFi (not ESP32-H2); the network is set in `main/wifi_credentials.h`, a copy of `main/wifi_credentials.example.h` that git ignores. The WiFi connection is kept by [`libs/wifi_conn_mgr`](libs/wifi_conn_mgr) in its own task: retries back off from 1 s to 30 s with jitter, repeated failures restart the radio, and the configuration stays in RAM (no NVS writes). `show wifi` shows the state, the last failure with a hint, and the counters.

The built-in LED (a plain LED, or a WS2812 RGB LED on the newer dev boards) is configured in `menuconfig`. See each project's README for the build and flash steps.

### RPi Pico (`RPi_Pico/`)

Native Pico SDK projects (CMake, or VS Code with the Raspberry Pi Pico extension):

- **`serial/`** — CLI over USB CDC (`stdio`) on the Pico, Pico W, Pico 2 and Pico 2 W.
- **`telnet/`** — CLI over WiFi Telnet (port 2323) with the lwIP raw TCP API, one client at a time, on the Pico W and Pico 2 W. The network is set in `wifi_credentials.h`, a copy of `wifi_credentials.example.h` that git ignores. The WiFi connection is kept by [`libs/wifi_conn_mgr`](libs/wifi_conn_mgr): retries back off from 1 s to 30 s with jitter, and repeated failures restart the radio (which ends an open Telnet session). `show wifi` shows the state, the last failure with a hint, and the counters.

They build to `openlibcli_serial.uf2` and `openlibcli_telnet.uf2`, flashed with BOOTSEL or `picotool load`. See each project's README for the board selection and build steps.

The Telnet demos (ESP32, Pico W, Arduino) share the Telnet protocol with the desktop example: it is [OpenTelnet](https://github.com/thesourcebuild/OpenTelnet) (the repository's `libs/opentelnet`, a git submodule), whose ports for each board do the network side, and `libs/cli_transport_telnet` makes its connection the session's transport. They negotiate echo, suppress-go-ahead and the window size (NAWS, passed to the line editor), and drop a client that vanished without closing (TCP keepalive; on Arduino where the board's core offers it: Pico W, ESP32) so the next one can connect. In every demo, `exit` / `quit`, and 60 s of inactivity once something was typed, start the session again at the banner and login on the same line.

## Building from OpenLibCLI's folder

Each ESP32, Pico and STM32 project builds in its own folder, as its README says. OpenLibCLI's folder builds them too, with the presets in [`CMakePresets.json`](../CMakePresets.json), each into `build/<preset>`:

| Preset | Builds |
| --- | --- |
| `esp32-serial`, `esp32-telnet` | that ESP32 example (an ESP-IDF build is one program) |
| `pico`, `pico2` | the Pico serial example, for the Pico or the Pico 2 |
| `pico-w`, `pico2-w` | the Pico serial and Telnet examples, for the Pico W or the Pico 2 W |
| `stm32-serial` | the STM32 example (Debug) |
| `desktop` | the library, the tests and the desktop examples |

- **ESP32**, in ESP-IDF 6's environment (target `esp32` unless `idf.py set-target` sets another): `idf.py --preset esp32-serial build flash monitor` (or `esp32-telnet`). Each preset has its `sdkconfig` in its build folder; the example's `sdkconfig.defaults` and `dependencies.lock` are the ones in its folder. With ESP-IDF 5, build in the example's folder.
- **Pico**: `cmake --preset pico-w && cmake --build --preset pico-w`, with the Pico SDK of `PICO_SDK_PATH` (its toolchain: `PICO_TOOLCHAIN_PATH`, or `arm-none-eabi-gcc` on the PATH), or else the SDK and toolchain the Raspberry Pi Pico VS Code extension installs. The programs are `build/<preset>/examples-embedded/RPi_Pico/<example>/openlibcli_<example>.uf2`. Building `openlibcli_<example>_load` (`cmake --build --preset pico-w --target openlibcli_telnet_load`) loads one onto the board with picotool and starts it: the board in BOOTSEL mode (hold BOOTSEL while plugging it in), or running one of these examples.
- **STM32**: `cmake --preset stm32-serial && cmake --build --preset stm32-serial`, with `arm-none-eabi-gcc` on the PATH (STM32CubeCLT's, or another Arm GNU toolchain). The program is `build/stm32-serial/examples-embedded/STM32/serial/OpenLibCLI.elf`.

### In VS Code

- **Desktop, Pico and STM32**, with CMake Tools: open OpenLibCLI's folder and pick the preset. The Pico presets' `openlibcli_<example>_load` targets load the program.
- **ESP32**, with Espressif's ESP-IDF extension: open OpenLibCLI's folder. The extension lists the presets as its project configurations: *ESP-IDF: Select Project Configuration* picks *ESP32: serial* or *ESP32: Telnet* (the other presets stop the build with a message). Build, Flash, Monitor, Set Espressif Device Target and the SDK Configuration Editor then work on that example. The configuration reaches `idf.py` from ESP-IDF 6.0 on; with ESP-IDF 5, open the example's folder instead.
- **Pico**, with Raspberry Pi's Pico extension, and **STM32**, with ST's STM32Cube extension: each works on one project per folder, so open the example's folder (`RPi_Pico/serial`, `RPi_Pico/telnet`, `STM32/serial`).

## Contributions

Contributions of all sizes are warmly welcome!. Please feel free to:

- Report issues using [the issue guide](../docs/create_a_issue.md)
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
