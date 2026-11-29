#!/usr/bin/env python3
"""
Telnet CLI server — accepts connections then runs a CLI session.

Usage:
    python examples/win_linux/telnet/cli_server_telnet.py [port]
"""

from __future__ import annotations

import sys
import os
import selectors
import socket
import time

# Set up paths to import local openlibcli and shared demo setup
sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", "..", "src")))
sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..")))
sys.path.insert(0, os.path.abspath(os.path.dirname(__file__)))

import openlibcli as cli
from cli_transport_telnet import TelnetTransport
from shared.cli_demo_setup import demo_setup_session, demo_register_commands, DemoAppData

DEFAULT_PORT = 2323

# Longest wait for input in the session loop (the engine's CLI_TRANSPORT_POLL_MS): timers
# such as the idle timeout still run in between.
POLL_SECONDS = 1.0


def parse_port(text: str) -> int:
    """The TCP port in text (decimal digits), or 0 if it is not one of 1..65535."""
    port = int(text) if text.isascii() and text.isdigit() else 0
    return port if 1 <= port <= 65535 else 0


def listen(port: int) -> socket.socket:
    server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    try:
        if sys.platform == "win32":
            # SO_REUSEADDR on Windows would let another process bind the same port
            server.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        else:
            server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        server.bind(("0.0.0.0", port))
        server.listen(4)
    except OSError:
        server.close()
        raise
    return server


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

    try:
        server = listen(port)
    except OSError as e:
        print(f"Failed to listen on port {port}: {e}", file=sys.stderr)
        return 1

    print(f"OpenLibCLI Telnet CLI server listening on port {port} ...")
    print(f"Connect with: telnet localhost {port}\n")

    # accept() waits here with a timeout, so Ctrl+C stops the server on Windows too
    selector = selectors.DefaultSelector()
    selector.register(server, selectors.EVENT_READ)
    session_num = 0
    try:
        while True:
            if not selector.select(0.5):
                continue
            try:
                client, addr = server.accept()
            except OSError as e:
                print(f"accept() failed: {e}", file=sys.stderr)
                time.sleep(0.1)  # back off: persistent errors (e.g. EMFILE) would spin
                continue
            session_num += 1
            print(f"Telnet client connected from {addr} (session {session_num})")

            transport = TelnetTransport(client)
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
        selector.close()
        server.close()
    return 0


if __name__ == "__main__":
    # Status lines appear as they happen, also when stdout goes to a file or a pipe
    sys.stdout.reconfigure(line_buffering=True)
    sys.exit(main())
