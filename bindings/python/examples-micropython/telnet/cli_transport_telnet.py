"""
Telnet server transport for MicroPython: network boards (Pico W, ESP32, ...) and the unix port.

Wraps an accepted TCP socket. The Telnet protocol (option negotiation, RFC 854 and RFC 1143;
the decoded input; 0xFF escaped in the output; the client's window width, NAWS, RFC 1073) is
cli_telnet.py, copied next to this file from bindings/python/src/openlibcli: this transport
gives it the socket's I/O. The window width is passed to the session (set_session()). Input
is decoded without waiting; the session loop waits for it with wait().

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

import cli_telnet

# A send that makes no progress for this long fails: a client that never reads its output
# must not block the server forever.
SEND_TIMEOUT = 5

# Dead-client detection (see the module docstring)
KEEPALIVE_IDLE_MS = 60000
KEEPALIVE_INTERVAL_MS = 10000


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
        self._failed = False  # a send failed: the connection is unusable

        # Dead-client detection: silence since the last input or probe
        self._quiet_since = time.ticks_ms()
        self._probe_after = KEEPALIVE_IDLE_MS

        self._telnet = cli_telnet.TelnetProtocol(self._recv, self._send_all)
        # A failed send ends the session at its first read or write
        self._telnet.negotiate()

    def set_session(self, session):
        """Pass the client's window width (NAWS) to session, now and after every resize."""
        self._telnet.set_width_sink(session.cli_set_terminal_width if session is not None
                                    else None)

    def wait(self, timeout_ms):
        """Wait up to timeout_ms for input (or for the connection to fail)."""
        if not self._telnet.pending():
            self._ready(timeout_ms)

    def close(self):
        self._poll.unregister(self._sock)
        self._sock.close()

    # ── Transport methods ────────────────────────────────────────────────────

    def available(self):
        result = self._telnet.available()
        if result == 0:
            self._keepalive()
            if self._failed:
                result = -1
        return result

    def read(self):
        return self._telnet.read()

    def write(self, data):
        return self._telnet.write(data)

    # ── Socket ───────────────────────────────────────────────────────────────

    def _ready(self, timeout_ms):
        """Whether the socket has input (or its end, or an error) within timeout_ms."""
        for _ in self._poll.ipoll(timeout_ms):  # ipoll(): no allocation per call
            return True
        return False

    def _recv(self, max_len):
        """What the client has sent so far, without waiting (b"" when nothing); None when the
        client has closed the connection, on an error, or after a failed send."""
        if self._failed:
            return None
        if not self._ready(0):
            return b""
        try:
            raw = self._sock.recv(max_len)
        except OSError:
            return None
        if not raw:
            return None  # the client closed the connection
        self._quiet_since = time.ticks_ms()
        self._probe_after = KEEPALIVE_IDLE_MS
        return raw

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
            self._telnet.probe()
            self._quiet_since = time.ticks_ms()
            self._probe_after = KEEPALIVE_INTERVAL_MS
