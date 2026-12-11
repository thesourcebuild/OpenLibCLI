"""Tests of the Telnet protocol module (openlibcli.cli_telnet) on a fake connection: option
negotiation, the decoded input, the output, the window width (NAWS) and the module's bounds
under random input.

The cases and their names are those of the C module's test (tests/test_cli_telnet.c). The
fake connection gives the module the client's bytes in pieces of a chosen size (down to one
byte per read, so every sequence is split across reads), records what the module sends, and
can fail a send or report the connection gone.

Runs under pytest, and as a script under MicroPython (the module is the same file there):

    ../ports/micropython/build/linux/micropython-<version>/unix/micropython test_cli_telnet.py
"""

import sys

try:
    from openlibcli import cli_telnet
except ImportError:  # MicroPython: openlibcli is the native module, cli_telnet a plain file
    _HERE = __file__.rsplit("/", 1)[0] if "/" in __file__ else "."
    sys.path.append(_HERE + "/../src/openlibcli")
    import cli_telnet

IAC, DONT, DO, WONT, WILL, SB, SE = 255, 254, 253, 252, 251, 250, 240
EL, EC, AYT, NOP = 248, 247, 246, 241
ECHO, SGA, TTYPE, NAWS, LINEMODE = 1, 3, 24, 31, 34

# What the module sends first (negotiate())
NEGOTIATION = bytes((IAC, WILL, ECHO, IAC, WILL, SGA, IAC, DONT, LINEMODE, IAC, DO, NAWS))

# The client's answers to it: everything accepted
ANSWERS = bytes((IAC, DO, ECHO, IAC, DO, SGA, IAC, WILL, NAWS))

RX_SIZE = cli_telnet.RX_SIZE


class FakeConnection:
    """The module's I/O: input in pieces of at most chunk bytes, output recorded."""

    def __init__(self, chunk):
        self.incoming = bytearray()  # what the client has sent
        self.taken = 0               # how much of it the module has taken
        self.chunk = chunk
        self.gone = False            # recv() reports the end once the input is taken
        self.send_fails = False
        self.out = bytearray()       # what the module has sent
        self.flushes = 0

    def recv(self, max_len):
        n = min(len(self.incoming) - self.taken, max_len, self.chunk)
        data = b""
        if n > 0:
            data = bytes(self.incoming[self.taken:self.taken + n])
            self.taken += n
        elif self.gone:
            data = None
        return data

    def send(self, data):
        if not self.send_fails:
            self.out += data
        return not self.send_fails

    def flush(self):
        self.flushes += 1
        return True


def open_with(chunk, flush=False, negotiate=True):
    """A new connection whose reads return at most chunk bytes; with flush, the I/O has a
    flush. With negotiate, the opening requests are sent and checked."""
    conn = FakeConnection(chunk)
    telnet = cli_telnet.TelnetProtocol(conn.recv, conn.send, conn.flush if flush else None)
    if negotiate:
        assert telnet.negotiate()
        assert bytes(conn.out) == NEGOTIATION
        conn.out = bytearray()
    return telnet, conn


def open_connection():
    return open_with(1 << 16)


def drain(telnet, conn):
    """Read the decoded input as the engine does, until everything the client sent has been
    taken: the decoded bytes, or None when the module reported an error."""
    out = bytearray()
    rc = telnet.available()
    while rc > 0 or (rc == 0 and conn.taken < len(conn.incoming)):
        if rc > 0:
            byte = telnet.read()
            assert byte >= 0
            out.append(byte)
        rc = telnet.available()
    return None if rc < 0 else bytes(out)


def decode(telnet, conn, raw):
    conn.incoming += raw
    return drain(telnet, conn)


def sent(conn):
    """What the module has sent since the last call."""
    data = bytes(conn.out)
    conn.out = bytearray()
    return data


