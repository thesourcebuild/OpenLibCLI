"""The example transports (examples/win_linux): Telnet over a loopback TCP connection, and
the serial transport's translation of Windows console keys.

The Telnet transport is OpenTelnet's protocol and CPython port (the otelnet package, the
repository's libs/opentelnet/python), with OpenLibCLI's settings: those settings are tested
here, with the bytes of OpenLibCLI 0.8.0 except the replies 0.9.0 changed (WILL for
DO TIMING-MARK and DO STATUS, DO for the client's WILL SGA, no DONT LINEMODE in the offer).
OpenTelnet's own tests cover its protocol. Without OpenTelnet the Telnet tests skip."""

from __future__ import annotations

import importlib.util
import socket
import sys
import time
from pathlib import Path
from types import ModuleType

import pytest

import openlibcli as cli
from openlibcli.transports import TRANSPORT_TELNET

_EXAMPLES = Path(__file__).resolve().parents[1] / "examples" / "win_linux"
_OPENTELNET = Path(__file__).resolve().parents[3] / "libs" / "opentelnet" / "python"
_NO_OPENTELNET = ("OpenTelnet's Python package (otelnet) is missing: clone with "
                  "--recurse-submodules, or run git submodule update --init")


def _load(path: Path) -> ModuleType:
    spec = importlib.util.spec_from_file_location(path.stem, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


serial = _load(_EXAMPLES / "serial" / "cli_transport_serial.py")


@pytest.fixture(scope="module")
def telnet() -> ModuleType:
    """The example's Telnet transport; skips when OpenTelnet's package can't be found."""
    if _OPENTELNET.is_dir() and str(_OPENTELNET) not in sys.path:
        sys.path.insert(0, str(_OPENTELNET))
    if importlib.util.find_spec("otelnet") is None:
        pytest.skip(_NO_OPENTELNET)
    return _load(_EXAMPLES / "telnet" / "cli_transport_telnet.py")


IAC, DONT, DO, WONT, WILL, SB, GA, EL, EC, AYT, NOP, SE = (
    255, 254, 253, 252, 251, 250, 249, 248, 247, 246, 241, 240)
ECHO, SGA, STATUS, TM, TTYPE, NAWS = 1, 3, 5, 6, 24, 31

NEGOTIATION = bytes([IAC, WILL, ECHO, IAC, WILL, SGA, IAC, DO, NAWS])

# The client's answers to it: everything accepted
ANSWERS = bytes([IAC, DO, ECHO, IAC, DO, SGA, IAC, WILL, NAWS])

_END = 0x7F           # data byte marking the end of what a test sent
_SENT_END = b"<end>"  # written by the transport to mark the end of what it sent


def recv_exact(sock: socket.socket, n: int) -> bytes:
    data = b""
    while len(data) < n:
        chunk = sock.recv(n - len(data))
        assert chunk, "connection closed"
        data += chunk
    return data


@pytest.fixture
def telnet_pair(telnet):
    """A TelnetTransport on the server end of a loopback TCP connection (accepted by
    OpenTelnet's CPython port), and the client end (past the transport's offer)."""
    from otelnet import port_cpython

    listener = port_cpython.listen(0, 1)
    assert listener is not None
    client = socket.create_connection(("127.0.0.1", listener.port()), timeout=5)
    conn = listener.accept(5.0)
    listener.close()
    assert conn is not None
    transport = telnet.TelnetTransport(conn)
    assert recv_exact(client, len(NEGOTIATION)) == NEGOTIATION
    yield transport, client
    transport.close()
    client.close()


def next_byte(transport, deadline: float) -> int:
    """The next decoded input byte, waiting for it as the session loop does."""
    buf = bytearray(1)
    while time.monotonic() < deadline:
        transport.wait(0.5)
        rc = transport._available()
        assert rc >= 0, "the transport reported an error"
        if rc > 0:
            assert transport._read_into(buf) == 1
            return buf[0]
    pytest.fail("no input")


def decode(transport, client: socket.socket, raw: bytes) -> bytes:
    """Send raw from the client; return the input the transport decodes from it."""
    client.sendall(raw + bytes([_END]))
    out = bytearray()
    deadline = time.monotonic() + 5
    byte = next_byte(transport, deadline)
    while byte != _END:
        out.append(byte)
        byte = next_byte(transport, deadline)
    return bytes(out)


def sent(transport, client: socket.socket) -> bytes:
    """What the transport has sent the client since the last call."""
    assert transport._write(_SENT_END) == len(_SENT_END)
    data = b""
    while not data.endswith(_SENT_END):
        chunk = client.recv(256)
        assert chunk, "connection closed"
        data += chunk
    return data[:-len(_SENT_END)]



# ── Telnet: input ────────────────────────────────────────────────────────────

def test_telnet_data_bytes(telnet_pair):
    transport, client = telnet_pair
    raw = b"ab" + bytes([IAC, IAC]) + b"c\x00d" + b"\x1b[A\x1b[3~"
    assert decode(transport, client, raw) == b"ab\xffcd\x1b[A\x1b[3~"


def test_telnet_client_close_ends_the_input(telnet_pair):
    transport, client = telnet_pair
    client.close()
    assert transport.wait(5.0) == 1
    assert transport._available() == -1


def test_telnet_wait_times_out_without_input(telnet_pair):
    transport, _ = telnet_pair
    assert transport.wait(0.05) == 0
    assert transport._available() == 0


def test_telnet_keepalive_is_on(telnet_pair):
    from otelnet import port_cpython

    transport, _ = telnet_pair
    sock = transport._conn.sock
    assert sock.getsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE) != 0
    idle = getattr(socket, "TCP_KEEPIDLE", getattr(socket, "TCP_KEEPALIVE", None))
    if idle is not None:
        assert sock.getsockopt(socket.IPPROTO_TCP, idle) == port_cpython.KEEPALIVE_IDLE
    if hasattr(socket, "TCP_KEEPINTVL"):
        assert (sock.getsockopt(socket.IPPROTO_TCP, socket.TCP_KEEPINTVL) ==
                port_cpython.KEEPALIVE_INTERVAL)
    if hasattr(socket, "TCP_KEEPCNT"):
        assert sock.getsockopt(socket.IPPROTO_TCP, socket.TCP_KEEPCNT) == port_cpython.KEEPALIVE_COUNT


