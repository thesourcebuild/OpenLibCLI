"""
Telnet protocol for OpenLibCLI transports, without the I/O.

The Python twin of the C module cli/utils/cli_telnet: one state machine for the Telnet
transports of CPython and MicroPython. It decodes what the client sends and answers the
protocol; a transport only moves bytes, through the callbacks it gives TelnetProtocol:

- ``recv(max)``: up to max received bytes without waiting; ``b""`` when none is waiting,
  ``None`` when the connection is gone (closed, reset, failed);
- ``send(data)``: send all of data; True, or False on failure;
- ``flush()`` (optional): push out what send queued; True, or False on failure.

The transport's own methods (available, read, write, flush) call the protocol's.

- Negotiation (RFC 854, RFC 1143): this end offers WILL ECHO, WILL SGA, DONT LINEMODE and
  DO NAWS (negotiate()). It performs ECHO and SGA and lets the client report its window size
  (NAWS); every other option stays disabled. An answer to our own request is never
  acknowledged, and a request for the state an option already has gets no reply, so
  negotiation cannot loop.
- Input: IAC sequences are taken out of the stream, IAC IAC is a data 0xFF, NUL is dropped
  (RFC 854: no operation). Erase Character and Erase Line become the line editor's Backspace
  (0x08) and Ctrl-U (0x15); Are You There is answered with a bell. A sequence split across
  reads is decoded the same: the state is kept between them.
- Window size (NAWS, RFC 1073): passed to the width sink (set_width_sink(), for example a
  session's cli_set_terminal_width) after the input the client sent before it has been read,
  so both arrive in order. A report counts only while the client has NAWS on (it answered
  DO NAWS with WILL NAWS).
- Sub-negotiation: a block longer than MAX_SB_LEN (no IAC SE from a broken client) is given
  up, so it cannot swallow the input that follows.
- Output: a data 0xFF is sent as IAC IAC, and a CR that no LF follows in the same write as
  CR NUL (RFC 854); the engine writes each line end (CR LF) in one call.

It runs on CPython and MicroPython alike (no annotations: cli_telnet.pyi has the types).
"""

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

# Bytes taken from the connection per read, decoded in place
RX_SIZE = 256

# Longest accepted sub-negotiation payload; longer (or unterminated) ones are given up
MAX_SB_LEN = 64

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

_NEGOTIATION = bytes((
    IAC, WILL, TELNET_OPT_ECHO,
    IAC, WILL, TELNET_OPT_SGA,
    IAC, DONT, TELNET_OPT_LINEMODE,
    IAC, DO, TELNET_OPT_NAWS,
))
_PROBE = bytes((IAC, NOP))
_BELL = b"\x07"