def naws(width, height=40):
    """NAWS sub-negotiation for a window width wide (0xFF bytes of the size escaped)."""
    size = bytes((width >> 8, width & 0xFF, height >> 8, height & 0xFF))
    return bytes((IAC, SB, NAWS)) + size.replace(b"\xff", b"\xff\xff") + bytes((IAC, SE))


def client_will_naws(telnet, conn):
    """The client agrees to report its window size (the answer to our DO NAWS)."""
    assert decode(telnet, conn, bytes((IAC, WILL, NAWS))) == b""


class WidthSink:
    """Stands for the session: the last window width passed on, 0 before any."""

    def __init__(self):
        self.width = 0

    def __call__(self, width):
        self.width = width


# ── Negotiation ──────────────────────────────────────────────────────────────

def test_answers_to_its_requests_are_not_acknowledged():
    telnet, conn = open_connection()
    assert decode(telnet, conn, ANSWERS) == b""
    assert sent(conn) == b""


def test_option_change_is_confirmed_once():
    telnet, conn = open_connection()
    decode(telnet, conn, ANSWERS)
    decode(telnet, conn, bytes((IAC, DONT, ECHO, IAC, DONT, ECHO, IAC, WONT, NAWS)))
    assert sent(conn) == bytes((IAC, WONT, ECHO, IAC, DONT, NAWS))
    decode(telnet, conn, bytes((IAC, DO, ECHO, IAC, DO, ECHO)))
    assert sent(conn) == bytes((IAC, WILL, ECHO))


def test_refusal_of_its_request_is_not_acknowledged():
    telnet, conn = open_connection()
    decode(telnet, conn, bytes((IAC, DONT, ECHO, IAC, WONT, NAWS)))
    assert sent(conn) == b""
    decode(telnet, conn, bytes((IAC, DO, ECHO)))  # asked for later: a change
    assert sent(conn) == bytes((IAC, WILL, ECHO))


def test_other_options_stay_disabled():
    telnet, conn = open_connection()
    decode(telnet, conn, bytes((IAC, DO, TTYPE, IAC, DONT, TTYPE, IAC, WILL, TTYPE,
                                IAC, WONT, TTYPE, IAC, WILL, LINEMODE)))
    assert sent(conn) == bytes((IAC, WONT, TTYPE, IAC, DONT, TTYPE, IAC, DONT, LINEMODE))


def test_offer_send_failure_leaves_nothing_pending():
    telnet, conn = open_with(1 << 16, negotiate=False)
    conn.send_fails = True
    assert not telnet.negotiate()
    conn.send_fails = False
    # Nothing was requested, so the client's DO ECHO is a request of its own: confirmed
    decode(telnet, conn, bytes((IAC, DO, ECHO)))
    assert sent(conn) == bytes((IAC, WILL, ECHO))


# ── Input ────────────────────────────────────────────────────────────────────

def test_data_bytes():
    telnet, conn = open_connection()
    raw = b"ab" + bytes((IAC, IAC)) + b"c\x00d" + b"\x1b[A\x1b[3~"
    assert decode(telnet, conn, raw) == b"ab\xffcd\x1b[A\x1b[3~"


def test_editing_commands():
    telnet, conn = open_connection()
    raw = b"x" + bytes((IAC, EC, IAC, EL, IAC, NOP, IAC, AYT)) + b"y"
    assert decode(telnet, conn, raw) == b"x\x08\x15y"
    assert sent(conn) == b"\x07"  # the answer to "are you there"


def test_unterminated_subnegotiation_is_given_up():
    telnet, conn = open_connection()
    raw = bytes((IAC, SB, TTYPE)) + b"z" * 70 + b"q"
    # The option and 63 bytes fit in the limit (64): the 64th byte ends the block
    assert decode(telnet, conn, raw) == b"z" * 6 + b"q"


def test_command_inside_subnegotiation_ends_it():
    telnet, conn = open_connection()
    assert decode(telnet, conn, bytes((IAC, SB, TTYPE, 0, IAC, EC)) + b"q") == b"\x08q"


