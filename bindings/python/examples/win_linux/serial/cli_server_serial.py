#!/usr/bin/env python3
"""
Serial CLI demo — interactive session on stdin/stdout.

Usage:
    python examples/win_linux/serial/cli_server_serial.py
"""

from __future__ import annotations

import sys
import os

# Set up paths to import local openlibcli and shared demo setup
sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", "..", "src")))
sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..")))
sys.path.insert(0, os.path.abspath(os.path.dirname(__file__)))

import openlibcli as cli
from cli_transport_serial import SerialTransport
from shared.cli_demo_setup import demo_setup_session, demo_register_commands, DemoAppData

# Longest wait for input in the session loop (the engine's CLI_TRANSPORT_POLL_MS): timers
# such as the idle timeout still run in between.
POLL_SECONDS = 1.0


def run_session(session: cli.Session, transport: SerialTransport) -> int:
    """Run the session until it ends; return the engine's last result."""
    session.cli_start()
    while True:
        # The banner and the first prompt are shown at once; afterwards wait for a key
        if session.cli_get_session_state() == cli.SESSION_RUN:
            transport.wait(POLL_SECONDS)  # input, or a timer
        rc = session.cli_session_engine()
        if rc != cli.CLI_OK:
            return rc


def main() -> None:
    transport = SerialTransport()

    print("Starting Serial CLI server (stdin/stdout)")
    print("Connect with: (Interactive terminal)")
    print("Type 'exit' to quit.\n")

    session = cli.Session("serial", transport, cmd_pool_size=256)

    # The CLI redraws lines and clears the screen with VT100 sequences: have the console
    # interpret them, or use plain output where it cannot (set before the built-in commands
    # are registered, which add 'clear' only for ANSI terminals).
    if not transport.vt_output_enable():
        session.cli_set_ansi_supported(False)

    banner = (
        "************************************************************\r\n"
        "*             OpenLibCLI  --  Serial (stdin stdout)        *\r\n"
        "*         Pure-C Wrapper | Pure Python Transport           *\r\n"
        "************************************************************"
    )

    app_data = DemoAppData(1, 4321, 3800)
    demo_setup_session(session, app_data, 1, 4321, 3800, banner)
    demo_register_commands(session)

    transport.raw_mode_enable()
    try:
        rc = run_session(session, transport)
    finally:
        transport.raw_mode_disable()
        transport.vt_output_disable()
        session.cli_free()

    try:
        print(f"Session ended (rc={rc})")
    except OSError:
        # stdout is the session's output too: when it is gone (the reader of a pipe exited,
        # as in '| head'), the session has ended on it and this line is lost with it
        # (BrokenPipeError; EINVAL on Windows). Python flushes stdout once more at exit:
        # send that to devnull.
        os.dup2(os.open(os.devnull, os.O_WRONLY), sys.stdout.fileno())


if __name__ == "__main__":
    # The status lines must reach stdout before the session writes to it directly
    sys.stdout.reconfigure(line_buffering=True)
    main()
