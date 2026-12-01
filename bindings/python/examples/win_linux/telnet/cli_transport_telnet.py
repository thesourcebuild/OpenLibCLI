"""
Telnet server transport.

Wraps an accepted TCP socket: answers Telnet option negotiation (RFC 854, RFC 1143),
strips the protocol bytes from the input and escapes 0xFF in the output. The client's
window width (NAWS, RFC 1073) is passed to the session (``set_session()``).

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

from openlibcli.transports import BaseTransport, TRANSPORT_TELNET

if TYPE_CHECKING:
    import openlibcli as cli

# Telnet commands
IAC = 255   # Interpret As Command
DONT = 254
DO = 253
WONT = 252
WILL = 251
SB = 250    # sub-negotiation begins
EL = 248    # Erase Line
EC = 247    # Erase Character
AYT = 246   # Are You There
SE = 240    # sub-negotiation ends

# Telnet options
TELNET_OPT_ECHO = 1
TELNET_OPT_SGA = 3
TELNET_OPT_NAWS = 31
TELNET_OPT_LINEMODE = 34

# Our requests awaiting the peer's answer
_PENDING_ECHO = 0x01  # WILL ECHO, awaiting DO / DONT
_PENDING_SGA = 0x02   # WILL SGA, awaiting DO / DONT
_PENDING_NAWS = 0x04  # DO NAWS, awaiting WILL / WONT

# Input parser states
_STATE_NORMAL = 0  # data
_STATE_IAC = 1     # IAC received, a command follows
_STATE_VERB = 2    # DO / DONT / WILL / WONT received, an option follows
_STATE_SB = 3      # sub-negotiation payload
_STATE_SB_IAC = 4  # IAC inside a sub-negotiation

# A send that makes no progress for this long fails: a client that never reads its output
# must not block the single-threaded server forever.
SEND_TIMEOUT = 5.0

# Longest sub-negotiation accepted; a longer one (no IAC SE from a broken client) is given
# up so input is not swallowed forever.
MAX_SB_LEN = 64

# Dead-client detection (TCP keepalive): a client that sends nothing for KEEPALIVE_IDLE
# seconds is probed; when KEEPALIVE_COUNT probes, sent KEEPALIVE_INTERVAL seconds apart, go
# unanswered (powered off, out of range, its network gone), the connection is dropped and the
# session ends, so the server is free for the next client. A connected client answers the
# probes whether or not anyone types.
KEEPALIVE_IDLE = 60
KEEPALIVE_INTERVAL = 10
KEEPALIVE_COUNT = 3  # Windows before 10 version 1703 always sends 10

# Most bytes received at a time
_RX_CHUNK = 256

_NEGOTIATION = bytes([
    IAC, WILL, TELNET_OPT_ECHO,
    IAC, WILL, TELNET_OPT_SGA,
    IAC, DONT, TELNET_OPT_LINEMODE,
    IAC, DO, TELNET_OPT_NAWS,
])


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

        self._session: weakref.ref[cli.Session] | None = None

        # Input parser
        self._state = _STATE_NORMAL
        self._verb = 0
        self._sb_buf = bytearray(5)  # start of the sub-negotiation: option, NAWS width
        self._sb_len = 0             # its payload bytes so far

        # Options (RFC 1143): they take effect once the peer answers
        self._pending = 0
        self._local_echo = False
        self._local_sga = False
        self._remote_naws = False

        # Decoded input, read from _rx_pos on
        self._rx = bytearray()
        self._rx_pos = 0

        # The client's window width, passed on once the input received before it is read
        self._window_width = 0
        self._window_width_due = False
        self._window_width_at = 0  # how much of _rx that input is

        self._negotiate()

    def set_session(self, session: cli.Session | None) -> None:
        """Pass the client's window width (NAWS) to session, now and after every resize."""
        self._session = weakref.ref(session) if session is not None else None
        if session is not None and self._window_width > 0:
            session.cli_set_terminal_width(self._window_width)

    def wait(self, timeout: float) -> int:
        """Wait up to timeout seconds for input.

        Return 1 when input (or a window size) is waiting, 0 when not, -1 on error.
        """
        if self._rx_pos < len(self._rx) or self._window_width_due:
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
        self._width_deliver()
        if self._rx_pos < len(self._rx):
            return 1
        if not self._receive():
            return -1
        self._width_deliver()  # one at the start of the new input
        return 1 if self._rx_pos < len(self._rx) else 0

    def _read_into(self, buf: bytearray) -> int:
        n = min(len(buf), len(self._rx) - self._rx_pos)
        if n > 0:
            buf[:n] = self._rx[self._rx_pos:self._rx_pos + n]
            self._rx_pos += n
            if self._rx_pos >= len(self._rx):
                self._rx.clear()
                self._rx_pos = 0
                self._window_width_at = 0  # the input before a waiting width has been read
        return n

    def _write(self, data: bytes) -> int:
        return len(data) if self._send_all(data.replace(b"\xff", b"\xff\xff")) else -1

    # ── Socket ───────────────────────────────────────────────────────────────

    def _receive(self) -> bool:
        """Decode what the client has sent so far, without waiting.

        Return False when the client has closed the connection, or on an error.
        """
        try:
            if not self._selector.select(0):
                return True
            raw = self._sock.recv(_RX_CHUNK)
        except OSError:
            return False
        if not raw:
            return False  # the client closed the connection
        for byte in raw:
            out = self._process_byte(byte)
            if out is not None:
                self._rx.append(out)
        return True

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

    # ── Telnet protocol ──────────────────────────────────────────────────────

    def _negotiate(self) -> None:
        # A failed send ends the session at its first read or write
        self._send_all(_NEGOTIATION)
        # Options take effect only once the peer answers (RFC 1143); until then the
        # requests are pending. DONT LINEMODE asks for the default state and expects no
        # answer.
        self._pending = _PENDING_ECHO | _PENDING_SGA | _PENDING_NAWS

    def _option_update(self, enabled: bool, bit: int, enable: bool) -> tuple[bool, bool]:
        """Apply the peer's answer or request for one option we track (RFC 1143).

        Return the option's new state, and whether a reply must be sent: only a new
        request that changes the state gets one. Answers to our own pending requests and
        redundant requests get none (that prevents negotiation loops).
        """
        if self._pending & bit:
            # Answer to our request: accept the peer's decision, never acknowledge it
            self._pending &= ~bit
            return enable, False
        if enabled != enable:
            # The peer asks for a change: agree, and confirm it
            return enable, True
        return enabled, False

    def _respond(self, verb: int, opt: int) -> None:
        """Answer an option negotiation request.

        ECHO and SGA (performed here) and NAWS (performed by the peer) are supported and
        tracked; every other option stays disabled: a request to enable it is refused, a
        request to disable it needs no reply.
        """
        enable = verb in (DO, WILL)
        if verb in (DO, DONT):
            # Options this end would perform
            if opt == TELNET_OPT_ECHO:
                self._local_echo, reply = self._option_update(
                    self._local_echo, _PENDING_ECHO, enable)
            elif opt == TELNET_OPT_SGA:
                self._local_sga, reply = self._option_update(
                    self._local_sga, _PENDING_SGA, enable)
            else:
                reply, enable = enable, False  # refuse DO; DONT needs no reply
            answer = WILL if enable else WONT
        else:
            # Options the peer would perform
            if opt == TELNET_OPT_NAWS:
                self._remote_naws, reply = self._option_update(
                    self._remote_naws, _PENDING_NAWS, enable)
            else:
                reply, enable = enable, False  # refuse WILL (LINEMODE too); WONT needs no reply
            answer = DO if enable else DONT
        if reply:
            self._send_all(bytes([IAC, answer, opt]))

    def _process_byte(self, byte: int) -> int | None:
        """Feed one received byte to the parser; return the data byte it gives, if any."""
        out = None
        state = self._state

        if state == _STATE_NORMAL:
            if byte == IAC:
                self._state = _STATE_IAC
            elif byte != 0:
                out = byte

        elif state == _STATE_IAC:
            out = self._command(byte)

        elif state == _STATE_VERB:
            self._state = _STATE_NORMAL
            self._respond(self._verb, byte)

        elif state == _STATE_SB:
            if byte == IAC:
                self._state = _STATE_SB_IAC
            else:
                self._sb_byte(byte)

        elif state == _STATE_SB_IAC:
            if byte == SE:
                self._state = _STATE_NORMAL
                self._sb_end()
            elif byte == IAC:
                # An escaped 0xFF is one payload byte: it counts towards the limit like
                # any other, so a block of them cannot hold back the input that follows
                self._state = _STATE_SB
                self._sb_byte(0xFF)
            else:
                # IAC <command> inside SB: the block was never ended. The command is handled
                # as after any IAC, which ends the block.
                out = self._command(byte)

        return out

    def _command(self, byte: int) -> int | None:
        """Act on the byte after an IAC (also an IAC <command> inside an unterminated
        sub-negotiation); return the data byte it gives, if any."""
        out = None
        self._state = _STATE_NORMAL
        if byte == IAC:
            out = 0xFF
        elif byte in (DO, DONT, WILL, WONT):
            self._verb = byte
            self._state = _STATE_VERB
        elif byte == SB:
            self._sb_len = 0
            self._state = _STATE_SB
        elif byte == EC:
            # Editing commands become the line editor's keys: Backspace, Ctrl+U
            out = 0x08
        elif byte == EL:
            out = 0x15
        elif byte == AYT:
            # Answered with a bell, which leaves the line being edited intact
            self._send_all(b"\x07")
        # Others (NOP, GA, IP, AO, BRK, DM) mean nothing to a line editor
        return out

    def _sb_byte(self, byte: int) -> None:
        """Take one sub-negotiation payload byte; give the block up past MAX_SB_LEN."""
        if self._sb_len < len(self._sb_buf):
            self._sb_buf[self._sb_len] = byte
        self._sb_len += 1
        if self._sb_len > MAX_SB_LEN:
            self._state = _STATE_NORMAL  # the remaining bytes are data

    def _sb_end(self) -> None:
        """Act on a complete sub-negotiation.

        NAWS (RFC 1073) reports the client's window: width and height, 16 bits each, most
        significant byte first. A width of 0 means unknown and is not used.
        """
        if self._sb_len >= 5 and self._sb_buf[0] == TELNET_OPT_NAWS:
            width = (self._sb_buf[1] << 8) | self._sb_buf[2]
            if width > 0:
                # Passed on once the input received before it has been read (a width
                # reply, say), so the session sees both in the order the client sent them
                self._window_width = width
                self._window_width_due = True
                self._window_width_at = len(self._rx)

    def _width_deliver(self) -> None:
        """Pass a reported window width to the session once the input before it is read.

        Called from _available(), so the last byte read has also been handled by the
        session.
        """
        if self._window_width_due and self._rx_pos >= self._window_width_at:
            self._window_width_due = False
            session = self._session() if self._session is not None else None
            if session is not None:
                session.cli_set_terminal_width(self._window_width)
