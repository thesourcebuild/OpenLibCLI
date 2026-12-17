# Diagnostics

Tools that check the repository or measure what OpenLibCLI costs on a small MCU. They are
not part of the library or of any build. Run the AVR tools by hand after a change that may
affect RAM or flash; CI runs `check_arduino_sync.py` on every push.

| File | Purpose |
| --- | --- |
| `avr_mem_stats.ps1` | Builds a minimal AVR serial firmware and reports its RAM and flash use |
| `avr_size_probe.c` | Holds one object of each library type, so `avr-nm` shows their sizes |
| `cli_serial.c`, `cli_serial.h` | Serial CLI application linked by `avr_mem_stats.ps1` (setup, poll, shutdown) |
| `check_arduino_sync.py` | Checks that the Arduino library's copies (its `src/`, the Telnet sketch's `src/`) and every version record match their sources |

## check_arduino_sync.py

Requirements: Python 3. No arguments:

```sh
python scripts/diagnostics/check_arduino_sync.py
```

It compares, after line-ending normalisation:

- `examples-embedded/Arduino/OpenLibCLI/src/` with `cli/`, where `config/cli_config.h` must
  be `cli/config/cli_embedded_config.h` and `config/cli_embedded_config.h` must be absent
  (the config swap);
- the Telnet sketch's `src/` with the `openwifilink` submodule's `src/` and the two
  `libs/owlink_cli` files, and nothing else;
- `cli/cli_version.h`, the root `library.properties` and `library.json`, and the Arduino library's
  `library.properties` and `library.json` with the `version` file.

It lists every difference and exits with 1, or prints "in sync" and exits with 0. CI runs
it on every push. `scripts/package-helpers/sync_arduino_lib.ps1` (or `.sh`) makes the copies
and ends by running it.

## avr_mem_stats.ps1

Requirements: Windows PowerShell or PowerShell 7, and the `avr-gcc` of the Arduino AVR
core (installed by the Arduino IDE or `arduino-cli core install arduino:avr`). The
script finds it under `%LOCALAPPDATA%\Arduino15\packages`.

```powershell
./scripts/diagnostics/avr_mem_stats.ps1                     # ATmega328P (Uno): 2 KB SRAM, 32 KB flash
./scripts/diagnostics/avr_mem_stats.ps1 -Mcu atmega2560 -SramBytes 8192 -FlashBytes 262144
./scripts/diagnostics/avr_mem_stats.ps1 -TopAll             # every symbol, not only the largest 20
Get-Help ./scripts/diagnostics/avr_mem_stats.ps1 -Detailed  # all parameters
```

What it does:

1. Compiles `avr_size_probe.c`, `cli_serial.c`, `examples/shared/cli_demo_setup.c` and
   `cli/utils/cli_args_parse.c` with `-Os` and the AVR profile of
   `cli/config/cli_embedded_config.h`. On Arduino (`ARDUINO` defined) `cli_serial.c`
   includes `cli/cli.c` itself, so the engine is compiled as part of it.
2. Links them with a stub transport (no real UART) and `--gc-sections` into
   `build/avr_cli_serial_app.elf`.
3. Prints:
   - the sizes of `cli_struct_t`, `cli_cmd_struct_t` and the command pool;
   - static RAM (`.data` + `.bss`) and flash (`.text` + `.data`) of the firmware, as a
     share of `-SramBytes` / `-FlashBytes`;
   - the largest RAM and flash symbols.

The figures are for the library with the demo's commands. The stack, and the heap that
the library never uses, come on top of the static RAM.
