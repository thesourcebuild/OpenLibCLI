"""
Telnet server transport.

Wraps an accepted TCP socket. The Telnet protocol (option negotiation, RFC 854 and RFC 1143;
the decoded input; 0xFF escaped in the output; the client's window width, NAWS, RFC 1073) is
openlibcli.cli_telnet: this transport gives it the socket's I/O. The window width is passed
to the session (``set_session()``).

Input is decoded without waiting; the session loop waits for it with ``wait()``::

    transport = TelnetTransport(client)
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

import selectors
import socket
import sys
import weakref
from typing import TYPE_CHECKING

from openlibcli import cli_telnet
from openlibcli.transports import BaseTransport, TRANSPORT_TELNET

if TYPE_CHECKING:
    import openlibcli as cli

# A send that makes no progress for this long fails: a client that never reads its output
# must not block the single-threaded server forever.
SEND_TIMEOUT = 5.0

# Dead-client detection (TCP keepalive): a client that sends nothing for KEEPALIVE_IDLE
# seconds is probed; when KEEPALIVE_COUNT probes, sent KEEPALIVE_INTERVAL seconds apart, go
# unanswered (powered off, out of range, its network gone), the connection is dropped and the
# session ends, so the server is free for the next client. A connected client answers the
# probes whether or not anyone types.
KEEPALIVE_IDLE = 60
KEEPALIVE_INTERVAL = 10
KEEPALIVE_COUNT = 3  # Windows before 10 version 1703 always sends 10


def _keepalive(sock: socket.socket) -> None:
    """Turn on dead-client detection (TCP keepalive) for a connected socket."""
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE, 1)
    if sys.platform == "win32":
        # Idle time and interval, on every Windows version
        sock.ioctl(socket.SIO_KEEPALIVE_VALS,
                   (1, KEEPALIVE_IDLE * 1000, KEEPALIVE_INTERVAL * 1000))
    else:
        # TCP_KEEPALIVE: the idle time's name on macOS
        idle = getattr(socket, "TCP_KEEPIDLE", getattr(socket, "TCP_KEEPALIVE", None))
        if idle is not None:
            sock.setsockopt(socket.IPPROTO_TCP, idle, KEEPALIVE_IDLE)
        if hasattr(socket, "TCP_KEEPINTVL"):
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_KEEPINTVL, KEEPALIVE_INTERVAL)
    # Python offers it where the running system has it (on Windows from 10 version 1703 on)
    if hasattr(socket, "TCP_KEEPCNT"):
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_KEEPCNT, KEEPALIVE_COUNT)


class TelnetTransport(BaseTransport):
    TRANSPORT_KIND = TRANSPORT_TELNET

    def __init__(self, sock: socket.socket) -> None:
        super().__init__()
        self._sock = sock
        # Each send waits at most SEND_TIMEOUT for room (see _send_all()); reads wait in
        # the session loop (wait()), so a receive never waits. Keepalive frees the server
        # from a client that is gone.
        self._sock.settimeout(SEND_TIMEOUT)
        self._sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        _keepalive(self._sock)
        self._selector = selectors.DefaultSelector()
        self._selector.register(self._sock, selectors.EVENT_READ)

        self._telnet = cli_telnet.TelnetProtocol(self._recv, self._send_all)
        # A failed send ends the session at its first read or write
        self._telnet.negotiate()

    def set_session(self, session: cli.Session | None) -> None:
        """Pass the client's window width (NAWS) to session, now and after every resize."""
        if session is None:
            self._telnet.set_width_sink(None)
        else:
            # Held weakly: the session holds this transport
            session_ref = weakref.ref(session)

            def width_sink(width: int) -> None:
                target = session_ref()
                if target is not None:
                    target.cli_set_terminal_width(width)

            self._telnet.set_width_sink(width_sink)

    def wait(self, timeout: float) -> int:
        """Wait up to timeout seconds for input.

        Return 1 when input (or a window size) is waiting, 0 when not, -1 on error.
        """
        if self._telnet.pending():
            return 1
        try:
            return 1 if self._selector.select(timeout) else 0
        except OSError:
            return -1

    def close(self) -> None:
        self._selector.close()
        self._sock.close()

    # ── Transport callbacks ──────────────────────────────────────────────────

    def _available(self) -> int:
        return self._telnet.available()

    def _read_into(self, buf: bytearray) -> int:
        n = 0
        if len(buf) > 0:
            byte = self._telnet.read()
            if byte >= 0:
                buf[0] = byte
                n = 1
        return n

    def _write(self, data: bytes) -> int:
        return self._telnet.write(data)

    # ── Socket ───────────────────────────────────────────────────────────────

    def _recv(self, max_len: int) -> bytes | None:
        """What the client has sent so far, without waiting (b"" when nothing); None when
        the client has closed the connection, or on an error."""
        try:
            if not self._selector.select(0):
                return b""
            raw = self._sock.recv(max_len)
        except OSError:
            return None
        return raw if raw else None  # b"": the client closed the connection

    def _send_all(self, data: bytes) -> bool:
        """Send all of data. A send that makes no progress for SEND_TIMEOUT, or a closed
        connection, fails."""
        view = memoryview(data)
        try:
            while view:
                view = view[self._sock.send(view):]
        except OSError:
            return False
        return True
