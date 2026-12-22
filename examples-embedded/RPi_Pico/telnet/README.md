# RPi Pico Telnet Demo

This directory contains the Raspberry Pi Pico W / Pico 2 W telnet demo for OpenLibCLI.

## Table of Contents

- [Target](#target)
- [Development Environment](#development-environment)
- [Usage](#usage)
- [Notes](#notes)

## Target

- Board: Raspberry Pi Pico W / Pico 2 W with RAM=264KB, ROM(Flash)=2MB
- Transport: Telnet over WiFi (lwIP raw TCP API)

## Development Environment

- SDK: Raspberry Pi Pico SDK 2.3.0
- Toolchain: ARM GCC 15.2 Rel1
- IDE: VS Code with Raspberry Pi Pico extension
- Flashing: picotool 2.3.0 (UF2 / `picotool load`)

## Usage

The board is set to `pico_w` in `CMakeLists.txt`. For Pico 2 W, change to `pico2_w`.

Copy `wifi_credentials.example.h` to `wifi_credentials.h` and set your WiFi SSID and password
there. git ignores `wifi_credentials.h`, so your network never reaches a commit; without it the
build stops with an `#error` saying so.

```c
#define CLI_WIFI_SSID     "your-ssid"
#define CLI_WIFI_PASSWORD "your-password"
```

Configure and build:

```
mkdir build && cd build
cmake .. -G "NMake Makefiles"
nmake
```

Flash (hold BOOTSEL or use picotool):

```
picotool load build\openlibcli_telnet.uf2 -fx
```

or, in `build`, `nmake openlibcli_telnet_load`, which does the same. OpenLibCLI's folder builds this example too, with its CMake presets: see [Building from OpenLibCLI's folder](../../README.md#building-from-openlibclis-folder).

Open a serial monitor (115200 baud) to see the assigned IP address, then connect via telnet:

```
telnet 192.168.100.24 2323
```

The CLI will negotiate telnet options (ECHO, SGA, NAWS) automatically. The Telnet protocol and the connection are OpenTelnet's (its Pico SDK library `otelnet_pico_w`, from the repository's `libs/opentelnet`, a git submodule, with its one-session server); `libs/cli_transport_telnet` makes the connection the session's transport.

### WiFi

The connection is kept by [OpenWiFiLink](https://github.com/thesourcebuild/OpenWiFiLink)
(the git submodule `libs/openwifilink`: clone with `--recurse-submodules`, or run
`git submodule update --init`) and its Pico SDK port. The serial monitor shows each of its events, for example
`WIFI FAILED reason=AUTH_FAILED code=-3 retry_ms=1430`:

- a failed join is retried after 1, 2, 4, 8, 16, then 30 s (each ±50 %);
- a short interruption is handled by the chip's own rejoin, and the Telnet session stays;
- after five failures that a restart can help with (timeouts, a driver error), the radio
  chip is power-cycled. That ends an open Telnet session; the LED, which is on the chip,
  is set again. A wrong password or a missing access point never restarts anything.

`show wifi` prints the state and how long it has been in it, the SSID, address and signal
strength, the last failure with a hint (check the password, or the access point), the join
counters, disconnects and radio restarts, and the time to the next retry. The password is
never printed.

Set `CLI_WIFI_DIAG=1` (`target_compile_definitions(openlibcli_telnet PRIVATE CLI_WIFI_DIAG=1)`) to
also log every WiFi event while not joined, and the access point's channel, signal and
security once joined.

Set `CLI_LOOP_TRACE=1` the same way to time the main loop on the USB serial port: every 5 s
the slowest time of each part (`owlink_poll()`, `cli_task()` with `cli_demo_poll()`,
`cyw43_arch_poll()`), and at once any pass of 20 ms or more with its parts
(`CLI_LOOP_TRACE_PERIOD_MS`, `CLI_LOOP_TRACE_SLOW_US`).

## Notes

The project uses the lwIP **raw TCP callback API** (not BSD sockets) because the Pico SDK's `pico_lwip_nosys` is compiled with `NO_SYS=1`, which is incompatible with the socket/sequential API. OpenTelnet's Pico W port does the network side: its `tcp_recv` callback only queues the received data, OpenTelnet decodes the Telnet commands as the CLI reads (it negotiates ECHO, SGA and NAWS and refuses the other options, LINEMODE among them), and the receive window reopens as the data is taken. The server serves one client at a time: a client that connects while a session runs waits up to 2 s while the session's client is probed with a Telnet NOP. A client that has dropped the connection answers with a reset, its session ends and the waiting client takes over; otherwise the waiting client is turned away. `exit` / `quit` and 60 s of inactivity restart the login on the same connection.
