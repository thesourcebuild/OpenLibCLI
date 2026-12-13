"""Tests for the MicroPython Telnet transport
(examples-micropython/telnet/cli_transport_telnet.py), over a loopback TCP connection accepted
by OpenTelnet's MicroPython port: OpenLibCLI's settings, with the bytes of OpenLibCLI 0.8.0
except the replies 0.9.0 changed (WILL for DO TIMING-MARK and DO STATUS, DO for the client's
WILL SGA, no DONT LINEMODE in the offer), and dead-client detection. OpenTelnet's own tests
cover its protocol and its MicroPython port.

Run with a MicroPython that has sockets and the openlibcli module, for example the unix port
built by scripts/build_micropython_unix.sh, in a checkout with the libs/opentelnet submodule:

    ../build/linux/micropython-<version>/unix/micropython test_telnet_transport.py
"""

import socket
import sys
import time

import openlibcli as cli

_HERE = __file__.rsplit("/", 1)[0] if "/" in __file__ else "."
sys.path.append(_HERE + "/../../../examples-micropython/telnet")
# OpenTelnet: the otelnet package and its MicroPython port
sys.path.append(_HERE + "/../../../../../libs/opentelnet/python")
sys.path.append(_HERE + "/../../../../../libs/opentelnet/micropython")
import otelnet_port_mp as port  # noqa: E402
import cli_transport_telnet as telnet  # noqa: E402

IAC, DONT, DO, WONT, WILL, SB, GA, EL, EC, AYT, NOP, SE = (
    255, 254, 253, 252, 251, 250, 249, 248, 247, 246, 241, 240)
ECHO, SGA, STATUS, TM, TTYPE, NAWS = 1, 3, 5, 6, 24, 31

NEGOTIATION = bytes((IAC, WILL, ECHO, IAC, WILL, SGA, IAC, DO, NAWS))

# The client's answers to it: everything accepted
ANSWERS = bytes((IAC, DO, ECHO, IAC, DO, SGA, IAC, WILL, NAWS))

_END = 0x7F           # data byte marking the end of what a test sent
_SENT_END = b"<end>"  # written by the transport to mark the end of what it sent


def recv_exact(sock, n):
    data = b""
    while len(data) < n:
        chunk = sock.recv(n - len(data))
        assert chunk, "connection closed"
        data += chunk
    return data


def telnet_pair():
    """A TelnetTransport on the server end of a loopback TCP connection (accepted by
    OpenTelnet's MicroPython port), and the client end (past the transport's offer)."""
    number = 23230
    listener = port.listen(number, 1)
    while listener is None:
        number += 1
        listener = port.listen(number, 1)
    client = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    client.connect(socket.getaddrinfo("127.0.0.1", number)[0][-1])
    client.settimeout(5)
    conn = listener.accept(5000)
    listener.close()
    assert conn is not None
    transport = telnet.TelnetTransport(conn)
    assert recv_exact(client, len(NEGOTIATION)) == NEGOTIATION
    return transport, client


def next_byte(transport, deadline):
    """The next decoded input byte, waiting for it as the session loop does."""
    while time.ticks_diff(deadline, time.ticks_ms()) > 0:
        transport.wait(500)
        rc = transport.available()
        assert rc >= 0, "the transport reported an error"
        if rc > 0:
            return transport.read()
    raise AssertionError("no input")


def decode(transport, client, raw):
    """Send raw from the client; return the input the transport decodes from it."""
    client.write(raw + bytes((_END,)))
    out = bytearray()
    deadline = time.ticks_add(time.ticks_ms(), 5000)
    byte = next_byte(transport, deadline)
    while byte != _END:
        out.append(byte)
        byte = next_byte(transport, deadline)
    return bytes(out)


def sent(transport, client):
    """What the transport has sent the client since the last call."""
    assert transport.write(_SENT_END) == len(_SENT_END)
    data = b""
    while not data.endswith(_SENT_END):
        chunk = client.recv(256)
        assert chunk, "connection closed"
        data += chunk
    return data[:-len(_SENT_END)]


def naws(width, height=40):
    payload = bytes((width >> 8, width & 0xFF, height >> 8, height & 0xFF))
    return bytes((IAC, SB, NAWS)) + payload.replace(b"\xff", b"\xff\xff") + bytes((IAC, SE))


def with_pair(test):
    def run():
        transport, client = telnet_pair()
        try:
            test(transport, client)
        finally:
            transport.close()
            client.close()
    return run


class WidthRecorder:
    """Stands for the session: every window width it is given."""

    def __init__(self):
        self.widths = []

    def cli_set_terminal_width(self, width):
        self.widths.append(width)


# ── Input ────────────────────────────────────────────────────────────────────

@with_pair
def test_data_bytes(transport, client):
    raw = b"ab" + bytes((IAC, IAC)) + b"c\x00d" + b"\x1b[A\x1b[3~"
    assert decode(transport, client, raw) == b"ab\xffcd\x1b[A\x1b[3~"


@with_pair
def test_editing_commands(transport, client):
    raw = b"x" + bytes((IAC, EC, IAC, EL, IAC, NOP, IAC, AYT)) + b"y"
    assert decode(transport, client, raw) == b"x\x08\x15y"  # Backspace and Ctrl-U
    assert sent(transport, client) == b"\x07"  # the answer to "are you there": a bell


