"""
Telnet server transport for MicroPython: network boards (Pico W, ESP32, ...) and the unix port.

OpenTelnet (the repository's libs/opentelnet, copied to the board: the otelnet package and its
MicroPython port, otelnet_port_mp.py) does the Telnet protocol and the socket: the socket
options, the send deadline, and dead-client detection. MicroPython can't set up TCP keepalive,
so the port sends a Telnet NOP to a client that has been silent (from wait()): one that is gone
never acknowledges it, TCP gives up retransmitting it, and the session ends, so the server is
free for the next client.

This transport makes the connection the session's transport, with OpenLibCLI's settings (as
libs/cli_transport_telnet does in C): Are You There is answered with a bell, Erase Character
and Erase Line become the line editor's Backspace (0x08) and Ctrl-U (0x15), and a
subnegotiation that never ends is given up after SB_SIZE bytes. The client's window width
(NAWS) is passed to the session (set_session()): once per read, after the input the client
sent before it has been read; a width of 0 (unknown) is not used. Input is decoded without
waiting; the session loop waits for it with wait().
"""

from otelnet import core
from otelnet.server import Server

# Bytes taken from the connection per receive (the C transport's CLI_TELNET_RX_SIZE)
RX_SIZE = 256

# Longest subnegotiation kept, option byte included; one that never ends is given up after
# this many bytes (the C transport's CLI_TELNET_MAX_SB_LEN)
SB_SIZE = 64

AYT_ANSWER = b"\x07"  # a bell
EC_KEY = 0x08         # Erase Character: Backspace
EL_KEY = 0x15         # Erase Line: Ctrl-U


class TelnetTransport:
    def __init__(self, conn):
        """conn: an accepted connection of OpenTelnet's MicroPython port."""
        self._conn = conn
        self._server = Server(conn.recv, conn.send, None, RX_SIZE, SB_SIZE)
        t = self._server.t
        conn.attach(t)
        self._server.set_ayt_answer(AYT_ANSWER)
        self._server.map_ec_el(EC_KEY, EL_KEY)
        t.set_sb_give_up(SB_SIZE)
        t.set_handler(self._on_event)
        # The session told the width; the client's last width, and whether the session has
        # yet to get it
        self._session = None
        self._width = 0
        self._width_due = False
        # WILL ECHO, WILL SGA, DO NAWS. A failed send ends the session at its first read or
        # write.
        self._server.negotiate()

    def set_session(self, session):
        """Pass the client's window width (NAWS) to session, now and after every resize."""
        self._session = session
        if session is not None and self._width > 0:
            self._width_due = False
            session.cli_set_terminal_width(self._width)

    def wait(self, timeout_ms):
        """Wait up to timeout_ms for input (or for the connection to fail); at once while
        input waits to be decoded. A client that has been silent is probed first."""
        return self._conn.wait(timeout_ms)

    def close(self):
        self._conn.close()

    # ── OpenTelnet's events ──────────────────────────────────────────────────

    def _on_event(self, t, ev):
        """Only the window width is used, kept for available() to pass on. Warnings, option
        changes and the commands this server has no function for are ignored."""
        if ev.type == core.EV_WINDOW and ev.window_width != 0:
            self._width = ev.window_width
            self._width_due = True

    # ── Transport methods ────────────────────────────────────────────────────

    def available(self):
        rc = self._server.t.available()
        if self._width_due:
            # Reported while decoding: the input before it has been read
            self._width_due = False
            if self._session is not None:
                self._session.cli_set_terminal_width(self._width)
        return rc

    def read(self):
        return self._server.t.read()

    def write(self, data):
        return self._server.t.write(data)
