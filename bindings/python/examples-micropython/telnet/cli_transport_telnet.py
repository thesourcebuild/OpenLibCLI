"""
Telnet server transport for MicroPython: network boards (Pico W, ESP32, ...) and the unix port.

Wraps an accepted TCP socket: answers Telnet option negotiation (RFC 854, RFC 1143), strips
the protocol bytes from the input and escapes 0xFF in the output. The client's window width
(NAWS, RFC 1073) is passed to the session (set_session()). Input is decoded without waiting;
the session loop waits for it with wait().

Dead-client detection. MicroPython cannot set up TCP keepalive (its lwIP ports ignore
SO_KEEPALIVE, and no port sets the probe timing), so the probe is a Telnet NOP: a client that
sends nothing for KEEPALIVE_IDLE_MS is sent one, and again every KEEPALIVE_INTERVAL_MS while
it stays silent. A connected client acknowledges it (and ignores it, as RFC 854 defines); one
that is gone (powered off, out of range, its network down) never does, TCP gives up
retransmitting it, and the connection fails: the session ends, and the server is free for the
next client.
"""

import select
import socket
import time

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
NOP = 241   # No Operation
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
# must not block the server forever.
SEND_TIMEOUT = 5

# Longest sub-negotiation accepted; a longer one (no IAC SE from a broken client) is given
# up so input is not swallowed forever.
MAX_SB_LEN = 64

# Dead-client detection (see the module docstring)
KEEPALIVE_IDLE_MS = 60000
KEEPALIVE_INTERVAL_MS = 10000

# Decoded input held at a time
_RX_BUF_SIZE = 256

_NEGOTIATION = bytes((
    IAC, WILL, TELNET_OPT_ECHO,
    IAC, WILL, TELNET_OPT_SGA,
    IAC, DONT, TELNET_OPT_LINEMODE,
    IAC, DO, TELNET_OPT_NAWS,
))
_PROBE = bytes((IAC, NOP))
_BELL = b"\x07"