def test_telnet_editing_commands(telnet_pair):
    transport, client = telnet_pair
    raw = b"x" + bytes([IAC, EC, IAC, EL, IAC, NOP, IAC, AYT]) + b"y"
    assert decode(transport, client, raw) == b"x\x08\x15y"  # Backspace and Ctrl-U
    assert sent(transport, client) == b"\x07"  # the answer to "are you there": a bell


def test_telnet_unterminated_subnegotiation_is_given_up(telnet_pair):
    transport, client = telnet_pair
    raw = bytes([IAC, SB, TTYPE]) + b"z" * 70 + b"q"
    # The option and 63 bytes fit in the limit (64): the 64th byte ends the block
    assert decode(transport, client, raw) == b"z" * 6 + b"q"


# ── Telnet: replies ──────────────────────────────────────────────────────────

def test_telnet_changed_replies(telnet_pair):
    transport, client = telnet_pair
    decode(transport, client, ANSWERS)
    decode(transport, client, bytes([IAC, DO, TM, IAC, DO, STATUS, IAC, WILL, SGA]))
    assert sent(transport, client) == bytes([IAC, WILL, TM, IAC, WILL, STATUS, IAC, DO, SGA])
    decode(transport, client, bytes([IAC, SB, STATUS, 1, IAC, SE]))  # STATUS SEND
    # STATUS IS: our ECHO, SGA and STATUS, the client's SGA and NAWS (RFC 859)
    assert sent(transport, client) == bytes([
        IAC, SB, STATUS, 0, WILL, ECHO, WILL, SGA, DO, SGA, DO, NAWS, WILL, STATUS, IAC, SE])


def test_telnet_no_ga_is_sent(telnet_pair):
    transport, client = telnet_pair
    decode(transport, client, bytes([IAC, DO, ECHO, IAC, DONT, SGA, IAC, WILL, NAWS]))
    assert transport._write(b"ok\r\n> ") == 6
    out = sent(transport, client)
    assert bytes([IAC, GA]) not in out  # not even to a client that refused SGA


def test_telnet_transport_kind(telnet_pair):
    transport, _ = telnet_pair
    session = cli.Session("host", transport, cmd_pool_size=16)
    try:
        assert session.cli_get_transport_kind() == TRANSPORT_TELNET
    finally:
        session.cli_free()


# ── Telnet: output ───────────────────────────────────────────────────────────

