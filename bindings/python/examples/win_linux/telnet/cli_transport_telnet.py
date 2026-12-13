"""
Telnet server transport.

OpenTelnet (the otelnet package, the repository's libs/opentelnet/python) does the Telnet
protocol, and its CPython port the socket: listening, accepting, the socket options and the
send deadline. This transport makes the connection the session's transport, with OpenLibCLI's
settings (as libs/cli_transport_telnet does in C): Are You There is answered with a bell,
Erase Character and Erase Line become the line editor's Backspace (0x08) and Ctrl-U (0x15), and
a subnegotiation that never ends is given up after SB_SIZE bytes. The client's window width
(NAWS) is passed to the session (``set_session()``): once per read, after the input the client
sent before it has been read; a width of 0 (unknown) is not used.

Input is decoded without waiting; the session loop waits for it with ``wait()``::

    conn = listener.accept(1.0)                # otelnet.port_cpython
    transport = TelnetTransport(conn)
    session = cli.Session("router", transport, cmd_pool_size=256)
    transport.set_session(session)
    # ... add commands
    session.cli_start()
    while True:
        if session.cli_get_session_state() == cli.SESSION_RUN:
            transport.wait(1.0)
        if session.cli_session_engine() != cli.CLI_OK:
            break
    session.cli_free()
    transport.close()
"""

from __future__ import annotations

import weakref
from typing import TYPE_CHECKING

from otelnet import core
from otelnet.server import Server
from openlibcli.transports import BaseTransport, TRANSPORT_TELNET

if TYPE_CHECKING:
    import openlibcli as cli
    from otelnet.port_cpython import Connection

# Bytes taken from the connection per receive (the C transport's CLI_TELNET_RX_SIZE)
RX_SIZE = 256

# Longest subnegotiation kept, option byte included; one that never ends is given up after
# this many bytes (the C transport's CLI_TELNET_MAX_SB_LEN)
SB_SIZE = 64

AYT_ANSWER = b"\x07"  # a bell
EC_KEY = 0x08         # Erase Character: Backspace
EL_KEY = 0x15         # Erase Line: Ctrl-U


class TelnetTransport(BaseTransport):
    TRANSPORT_KIND = TRANSPORT_TELNET

    def __init__(self, conn: Connection) -> None:
        super().__init__()
        self._conn = conn
        self._server = Server(conn.recv, conn.send, None, RX_SIZE, SB_SIZE)
        t = self._server.t
        conn.attach(t)
        self._server.set_ayt_answer(AYT_ANSWER)
        self._server.map_ec_el(EC_KEY, EL_KEY)
        t.set_sb_give_up(SB_SIZE)
        t.set_handler(self._on_event)
        # The session told the width, held weakly (the session holds this transport); the
        # client's last width, and whether the session has yet to get it
        self._session: weakref.ref[cli.Session] | None = None
        self._width = 0
        self._width_due = False
        # WILL ECHO, WILL SGA, DO NAWS. A failed send ends the session at its first read or
        # write.
        self._server.negotiate()

    def set_session(self, session: cli.Session | None) -> None:
        """Pass the client's window width (NAWS) to session, now and after every resize."""
        self._session = None if session is None else weakref.ref(session)
        if session is not None and self._width > 0:
            self._width_due = False
            session.cli_set_terminal_width(self._width)

    def wait(self, timeout: float) -> int:
        """Wait up to timeout seconds for input; at once while input waits to be decoded.

        Return 1 when input is waiting, 0 when not, -1 on error.
        """
        return self._conn.wait(timeout)

    def close(self) -> None:
        self._conn.close()

    # ── OpenTelnet's events ──────────────────────────────────────────────────

    def _on_event(self, t: core.Telnet, ev: core.Event) -> None:
        """Only the window width is used, kept for _available() to pass on. Warnings,
        option changes and the commands this server has no function for are ignored."""
        if ev.type == core.EV_WINDOW and ev.window_width != 0:
            self._width = ev.window_width
            self._width_due = True

    # ── Transport callbacks ──────────────────────────────────────────────────

    def _available(self) -> int:
        rc = self._server.t.available()
        if self._width_due:
            # Reported while decoding: the input before it has been read
            self._width_due = False
            session = self._session() if self._session is not None else None
            if session is not None:
                session.cli_set_terminal_width(self._width)
        return rc

    def _read_into(self, buf: bytearray) -> int:
        n = 0
        if len(buf) > 0:
            byte = self._server.t.read()
            if byte >= 0:
                buf[0] = byte
                n = 1
        return n

    def _write(self, data: bytes) -> int:
        return self._server.t.write(data)

    def _flush(self) -> int:
        return self._server.t.flush()