class TelnetTransport:
    def __init__(self, sock):
        self._sock = sock
        # Each send waits at most SEND_TIMEOUT for room (see _send_all()); reads wait in the
        # session loop (wait()), so a receive never waits.
        sock.settimeout(SEND_TIMEOUT)
        if hasattr(socket, "TCP_NODELAY"):  # the unix port has no such constant
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self._poll = select.poll()
        self._poll.register(sock, select.POLLIN)
        self._session = None
        self._failed = False  # a send failed: the connection is unusable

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

        # Decoded input: _rx_buf[_rx_pos:_rx_len] is still to be read
        self._rx_buf = bytearray(_RX_BUF_SIZE)
        self._rx_len = 0
        self._rx_pos = 0

        # The client's window width, passed on once the input received before it is read
        self._window_width = 0
        self._window_width_due = False
        self._window_width_at = 0  # how much of _rx_buf that input is

        # Dead-client detection: silence since the last input or probe
        self._quiet_since = time.ticks_ms()
        self._probe_after = KEEPALIVE_IDLE_MS

        self._negotiate()

    def set_session(self, session):
        """Pass the client's window width (NAWS) to session, now and after every resize."""
        self._session = session
        if session is not None and self._window_width > 0:
            session.cli_set_terminal_width(self._window_width)

    def wait(self, timeout_ms):
        """Wait up to timeout_ms for input (or for the connection to fail)."""
        if self._rx_pos >= self._rx_len and not self._window_width_due:
            self._ready(timeout_ms)

    def close(self):
        self._poll.unregister(self._sock)
        self._sock.close()

    # ── Transport methods ────────────────────────────────────────────────────

    def available(self):
        self._width_deliver()
        if self._rx_pos < self._rx_len:
            return 1
        if self._failed or not self._receive():
            return -1
        self._width_deliver()  # one at the start of the new input
        if self._rx_pos < self._rx_len:
            return 1
        self._keepalive()
        return -1 if self._failed else 0

    def read(self):
        if self._rx_pos >= self._rx_len:
            return -1
        byte = self._rx_buf[self._rx_pos]
        self._rx_pos += 1
        if self._rx_pos >= self._rx_len:
            self._rx_pos = 0
            self._rx_len = 0
            self._window_width_at = 0  # the input before a waiting width has been read
        return byte

    def write(self, data):
        return len(data) if self._send_all(data.replace(b"\xff", b"\xff\xff")) else -1

    # ── Socket ───────────────────────────────────────────────────────────────

    def _ready(self, timeout_ms):
        """Whether the socket has input (or its end, or an error) within timeout_ms."""
        for _ in self._poll.ipoll(timeout_ms):  # ipoll(): no allocation per call
            return True
        return False

    def _receive(self):
        """Decode what the client has sent so far, without waiting.

        Return False when the client has closed the connection, or on an error.
        """
        if not self._ready(0):
            return True
        try:
            raw = self._sock.recv(_RX_BUF_SIZE - self._rx_len)
        except OSError:
            return False
        if not raw:
            return False  # the client closed the connection
        self._quiet_since = time.ticks_ms()
        self._probe_after = KEEPALIVE_IDLE_MS
        for byte in raw:
            out = self._process_byte(byte)
            if out >= 0:
                self._rx_buf[self._rx_len] = out
                self._rx_len += 1
        return True

    def _send_all(self, data):
        """Send all of data. A send that makes no progress for SEND_TIMEOUT, or a closed
        connection, fails, and the connection is no longer used."""
        view = memoryview(data)
        try:
            while len(view) > 0:
                view = view[self._sock.send(view):]
        except OSError:
            self._failed = True
        return not self._failed

    def _keepalive(self):
        """Probe a client that has been silent (see the module docstring)."""
        if time.ticks_diff(time.ticks_ms(), self._quiet_since) >= self._probe_after:
            self._send_all(_PROBE)
            self._quiet_since = time.ticks_ms()
            self._probe_after = KEEPALIVE_INTERVAL_MS

    # ── Telnet protocol ──────────────────────────────────────────────────────

    def _negotiate(self):
        self._send_all(_NEGOTIATION)
        # Options take effect only once the peer answers (RFC 1143); until then the
        # requests are pending. DONT LINEMODE asks for the default state and expects no
        # answer.
        self._pending = _PENDING_ECHO | _PENDING_SGA | _PENDING_NAWS

    def _option_update(self, enabled, bit, enable):
        """Apply the peer's answer or request for one option we track (RFC 1143).

        Return the option's new state, and whether a reply must be sent: only a new request
        that changes the state gets one. Answers to our own pending requests and redundant
        requests get none (that prevents negotiation loops).
        """
        if self._pending & bit:
            # Answer to our request: accept the peer's decision, never acknowledge it
            self._pending &= ~bit
            return enable, False
        if enabled != enable:
            # The peer asks for a change: agree, and confirm it
            return enable, True
        return enabled, False

    def _respond(self, verb, opt):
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
            self._send_all(bytes((IAC, answer, opt)))

    def _process_byte(self, byte):
        """Feed one received byte to the parser; return the data byte it gives, or -1."""
        out = -1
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
                # An escaped 0xFF is one payload byte: it counts towards the limit like any
                # other, so a block of them cannot hold back the input that follows
                self._state = _STATE_SB
                self._sb_byte(0xFF)
            else:
                # IAC <command> inside SB: the block was never ended. The command is handled
                # as after any IAC, which ends the block.
                out = self._command(byte)

        return out

    def _command(self, byte):
        """Act on the byte after an IAC (also an IAC <command> inside an unterminated
        sub-negotiation); return the data byte it gives, or -1."""
        out = -1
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
            self._send_all(_BELL)
        # Others (NOP, GA, IP, AO, BRK, DM) mean nothing to a line editor
        return out

    def _sb_byte(self, byte):
        """Take one sub-negotiation payload byte; give the block up past MAX_SB_LEN."""
        if self._sb_len < len(self._sb_buf):
            self._sb_buf[self._sb_len] = byte
        self._sb_len += 1
        if self._sb_len > MAX_SB_LEN:
            self._state = _STATE_NORMAL  # the remaining bytes are data

    def _sb_end(self):
        """Act on a complete sub-negotiation.

        NAWS (RFC 1073) reports the client's window: width and height, 16 bits each, most
        significant byte first. A width of 0 means unknown and is not used.
        """
        if self._sb_len >= 5 and self._sb_buf[0] == TELNET_OPT_NAWS:
            width = (self._sb_buf[1] << 8) | self._sb_buf[2]
            if width > 0:
                # Passed on once the input received before it has been read (a width reply,
                # say), so the session sees both in the order the client sent them
                self._window_width = width
                self._window_width_due = True
                self._window_width_at = self._rx_len

    def _width_deliver(self):
        """Pass a reported window width to the session once the input before it is read.

        Called from available(), so the last byte read has also been handled by the session.
        """
        if self._window_width_due and self._rx_pos >= self._window_width_at:
            self._window_width_due = False
            if self._session is not None:
                self._session.cli_set_terminal_width(self._window_width)