def test_telnet_output_escapes_iac(telnet_pair):
    transport, client = telnet_pair
    assert transport._write(b"a\xffb") == 3
    assert sent(transport, client) == b"a\xff\xffb"


def test_telnet_bare_cr_is_sent_as_cr_nul(telnet_pair):
    transport, client = telnet_pair
    # A CR that no LF follows in the same write is CR NUL (RFC 854); CR LF stays as it is
    data = b"a\rb\r\r\n\xff\r"
    assert transport._write(data) == len(data)
    assert sent(transport, client) == b"a\r\x00b\r\x00\r\n\xff\xff\r\x00"


# ── Telnet: window width (NAWS) ──────────────────────────────────────────────

def naws(width: int, height: int = 40) -> bytes:
    payload = bytes([width >> 8, width & 0xFF, height >> 8, height & 0xFF])
    return bytes([IAC, SB, NAWS]) + payload.replace(b"\xff", b"\xff\xff") + bytes([IAC, SE])


@pytest.fixture
def session_on(telnet_pair):
    transport, client = telnet_pair
    session = cli.Session("host", transport, cmd_pool_size=16)
    transport.set_session(session)
    yield session, transport, client
    session.cli_free()


def test_telnet_width_reaches_the_session(session_on):
    session, transport, client = session_on
    decode(transport, client, bytes([IAC, WILL, NAWS]))  # the answer to our DO NAWS
    decode(transport, client, naws(100))
    assert session.cli_get_terminal_width() == 100
    decode(transport, client, naws(0x1FF))  # an escaped 0xFF in the payload
    assert session.cli_get_terminal_width() == 0x1FF
    decode(transport, client, naws(0))  # unknown: not used
    assert session.cli_get_terminal_width() == 0x1FF


class WidthRecorder:
    """Stands for the session: every window width it is given."""

    def __init__(self) -> None:
        self.widths: list[int] = []

    def cli_set_terminal_width(self, width: int) -> None:
        self.widths.append(width)


def test_telnet_resizes_in_one_read_apply_the_last(telnet_pair):
    transport, client = telnet_pair
    recorder = WidthRecorder()
    transport.set_session(recorder)
    decode(transport, client, bytes([IAC, WILL, NAWS]))
    decode(transport, client, naws(100) + naws(110) + naws(120))
    assert recorder.widths == [120]  # one redraw for the read, with the last width


def test_telnet_width_known_before_the_session_is_applied(telnet_pair):
    transport, client = telnet_pair
    decode(transport, client, bytes([IAC, WILL, NAWS]) + naws(120))
    recorder = WidthRecorder()
    transport.set_session(recorder)
    assert recorder.widths == [120]


# ── Serial: Windows console keys ─────────────────────────────────────────────

@pytest.mark.parametrize("virtual_key, sequence", [
    (0x26, b"\x1b[A"),   # Up
    (0x28, b"\x1b[B"),   # Down
    (0x27, b"\x1b[C"),   # Right
    (0x25, b"\x1b[D"),   # Left
    (0x24, b"\x1b[H"),   # Home
    (0x23, b"\x1b[F"),   # End
    (0x2E, b"\x1b[3~"),  # Delete: not Ctrl+D, which quits on an empty line
])
def test_console_editing_keys(virtual_key, sequence):
    assert serial.console_key_input(True, virtual_key, 0) == sequence


def test_console_characters_and_control_codes():
    assert serial.console_key_input(True, 0x41, ord("a")) == b"a"
    assert serial.console_key_input(True, 0x0D, 0x0D) == b"\r"    # Enter
    assert serial.console_key_input(True, 0x08, 0x08) == b"\x08"  # Backspace
    assert serial.console_key_input(True, 0x43, 0x03) == b"\x03"  # Ctrl+C
    # A character is never taken for a key: 0xE0 is 'à' in code page 1252
    assert serial.console_key_input(True, 0xC0, 0xE0) == b"\xe0"


def test_console_keys_without_input():
    assert serial.console_key_input(False, 0x41, ord("a")) == b""  # key release
    assert serial.console_key_input(True, 0x70, 0) == b""          # F1
    assert serial.console_key_input(True, 0x10, 0) == b""          # Shift


@pytest.mark.skipif(sys.platform != "win32", reason="Windows console API")
def test_console_input_record_layout():
    import ctypes
    assert ctypes.sizeof(serial._INPUT_RECORD) == 20  # sizeof(INPUT_RECORD)