def test_request_inside_subnegotiation_ends_it():
    telnet, conn = open_connection()
    assert decode(telnet, conn, bytes((IAC, SB, TTYPE, 0, IAC, WILL, TTYPE)) + b"q") == b"q"
    assert sent(conn) == bytes((IAC, DONT, TTYPE))


def test_sequences_split_across_reads():
    telnet, conn = open_with(1)  # one byte per read: every sequence is split
    raw = b"a" + bytes((IAC, EC, IAC, DO, TTYPE, IAC, IAC)) + b"b"
    assert decode(telnet, conn, raw) == b"a\x08\xffb"
    assert sent(conn) == bytes((IAC, WONT, TTYPE))
    sink = WidthSink()
    telnet.set_width_sink(sink)
    client_will_naws(telnet, conn)
    assert decode(telnet, conn, naws(0x1FF)) == b""
    assert sink.width == 0x1FF


def test_full_buffer_is_decoded_in_place():
    telnet, conn = open_connection()  # reads as large as the module asks for
    raw = bytes(ord("A") + i % 26 for i in range(RX_SIZE + 10))
    assert decode(telnet, conn, raw) == raw


def test_connection_gone_ends_the_input():
    telnet, conn = open_connection()
    conn.gone = True  # what the client sent is still read, then the end is reported
    conn.incoming += b"a"
    assert telnet.available() == 1
    assert telnet.read() == ord("a")
    assert telnet.available() == -1


# ── Output ───────────────────────────────────────────────────────────────────

def test_output_escapes_iac():
    telnet, conn = open_connection()
    assert telnet.write(b"a\xffb") == 3
    assert sent(conn) == b"a\xff\xffb"


def test_bare_cr_is_sent_as_cr_nul():
    telnet, conn = open_connection()
    # A CR that no LF follows in the same write is CR NUL (RFC 854); CR LF stays as it is
    data = b"a\rb\r\r\n\xff\r"
    assert telnet.write(data) == len(data)
    assert sent(conn) == b"a\r\x00b\r\x00\r\n\xff\xff\r\x00"


def test_send_failure_is_reported():
    telnet, conn = open_connection()
    conn.send_fails = True
    assert telnet.write(b"a\xffb") == -1
    assert not telnet.probe()


def test_probe():
    telnet, conn = open_connection()
    assert telnet.probe()
    assert sent(conn) == bytes((IAC, NOP))


def test_protocol_replies_are_flushed():
    telnet, conn = open_with(1 << 16, flush=True)
    assert conn.flushes == 1  # the opening requests
    decode(telnet, conn, bytes((IAC, DO, TTYPE, IAC, AYT)))
    assert conn.flushes == 3  # the refusal and the bell
    assert telnet.probe()
    assert conn.flushes == 4
    # The session's output is pushed out by the engine's flush call, not by each write
    assert telnet.write(b"d") == 1
    assert conn.flushes == 4
    assert telnet.flush() == 0
    assert conn.flushes == 5


# ── Window width (NAWS) ──────────────────────────────────────────────────────

def test_width_reaches_the_session():
    telnet, conn = open_connection()
    sink = WidthSink()
    telnet.set_width_sink(sink)
    client_will_naws(telnet, conn)
    assert decode(telnet, conn, naws(100)) == b""
    assert sink.width == 100
    assert decode(telnet, conn, naws(0x1FF)) == b""  # an escaped 0xFF in the size
    assert sink.width == 0x1FF
    assert decode(telnet, conn, naws(0)) == b""  # unknown: not used
    assert sink.width == 0x1FF


def test_width_follows_the_input_sent_before_it():
    telnet, conn = open_connection()
    sink = WidthSink()
    telnet.set_width_sink(sink)
    client_will_naws(telnet, conn)
    conn.incoming += b"x" + naws(90)
    assert telnet.available() == 1
    assert telnet.pending()
    assert sink.width == 0  # "x" is not read yet
    assert telnet.read() == ord("x")
    assert telnet.pending()  # the width still waits for the next call
    assert telnet.available() == 0
    assert sink.width == 90
    assert not telnet.pending()


