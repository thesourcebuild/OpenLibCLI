"""
Serial transport for MicroPython: the serial console (USB CDC or UART), which is
MicroPython's stdin and stdout.

Input is read without waiting; the session loop waits for it with ``wait()``::

    transport = SerialTransport()
    session = openlibcli.Session("PicoCLI", transport)
    # ... add commands
    session.cli_start()
    while True:
        if session.cli_get_session_state() == openlibcli.SESSION_RUN:
            transport.wait(1000)
        if session.cli_session_engine() != openlibcli.CLI_OK:
            break
    session.cli_free()
"""

import select
import sys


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
