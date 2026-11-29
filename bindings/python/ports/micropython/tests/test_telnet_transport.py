"""Tests for the MicroPython Telnet transport
(examples-micropython/telnet/cli_transport_telnet.py), over a loopback TCP connection.

Run with a MicroPython that has sockets and the openlibcli module, for example the unix port
built by scripts/build_micropython_unix.sh:

    ../build/linux/micropython-<version>/unix/micropython test_telnet_transport.py
"""

import socket
import sys
import time

import openlibcli as cli

_HERE = __file__.rsplit("/", 1)[0] if "/" in __file__ else "."
sys.path.append(_HERE + "/../../../examples-micropython/telnet")
import cli_transport_telnet as telnet  # noqa: E402

IAC, DONT, DO, WONT, WILL, SB, SE = 255, 254, 253, 252, 251, 250, 240
EL, EC, AYT, NOP = 248, 247, 246, 241
ECHO, SGA, NAWS, LINEMODE, TTYPE = 1, 3, 31, 34, 24

NEGOTIATION = bytes((IAC, WILL, ECHO, IAC, WILL, SGA, IAC, DONT, LINEMODE, IAC, DO, NAWS))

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
    """A TelnetTransport on the server end of a loopback TCP connection, and the client end
    (past the transport's own negotiation)."""
    listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    port = 23230
    while True:
        try:
            listener.bind(socket.getaddrinfo("127.0.0.1", port)[0][-1])
            break
        except OSError:
            port += 1
    listener.listen(1)
    client = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    client.connect(socket.getaddrinfo("127.0.0.1", port)[0][-1])
    client.settimeout(5)
    server_end, _ = listener.accept()
    listener.close()
    transport = telnet.TelnetTransport(server_end)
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


# ── Negotiation ──────────────────────────────────────────────────────────────

@with_pair
def test_answers_to_its_requests_are_not_acknowledged(transport, client):
    assert decode(transport, client, bytes((IAC, DO, ECHO, IAC, DO, SGA, IAC, WILL, NAWS))) == b""
    assert sent(transport, client) == b""


@with_pair
def test_option_change_is_confirmed_once(transport, client):
    decode(transport, client, bytes((IAC, DO, ECHO, IAC, DO, SGA, IAC, WILL, NAWS)))
    decode(transport, client, bytes((IAC, DONT, ECHO, IAC, DONT, ECHO, IAC, WONT, NAWS)))
    assert sent(transport, client) == bytes((IAC, WONT, ECHO, IAC, DONT, NAWS))
    decode(transport, client, bytes((IAC, DO, ECHO, IAC, DO, ECHO)))
    assert sent(transport, client) == bytes((IAC, WILL, ECHO))


@with_pair
def test_other_options_stay_disabled(transport, client):
    decode(transport, client, bytes((IAC, DO, TTYPE, IAC, DONT, TTYPE, IAC, WILL, TTYPE,
                                     IAC, WONT, TTYPE, IAC, WILL, LINEMODE)))
    assert sent(transport, client) == bytes((IAC, WONT, TTYPE, IAC, DONT, TTYPE,
                                             IAC, DONT, LINEMODE))


# ── Input ────────────────────────────────────────────────────────────────────

@with_pair
def test_data_bytes(transport, client):
    raw = b"ab" + bytes((IAC, IAC)) + b"c\x00d" + b"\x1b[A\x1b[3~"
    assert decode(transport, client, raw) == b"ab\xffcd\x1b[A\x1b[3~"


@with_pair
def test_editing_commands(transport, client):
    raw = b"x" + bytes((IAC, EC, IAC, EL, IAC, NOP, IAC, AYT)) + b"y"
    assert decode(transport, client, raw) == b"x\x08\x15y"
    assert sent(transport, client) == b"\x07"  # AYT: a bell


@with_pair
def test_unterminated_subnegotiation_is_given_up(transport, client):
    raw = bytes((IAC, SB, TTYPE)) + b"z" * 70 + b"q"
    # The option and 63 bytes fit in the limit (64): the 64th byte ends the block
    assert decode(transport, client, raw) == b"z" * 6 + b"q"


@with_pair
def test_command_inside_subnegotiation_ends_it(transport, client):
    assert decode(transport, client, bytes((IAC, SB, TTYPE, 0, IAC, EC)) + b"q") == b"\x08q"


@with_pair
def test_client_close_ends_the_input(transport, client):
    client.close()
    transport.wait(5000)
    assert transport.available() == -1


# ── Output ───────────────────────────────────────────────────────────────────

@with_pair
def test_output_escapes_iac(transport, client):
    assert transport.write(b"a\xffb") == 3
    assert sent(transport, client) == b"a\xff\xffb"


# ── Window width (NAWS) ──────────────────────────────────────────────────────

@with_pair
def test_width_reaches_the_session(transport, client):
    session = cli.Session("mp", transport, 16)
    transport.set_session(session)
    decode(transport, client, naws(100))
    assert session.cli_get_terminal_width() == 100
    decode(transport, client, naws(0x1FF))  # an escaped 0xFF in the payload
    assert session.cli_get_terminal_width() == 0x1FF
    decode(transport, client, naws(0))  # unknown: not used
    assert session.cli_get_terminal_width() == 0x1FF


@with_pair
def test_width_follows_the_input_sent_before_it(transport, client):
    session = cli.Session("mp", transport, 16)
    transport.set_session(session)
    client.write(b"x" + naws(90) + bytes((_END,)))
    deadline = time.ticks_add(time.ticks_ms(), 5000)
    while transport.available() == 0:
        transport.wait(500)
        assert time.ticks_diff(deadline, time.ticks_ms()) > 0, "no input"
    assert session.cli_get_terminal_width() == 0  # "x" is not read yet
    assert next_byte(transport, deadline) == ord("x")
    assert next_byte(transport, deadline) == _END
    assert session.cli_get_terminal_width() == 90


@with_pair
def test_width_known_before_the_session_is_applied(transport, client):
    decode(transport, client, naws(120))
    session = cli.Session("mp", transport, 16)
    transport.set_session(session)
    assert session.cli_get_terminal_width() == 120


# ── Dead-client detection ────────────────────────────────────────────────────

def test_silent_client_is_probed():
    idle, interval = telnet.KEEPALIVE_IDLE_MS, telnet.KEEPALIVE_INTERVAL_MS
    telnet.KEEPALIVE_IDLE_MS, telnet.KEEPALIVE_INTERVAL_MS = 300, 200
    transport, client = telnet_pair()
    try:
        assert transport.available() == 0
        assert sent(transport, client) == b""  # not silent long enough yet
        time.sleep_ms(350)
        assert transport.available() == 0
        assert sent(transport, client) == bytes((IAC, NOP))
        time.sleep_ms(250)  # still silent: probed again after the interval
        assert transport.available() == 0
        assert sent(transport, client) == bytes((IAC, NOP))
        decode(transport, client, b"k")  # input: the idle time starts again
        time.sleep_ms(250)
        assert transport.available() == 0
        assert sent(transport, client) == b""
    finally:
        transport.close()
        client.close()
        telnet.KEEPALIVE_IDLE_MS, telnet.KEEPALIVE_INTERVAL_MS = idle, interval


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
