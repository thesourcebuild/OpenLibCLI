"""
OpenLibCLI on the serial console (USB CDC or UART) of a MicroPython board.

Copy cli_demo_setup.py and this file to the board and run it; then connect with a serial
terminal at 115200 baud.
"""

import select
import sys

import openlibcli
from cli_demo_setup import DemoAppData, demo_register_commands, demo_setup_session

# Longest wait for input in the session loop (the engine's CLI_TRANSPORT_POLL_MS): timers
# such as the idle timeout still run in between.
POLL_MS = 1000


class SerialTransport:
    """The serial console (USB CDC or UART): MicroPython's stdin and stdout.

    Ctrl+C stays MicroPython's: it raises KeyboardInterrupt, which ends the program and gives
    the REPL back (mpremote and Thonny rely on it). A device that must not drop to the REPL
    can pass Ctrl+C to the CLI instead, with micropython.kbd_intr(-1).
    """

    def __init__(self):
        self._poll = select.poll()
        self._poll.register(sys.stdin, select.POLLIN)
        self.ended = False  # the input has ended (only a host's stdin can: a pipe, a file)

    def wait(self, timeout_ms):
        """Wait up to timeout_ms for input."""
        for _ in self._poll.ipoll(timeout_ms):
            break

    def available(self):
        if self.ended:
            return -1
        for _ in self._poll.ipoll(0):  # ipoll(): no allocation per call
            return 1
        return 0

    def read(self):
        data = sys.stdin.buffer.read(1)
        if not data:
            self.ended = True
            return -1
        return data[0]

    def write(self, data):
        # data is bytes: the engine may cut text inside a UTF-8 character
        return sys.stdout.buffer.write(data)

print("Starting OpenLibCLI on Pico USB Serial (REPL)...")

transport = SerialTransport()
session = openlibcli.Session("PicoCLI", transport)

app = DemoAppData(1, 0, 0)
demo_setup_session(session, app, 1, 0, 0, "Welcome to PicoCLI Demo")
demo_register_commands(session)

session.cli_start()

try:
    while True:
        # Wait for input (timers still run in between). Not before the banner and the first
        # prompt, which are shown at once.
        if session.cli_get_session_state() == openlibcli.SESSION_RUN:
            transport.wait(POLL_MS)
        if session.cli_session_engine() != openlibcli.CLI_OK:
            if transport.ended:
                break
            # A serial line cannot reconnect: a session that ended starts again with the
            # banner and login.
            session.cli_start()
finally:
    session.cli_free()