class TelnetProtocol:
    """The protocol state of one connection: one per connection."""

    def __init__(self, recv, send, flush=None):
        self._recv = recv
        self._send = send
        self._flush = flush
        self._width_sink = None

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
        self._rx_buf = bytearray(RX_SIZE)
        self._rx_len = 0
        self._rx_pos = 0

        # The client's window width, passed on once the input received before it is read
        self._window_width = 0
        self._window_width_due = False
        self._window_width_at = 0  # how much of _rx_buf that input is

    # ── Connection ───────────────────────────────────────────────────────────

    def negotiate(self):
        """Send this end's opening option requests; False when the send failed.

        Call once, before the session starts. The requests count as waiting for an answer
        only once sent.
        """
        sent = self._send_control(_NEGOTIATION)
        if sent:
            # Options take effect only once the peer answers (RFC 1143); until then the
            # requests are pending. DONT LINEMODE asks for the default state and expects no
            # answer.
            self._pending = _PENDING_ECHO | _PENDING_SGA | _PENDING_NAWS
        return sent

    def set_width_sink(self, sink):
        """Pass the client's window width to sink(width), now and after every resize.

        A width already reported is passed on at once; None stops it.
        """
        self._width_sink = sink
        if sink is not None and self._window_width > 0:
            sink(self._window_width)

    def pending(self):
        """Whether decoded input or a window size is still waiting (a session loop that waits
        for the connection to become readable skips the wait then)."""
        return self._rx_pos < self._rx_len or self._window_width_due

    def probe(self):
        """Send a Telnet No Operation (IAC NOP); False when the send failed.

        A client that still has the connection ignores it (RFC 854); one that has dropped it
        answers the segment with a reset, which the connection then reports.
        """
        return self._send_control(_PROBE)

    # ── The transport's methods ──────────────────────────────────────────────

    def available(self):
        """1 when a decoded byte is ready, 0 when none is (it does not wait), -1 when the
        connection is gone. When the decoded input has all been read, takes what the client
        has sent so far and decodes it."""
        self._width_deliver()
        result = 1
        if self._rx_pos >= self._rx_len:
            if self._receive():
                self._width_deliver()  # one at the start of the new input
                result = 1 if self._rx_pos < self._rx_len else 0
            else:
                result = -1
        return result

    def read(self):
        """One decoded byte (0..255), or -1 when none is waiting."""
        byte = -1
        if self._rx_pos < self._rx_len:
            byte = self._rx_buf[self._rx_pos]
            self._rx_pos += 1
            if self._rx_pos >= self._rx_len:
                self._rx_pos = 0
                self._rx_len = 0
                self._window_width_at = 0  # the input before a waiting width has been read
        return byte

    def write(self, data):
        """Send the session's output: a data 0xFF as IAC IAC, and a CR that no LF follows as
        CR NUL (RFC 854). len(data), or -1 on failure.

        The engine writes each line end (CR LF) in one call, so only its lone CRs (back to
        the start of the line) become CR NUL; a client shows CR NUL as a bare CR.
        """
        out = data.replace(b"\xff", b"\xff\xff")
        if b"\r" in out:
            parts = out.split(b"\r")
            escaped = bytearray(parts[0])
            for part in parts[1:]:
                # The CR before this part: as it is when an LF follows it, else CR NUL
                escaped += b"\r" if part[:1] == b"\n" else b"\r\x00"
                escaped += part
            out = bytes(escaped)
        return len(data) if self._send(out) else -1

    def flush(self):
        """Push out the session's output, for a connection that queues it: 0, or -1."""
        result = 0
        if self._flush is not None and not self._flush():
            result = -1
        return result

    # ── Connection I/O ───────────────────────────────────────────────────────

    def _send_control(self, data):
        """Send protocol bytes (an option reply, the bell, a NOP) and push them out."""
        sent = self._send(data)
        if sent and self._flush is not None:
            self._flush()
        return sent

    def _receive(self):
        """Take what the client has sent so far and decode it; False when the connection is
        gone. Called when the decoded input has all been read."""
        self._rx_len = 0
        self._rx_pos = 0
        raw = self._recv(RX_SIZE)
        if raw is not None:
            # _rx_len counts the decoded bytes so far: a window size records where it falls
            for i in range(min(len(raw), RX_SIZE)):
                out = self._process_byte(raw[i])
                if out >= 0:
                    self._rx_buf[self._rx_len] = out
                    self._rx_len += 1
        return raw is not None

    # ── Telnet protocol ──────────────────────────────────────────────────────

    def _option_update(self, enabled, bit, enable):
        """Apply the peer's answer or request for one option we track (RFC 1143).

        Return the option's new state, and whether a reply must be sent: only a new request
        that changes the state gets one. Answers to our own pending requests and redundant
        requests get none (that prevents negotiation loops).
        """
        reply = False
        if self._pending & bit:
            # Answer to our request: accept the peer's decision, never acknowledge it
            self._pending &= ~bit
            enabled = enable
        elif enabled != enable:
            # The peer asks for a change: agree, and confirm it
            enabled = enable
            reply = True
        return enabled, reply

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
            self._send_control(bytes((IAC, answer, opt)))

    def _process_byte(self, byte):
        """Feed one received byte to the parser; return the data byte it gives, or -1."""
        out = -1
        state = self._state

        if state == _STATE_NORMAL:
            if byte == IAC:
                self._state = _STATE_IAC
            elif byte != 0:
                out = byte
            # NUL: no operation (RFC 854)

        elif state == _STATE_IAC:
            out = self._command(byte)

        elif state == _STATE_VERB:
            self._respond(self._verb, byte)
            self._state = _STATE_NORMAL

        elif state == _STATE_SB:
            if byte == IAC:
                self._state = _STATE_SB_IAC
            else:
                self._sb_byte(byte)

        elif state == _STATE_SB_IAC:
            if byte == SE:
                self._sb_end()
                self._state = _STATE_NORMAL
            elif byte == IAC:
                # An escaped 0xFF is one payload byte: it counts towards the limit like any
                # other, so a block of them cannot hold back the input that follows
                self._state = _STATE_SB
                self._sb_byte(0xFF)
            else:
                # IAC <command> inside SB: the block was never ended. The command is handled
                # as after any IAC, which ends the block.
                out = self._command(byte)

        else:
            self._state = _STATE_NORMAL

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
            self._state = _STATE_SB
            self._sb_len = 0
        elif byte == EC:
            # Editing commands become the line editor's keys (Backspace, Ctrl-U); "are you
            # there" is answered with a bell, which leaves the line being edited intact
            out = 0x08
        elif byte == EL:
            out = 0x15
        elif byte == AYT:
            self._send_control(_BELL)
        # Others (NOP, GA, IP, AO, BRK, DM) mean nothing to a line editor
        return out

    def _sb_byte(self, byte):
        """Take one sub-negotiation payload byte; give the block up past MAX_SB_LEN (the
        remaining bytes are then data)."""
        if self._sb_len < len(self._sb_buf):
            self._sb_buf[self._sb_len] = byte
        self._sb_len += 1
        if self._sb_len > MAX_SB_LEN:
            self._state = _STATE_NORMAL

    def _sb_end(self):
        """Act on a complete sub-negotiation.

        NAWS (RFC 1073) reports the client's window: width and height, 16 bits each, most
        significant byte first. A width of 0 means unknown and is not used. The report counts
        only while the client has the option on (its WILL NAWS accepted): a client may send
        it only then (RFC 1143).
        """
        if self._remote_naws and self._sb_len >= 5 and self._sb_buf[0] == TELNET_OPT_NAWS:
            width = (self._sb_buf[1] << 8) | self._sb_buf[2]
            if width > 0:
                # Passed on once the input received before it has been read (a width reply,
                # say), so the session sees both in the order the client sent them
                self._window_width = width
                self._window_width_due = True
                self._window_width_at = self._rx_len

    def _width_deliver(self):
        """Pass a reported window width on once the input received before it has been read.

        Called from available(), so the last byte read has also been handled by the session.
        """
        if self._window_width_due and self._rx_pos >= self._window_width_at:
            self._window_width_due = False
            if self._width_sink is not None:
                self._width_sink(self._window_width)