def test_width_ignored_while_the_option_is_off():
    telnet, conn = open_connection()
    sink = WidthSink()
    telnet.set_width_sink(sink)
    assert decode(telnet, conn, naws(100)) == b""  # before the client agreed to NAWS
    assert sink.width == 0
    client_will_naws(telnet, conn)
    assert decode(telnet, conn, naws(100)) == b""
    assert sink.width == 100
    assert decode(telnet, conn, bytes((IAC, WONT, NAWS))) == b""  # the client turns it off
    assert sent(conn) == bytes((IAC, DONT, NAWS))
    assert decode(telnet, conn, naws(120)) == b""
    assert sink.width == 100


def test_width_known_before_the_session_is_applied():
    telnet, conn = open_connection()
    client_will_naws(telnet, conn)
    assert decode(telnet, conn, naws(120)) == b""
    sink = WidthSink()
    telnet.set_width_sink(sink)
    assert sink.width == 120


# ── Random input ─────────────────────────────────────────────────────────────

class Lcg:
    """A fixed-seed generator (numerical recipes LCG), the C test's: the same run each time."""

    def __init__(self):
        self.state = 12345

    def next(self):
        self.state = (self.state * 1664525 + 1013904223) & 0xFFFFFFFF
        return self.state >> 8

    def byte(self):
        """A random byte, often a Telnet command or option so that every state is visited."""
        r = self.next() % 8
        if r == 0:
            byte = IAC
        elif r == 1:
            byte = SE + self.next() % 16  # SE .. IAC
        elif r == 2:
            byte = self.next() % 40  # options, NUL, control characters
        else:
            byte = self.next() & 0xFF
        return byte


def test_random_streams():
    rng = Lcg()
    total_raw = 0
    total_decoded = 0
    for rounds in range(400):
        length = rng.next() % 600
        chunk = 1 + rng.next() % (RX_SIZE + 20)
        telnet, conn = open_with(chunk, flush=rounds % 2 == 0, negotiate=rounds % 3 != 0)
        conn.incoming += bytes(rng.byte() for _ in range(length))
        rc = telnet.available()
        while rc > 0 or (rc == 0 and conn.taken < len(conn.incoming)):
            assert 0 <= telnet._rx_pos <= telnet._rx_len <= RX_SIZE
            assert 0 <= telnet._state <= 4
            assert telnet._sb_len <= cli_telnet.MAX_SB_LEN + 1
            if rc > 0:
                assert 0 <= telnet.read() <= 255
                total_decoded += 1
            conn.out = bytearray()  # the module's replies are not checked here
            rc = telnet.available()
        assert rc >= 0
        total_raw += length
    assert total_decoded <= total_raw  # each raw byte gives at most one decoded byte


# ── The type stub ────────────────────────────────────────────────────────────

def test_stub_matches_the_module():
    """cli_telnet.pyi declares the module's public names (CPython only: it reads the stub)."""
    if sys.implementation.name == "micropython":
        return
    import ast
    import inspect
    from pathlib import Path

    stub = ast.parse(Path(cli_telnet.__file__).with_suffix(".pyi").read_text(encoding="utf-8"))
    stub_names = set()
    stub_methods = set()
    for node in stub.body:
        if isinstance(node, ast.AnnAssign):
            stub_names.add(node.target.id)
        elif isinstance(node, ast.ClassDef):
            stub_names.add(node.name)
            stub_methods = {f.name for f in node.body if isinstance(f, ast.FunctionDef)}
    module_names = {name for name, value in vars(cli_telnet).items()
                    if not name.startswith("_") and not inspect.ismodule(value)}
    methods = {name for name in vars(cli_telnet.TelnetProtocol)
               if not name.startswith("_") or name == "__init__"}
    assert stub_names == module_names
    assert stub_methods == methods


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


if __name__ == "__main__":
    main()