@with_pair
def test_unterminated_subnegotiation_is_given_up(transport, client):
    raw = bytes((IAC, SB, TTYPE)) + b"z" * 70 + b"q"
    # The option and 63 bytes fit in the limit (64): the 64th byte ends the block
    assert decode(transport, client, raw) == b"z" * 6 + b"q"


@with_pair
def test_client_close_ends_the_input(transport, client):
    client.close()
    transport.wait(5000)
    assert transport.available() == -1


# ── Replies ──────────────────────────────────────────────────────────────────

@with_pair
def test_changed_replies(transport, client):
    decode(transport, client, ANSWERS)
    decode(transport, client, bytes((IAC, DO, TM, IAC, DO, STATUS, IAC, WILL, SGA)))
    assert sent(transport, client) == bytes((IAC, WILL, TM, IAC, WILL, STATUS, IAC, DO, SGA))
    decode(transport, client, bytes((IAC, SB, STATUS, 1, IAC, SE)))  # STATUS SEND
    # STATUS IS: our ECHO, SGA and STATUS, the client's SGA and NAWS (RFC 859)
    assert sent(transport, client) == bytes((
        IAC, SB, STATUS, 0, WILL, ECHO, WILL, SGA, DO, SGA, DO, NAWS, WILL, STATUS, IAC, SE))


@with_pair
def test_no_ga_is_sent(transport, client):
    decode(transport, client, bytes((IAC, DO, ECHO, IAC, DONT, SGA, IAC, WILL, NAWS)))
    assert transport.write(b"ok\r\n> ") == 6
    assert bytes((IAC, GA)) not in sent(transport, client)  # not even when SGA is refused


# ── Output ───────────────────────────────────────────────────────────────────

@with_pair
def test_output_escapes_iac(transport, client):
    assert transport.write(b"a\xffb") == 3
    assert sent(transport, client) == b"a\xff\xffb"


@with_pair
def test_bare_cr_is_sent_as_cr_nul(transport, client):
    # A CR that no LF follows in the same write is CR NUL (RFC 854); CR LF stays as it is
    data = b"a\rb\r\r\n\xff\r"
    assert transport.write(data) == len(data)
    assert sent(transport, client) == b"a\r\x00b\r\x00\r\n\xff\xff\r\x00"


# ── Window width (NAWS) ──────────────────────────────────────────────────────

@with_pair
def test_width_reaches_the_session(transport, client):
    session = cli.Session("mp", transport, 16)
    transport.set_session(session)
    decode(transport, client, bytes((IAC, WILL, NAWS)))  # the answer to our DO NAWS
    decode(transport, client, naws(100))
    assert session.cli_get_terminal_width() == 100
    decode(transport, client, naws(0x1FF))  # an escaped 0xFF in the payload
    assert session.cli_get_terminal_width() == 0x1FF
    decode(transport, client, naws(0))  # unknown: not used
    assert session.cli_get_terminal_width() == 0x1FF


@with_pair
def test_resizes_in_one_read_apply_the_last(transport, client):
    recorder = WidthRecorder()
    transport.set_session(recorder)
    decode(transport, client, bytes((IAC, WILL, NAWS)))
    decode(transport, client, naws(100) + naws(110) + naws(120))
    assert recorder.widths == [120]  # one redraw for the read, with the last width


@with_pair
def test_width_known_before_the_session_is_applied(transport, client):
    decode(transport, client, bytes((IAC, WILL, NAWS)) + naws(120))
    recorder = WidthRecorder()
    transport.set_session(recorder)
    assert recorder.widths == [120]


# ── Dead-client detection ────────────────────────────────────────────────────

def test_silent_client_is_probed():
    idle, interval = port.KEEPALIVE_IDLE_MS, port.KEEPALIVE_INTERVAL_MS
    port.KEEPALIVE_IDLE_MS, port.KEEPALIVE_INTERVAL_MS = 300, 200
    transport, client = telnet_pair()
    try:
        assert transport.wait(0) == 0
        assert sent(transport, client) == b""  # not silent long enough yet
        time.sleep_ms(350)
        assert transport.wait(0) == 0
        assert sent(transport, client) == bytes((IAC, NOP))
        time.sleep_ms(250)  # still silent: probed again after the interval
        assert transport.wait(0) == 0
        assert sent(transport, client) == bytes((IAC, NOP))
        decode(transport, client, b"k")  # input: the idle time starts again
        time.sleep_ms(250)
        assert transport.wait(0) == 0
        assert sent(transport, client) == b""
    finally:
        transport.close()
        client.close()
        port.KEEPALIVE_IDLE_MS, port.KEEPALIVE_INTERVAL_MS = idle, interval


def main():
    failures = 0
    tests = [(name, fn) for name, fn in sorted(globals().items()) if name.startswith("test_")]
    for name, fn in tests:
        try:
            fn()
            print("PASS", name)
        except Exception as e:  # report every test, then fail overall
            failures += 1
            print("FAIL", name, repr(e))
    print("%d tests, %d failures" % (len(tests), failures))
    if failures:
        raise SystemExit(1)


main()
