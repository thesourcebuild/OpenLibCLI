# owlink_cli: `show wifi` for OpenLibCLI

`show wifi` prints the status lines of the
[OpenWiFiLink](https://github.com/thesourcebuild/OpenWiFiLink) library (the git submodule
`../openwifilink`, `owlink_status_lines()`): the manager's state, the connection,
the last failure with a hint, and the counters. The password is never printed. The library
itself doesn't know the CLI; this file connects the two.

The Telnet demos (ESP32, Pico W, Arduino) add it under their `show` command:

```c
cli_cmd_handle_t show = cli_register_command(cli, CLI_CMD_ROOT, "show", NULL, CLI_PRIV_USER,
                                             CLI_MODE_ANY, "Show info");
(void)owlink_cli_register(cli, show, &wifi);
```

The Arduino Telnet sketch compiles a copy, made by
`scripts/package-helpers/sync_arduino_lib.ps1` with the library's sources in the sketch's
`src/openwifilink/`. Edit here, never the copy.

## Host test

`tests/test_owlink_cli.c` runs `show wifi` in a real CLI session, with the engine from
the repository's `cli/` and a manager on a fake port. From `examples-embedded/`:

```sh
W=libs/openwifilink; G=libs/owlink_cli; E=../cli
gcc -std=gnu99 -Wall -Wextra -Wundef -Werror -I$W/src -I$G -I$E -I$E/config \
    $G/tests/test_owlink_cli.c $G/owlink_cli.c $W/src/owlink.c \
    $W/src/owlink_status.c $E/cli.c -o test_owlink_cli && ./test_owlink_cli
```

Add `-g -fsanitize=address,undefined` for the sanitizer run.
