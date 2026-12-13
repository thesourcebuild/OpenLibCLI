#!/usr/bin/env python3
"""
Telnet CLI server — accepts connections then runs a CLI session.

The Telnet protocol and the sockets are OpenTelnet's (the otelnet package): the repository's
libs/opentelnet (a git submodule), or an installed one.

Usage:
    python examples/win_linux/telnet/cli_server_telnet.py [port]
"""

from __future__ import annotations

import importlib.util
import sys
import os

# Set up paths to import local openlibcli, OpenTelnet and shared demo setup
_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.abspath(os.path.join(_HERE, "..", "..", "..", "src")))
sys.path.insert(0, os.path.abspath(os.path.join(_HERE, "..", "..", "..", "..", "..", "libs",
                                                "opentelnet", "python")))
sys.path.insert(0, os.path.abspath(os.path.join(_HERE, "..", "..")))
sys.path.insert(0, _HERE)

if importlib.util.find_spec("otelnet") is None:
    sys.exit("The Telnet example needs OpenTelnet's Python package (otelnet): clone the "
             "repository with --recurse-submodules (or run git submodule update --init), or "
             "pip install \"git+https://github.com/thesourcebuild/OpenTelnet#subdirectory=python\"")

import openlibcli as cli  # noqa: E402
from otelnet import port_cpython  # noqa: E402
from cli_transport_telnet import TelnetTransport  # noqa: E402
from shared.cli_demo_setup import demo_setup_session, demo_register_commands, DemoAppData  # noqa: E402

DEFAULT_PORT = 2323

# Clients that may wait in the listen backlog while a session runs (one is served at a time)
BACKLOG = 4

# Longest wait for input in the session loop (the engine's CLI_TRANSPORT_POLL_MS): timers
# such as the idle timeout still run in between.
POLL_SECONDS = 1.0

# How long one accept waits for a client: short, so Ctrl+C stops the server on Windows too
ACCEPT_WAIT = 0.5


def parse_port(text: str) -> int:
    """The TCP port in text (decimal digits), or 0 if it is not one of 1..65535."""
    port = int(text) if text.isascii() and text.isdigit() else 0
    return port if 1 <= port <= 65535 else 0


def run_session(session: cli.Session, transport: TelnetTransport) -> int:
    """Run the session until it ends; return the engine's last result."""
    session.cli_start()
    while True:
        # Wait for input (timers still run in between). Not before the banner and the
        # first prompt, which are shown at once.
        if session.cli_get_session_state() == cli.SESSION_RUN:
            transport.wait(POLL_SECONDS)
        rc = session.cli_session_engine()
        if rc != cli.CLI_OK:
            return rc


def main() -> int:
    port = DEFAULT_PORT
    if len(sys.argv) > 1:
        port = parse_port(sys.argv[1])
        if port == 0:
            # 0 would bind a random ephemeral port; anything else invalid must not be guessed at
            print(f"Invalid port '{sys.argv[1]}' (expected 1..65535)", file=sys.stderr)
            return 1

    # SO_EXCLUSIVEADDRUSE on Windows (SO_REUSEADDR there would let another process bind the
    # same port), SO_REUSEADDR elsewhere
    listener = port_cpython.listen(port, BACKLOG)
    if listener is None:
        print(f"Failed to listen on port {port}", file=sys.stderr)
        return 1

    print(f"OpenLibCLI Telnet CLI server listening on port {port} ...")
    print(f"Connect with: telnet localhost {port}\n")

    session_num = 0
    try:
        while True:
            # None: no client within the wait, or a failed accept (the port has backed off,
            # so persistent errors such as EMFILE don't spin)
            conn = listener.accept(ACCEPT_WAIT)
            if conn is None:
                continue
            session_num += 1
            try:
                addr = conn.sock.getpeername() if conn.sock is not None else "?"
            except OSError:
                addr = "?"  # the client has already gone: its session ends at once
            print(f"Telnet client connected from {addr} (session {session_num})")

            transport = TelnetTransport(conn)
            session = cli.Session("router", transport, cmd_pool_size=256)
            # The client's window width (NAWS) goes to the line editor, also after a resize
            transport.set_session(session)

            banner = (
                "************************************************************\r\n"
                "*             OpenLibCLI  --  Telnet Transport             *\r\n"
                "*         Pure-C, 100% Static Allocation CLI Engine        *\r\n"
                "************************************************************"
            )

            app_data = DemoAppData(session_num, 12345, 11000)
            demo_setup_session(session, app_data, session_num, 12345, 11000, banner)
            demo_register_commands(session)
            # One client at a time: an idle connection is closed so the next client can get in
            session.cli_set_idle_timeout_mode(cli.IDLE_TIMEOUT_MODE_CLOSE)

            try:
                rc = run_session(session, transport)
                print(f"Telnet session {session_num} ended (rc={rc})")
            finally:
                session.cli_free()
                transport.close()
    except KeyboardInterrupt:
        print("\nStopping Telnet server.")
    finally:
        listener.close()
    return 0


if __name__ == "__main__":
    # Status lines appear as they happen, also when stdout goes to a file or a pipe
    sys.stdout.reconfigure(line_buffering=True)
    sys.exit(main())
