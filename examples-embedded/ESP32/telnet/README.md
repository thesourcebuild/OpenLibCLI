# ESP32 Telnet Demo

This directory contains the ESP32 telnet (WiFi) demo for OpenLibCLI.

## Table of Contents

- [Target](#target)
- [Development Environment](#development-environment)
- [Usage](#usage)
- [Notes](#notes)

## Target

- Board: ESP32 / ESP32-S3 / ESP32-C3 / ESP32-C6 with >=4MB flash (a target with WiFi: ESP32-H2 has none, and the build stops with an error on such a target)
- Transport: Telnet over WiFi (BSD sockets via lwIP)

## Development Environment

- SDK: ESP-IDF 6.1
- Framework: ESP-IDF CMake build system
- Flashing: `idf.py flash` or `esptool.py`

## Usage

Select your target, copy `main/wifi_credentials.example.h` to `main/wifi_credentials.h` and set
your WiFi SSID and password there. git ignores `wifi_credentials.h`, so your network never
reaches a commit; without it the build stops with an `#error` saying so.

```c
#define CLI_WIFI_SSID     "your-ssid"
#define CLI_WIFI_PASSWORD "your-password"
```

Build and flash:

```
idf.py build
idf.py flash monitor
```

OpenLibCLI's folder builds this example too, with its CMake preset (ESP-IDF 6): `idf.py --preset esp32-telnet build`, see [Building from OpenLibCLI's folder](../../README.md#building-from-openlibclis-folder).

Watch the serial output for the assigned IP, then connect via telnet:

```
telnet 192.168.x.x 2323
```

The CLI will negotiate telnet options (ECHO, SGA, NAWS) automatically. The Telnet protocol and the sockets are OpenTelnet's (its ESP-IDF component `otelnet`, from the repository's `libs/opentelnet`, a git submodule); `libs/cli_transport_telnet` makes the connection the session's transport.

### WiFi

The connection is kept by [OpenWiFiLink](https://github.com/thesourcebuild/OpenWiFiLink)
(the git submodule `libs/openwifilink`: clone with `--recurse-submodules`, or run
`git submodule update --init`), whose ESP-IDF component (`ports/esp_idf/owlink`)
this project adds through `EXTRA_COMPONENT_DIRS`, running in its own task. The serial output shows each of its
events, for example `WIFI FAILED reason=AUTH_FAILED code=202 retry_ms=1430`:

- a failed join is retried after 1, 2, 4, 8, 16, then 30 s (each ±50 %); the Telnet server
  listens from boot and prints its address once connected;
- after five failures that a restart can help with (timeouts, a driver error), the WiFi
  driver is stopped and started. A wrong password or a missing access point never
  restarts anything;
- the WiFi configuration is kept in RAM: joining never writes NVS (the driver itself still
  uses NVS, so `nvs_flash_init()` stays);
- on ESP32 any WiFi drop ends an open Telnet session (a disconnect clears the address,
  which aborts the connections bound to it); reconnect once `show wifi` says `CONNECTED`.

`show wifi` prints the state and how long it has been in it, the SSID, address, signal
strength and channel, the last failure with a hint, the join counters, disconnects and
radio restarts, and the time to the next retry. The password is never printed.

Add `CLI_LOOP_TRACE=1` to `target_compile_definitions` in `main/CMakeLists.txt` to time the
session loop and the manager on the serial monitor: every 5 s the slowest time of each part
(`owlink_poll()` in the manager's task; the pass, `cli_demo_poll()`, the checks and the 10 ms
wait in the session loop), and at once any pass or poll of 20 ms or more
(`CLI_LOOP_TRACE_PERIOD_MS`, `CLI_LOOP_TRACE_SLOW_US`).

## Notes

The CLI runs in the main task. `sdkconfig.defaults` sets its stack to 6144 bytes (the ESP-IDF default, 3584, is too small for a command that prints with this demo's buffers). The defaults apply when `sdkconfig` is created: after updating from an older version, delete `sdkconfig`, or set "Main task stack size" in `menuconfig`.

The built-in LED type and GPIO default to the target chip's common dev board (override via menuconfig, "OpenLibCLI Telnet Demo Configuration"): a plain LED on GPIO2 on ESP32, a WS2812 RGB LED on GPIO8 on ESP32-C3/C6 and on GPIO48 on ESP32-S3 (GPIO38 on ESP32-S3-DevKitC-1 v1.1 boards: set it). `led on` lights it (a dim white on an RGB LED) and `led off` switches it off; it keeps its state from one session to the next. The RGB LED is driven through the RMT peripheral with the `espressif/led_strip` component, which the ESP-IDF Component Manager downloads on the first build (declared in `main/idf_component.yml`). If the LED cannot be set up, `led` reports that it is not available. The server uses BSD sockets (lwIP via ESP-IDF) and serves one telnet client at a time: a client that connects while a session runs is disconnected at once (the Pico W and Arduino demos instead let it take over from a session whose client has gone). `exit` / `quit` and 60 s of inactivity restart the login on the same connection. The Telnet protocol, its negotiation and 0xFF escaping included, is OpenTelnet's, as in the Pico W and Arduino demos.
