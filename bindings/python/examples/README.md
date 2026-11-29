# OpenLibCLI — Python examples

Each example runs the same demo CLI (commands and logins from
[`shared/cli_demo_setup.py`](shared/cli_demo_setup.py)) over a different transport. An
example's folder has its server (`cli_server_*.py`) and its transport (`cli_transport_*.py`).

## Before you run them

The examples import the package from `src/`, so run them with the development environment's
Python, after its editable install has built the engine (see
[Development](../README.md#development)). From `bindings/python`:

```bash
python -m venv venv
venv/bin/python -m pip install -e .        # Windows: venv\Scripts\python.exe
```

The commands below are run from `bindings/python` with that Python (`python` stands for
`venv/bin/python`, or `venv\Scripts\python.exe` on Windows).

## The examples

| Example | Platforms | Run | Connect with |
|---------|-----------|-----|--------------|
| [Telnet](win_linux/telnet) | Windows, Linux | `python examples/win_linux/telnet/cli_server_telnet.py [port]` (port 2323 by default) | `telnet localhost 2323`; on Windows PuTTY in Telnet mode, or the "Telnet Client" optional feature |
| [Serial](win_linux/serial) | Windows, Linux | `python examples/win_linux/serial/cli_server_serial.py` | The terminal it runs in (stdin and stdout); stdin can also be a pipe or a file |
| [Named pipe](win_linux/pipe) | Windows, Linux | `python examples/win_linux/pipe/cli_server_pipe.py [named] [name]` (name `OpenLibCLIPipe` by default) | In a second terminal: `python examples/win_linux/pipe/cli_server_pipe.py client [name]` |
| [UNIX domain socket](linux/unix_socket) | Linux | `python examples/linux/unix_socket/cli_server_unix_socket.py [server] [path]` (`/tmp/OpenLibCLI.sock` by default) | `python examples/linux/unix_socket/cli_server_unix_socket.py client [path]`, or `nc -U /tmp/OpenLibCLI.sock` |

- **Telnet** serves one client at a time; the next client gets in when the session ends.
  The transport negotiates the Telnet options (echo, suppress go-ahead, window width) and
  detects dead clients with TCP keepalive.
- **Serial** puts a POSIX terminal in raw mode and has a Windows console interpret VT100
  output; both are restored when it ends. `exit` ends it.
- **Named pipe** uses `\\.\pipe\<name>` on Windows, and on Linux two FIFOs, `<name>.in` and
  `<name>.out`, in the current folder (start the server first).
- The servers stop with Ctrl+C.

## Logins and commands

| User | Password | Starts in |
|------|----------|-----------|
| `admin` | `admin` | Privileged mode (`#`) |
| `guest` | `guest` | User mode (`>`); `enable` with the secret `cisco` |

Type `help` for the commands. Among them: `show version` / `counters` / `interfaces`,
`network ping` / `traceroute`, `reboot` (a demo: it reboots nothing), `configure` then
`hostname <name>`, and `calc` (user mode) then `arith` then `add 2 3` / `sub 9 4`.

`exit` and `quit` end the session. After 60 seconds without input, a Telnet session is
closed (so the next client can get in); the other examples start the session again at the
banner and login.
