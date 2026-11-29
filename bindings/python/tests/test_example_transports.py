"""The example transports (examples/win_linux): Telnet over a loopback TCP connection, and
the serial transport's translation of Windows console keys."""

from __future__ import annotations

import importlib.util
import socket
import sys
import time
from pathlib import Path
from types import ModuleType

import pytest

import openlibcli as cli

_EXAMPLES = Path(__file__).resolve().parents[1] / "examples" / "win_linux"


def _load(path: Path) -> ModuleType:
    spec = importlib.util.spec_from_file_location(path.stem, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


telnet = _load(_EXAMPLES / "telnet" / "cli_transport_telnet.py")
serial = _load(_EXAMPLES / "serial" / "cli_transport_serial.py")

IAC, DONT, DO, WONT, WILL, SB, SE = 255, 254, 253, 252, 251, 250, 240
EL, EC, AYT, NOP = 248, 247, 246, 241
ECHO, SGA, NAWS, LINEMODE, TTYPE = 1, 3, 31, 34, 24

NEGOTIATION = bytes([IAC, WILL, ECHO, IAC, WILL, SGA, IAC, DONT, LINEMODE, IAC, DO, NAWS])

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
def telnet_pair():
    """A TelnetTransport on the server end of a loopback TCP connection, and the client end
    (past the transport's own negotiation)."""
    listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    listener.bind(("127.0.0.1", 0))
    listener.listen(1)
    client = socket.create_connection(listener.getsockname(), timeout=5)
    server_end, _ = listener.accept()
    listener.close()
    transport = telnet.TelnetTransport(server_end)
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


# ── Telnet: negotiation ──────────────────────────────────────────────────────

def test_telnet_answers_to_its_requests_are_not_acknowledged(telnet_pair):
    transport, client = telnet_pair
    assert decode(transport, client, bytes([IAC, DO, ECHO, IAC, DO, SGA, IAC, WILL, NAWS])) == b""
    assert sent(transport, client) == b""


def test_telnet_option_change_is_confirmed_once(telnet_pair):
    transport, client = telnet_pair
    decode(transport, client, bytes([IAC, DO, ECHO, IAC, DO, SGA, IAC, WILL, NAWS]))
    decode(transport, client, bytes([IAC, DONT, ECHO, IAC, DONT, ECHO, IAC, WONT, NAWS]))
    assert sent(transport, client) == bytes([IAC, WONT, ECHO, IAC, DONT, NAWS])
    decode(transport, client, bytes([IAC, DO, ECHO, IAC, DO, ECHO]))
    assert sent(transport, client) == bytes([IAC, WILL, ECHO])


def test_telnet_refusal_of_its_request_is_not_acknowledged(telnet_pair):
    transport, client = telnet_pair
    decode(transport, client, bytes([IAC, DONT, ECHO, IAC, WONT, NAWS]))
    assert sent(transport, client) == b""
    decode(transport, client, bytes([IAC, DO, ECHO]))  # asked for later: a change
    assert sent(transport, client) == bytes([IAC, WILL, ECHO])


def test_telnet_other_options_stay_disabled(telnet_pair):
    transport, client = telnet_pair
    decode(transport, client, bytes([IAC, DO, TTYPE, IAC, DONT, TTYPE, IAC, WILL, TTYPE,
                                     IAC, WONT, TTYPE, IAC, WILL, LINEMODE]))
    assert sent(transport, client) == bytes([IAC, WONT, TTYPE, IAC, DONT, TTYPE,
                                             IAC, DONT, LINEMODE])


# ── Telnet: input ────────────────────────────────────────────────────────────

def test_telnet_data_bytes(telnet_pair):
    transport, client = telnet_pair
    raw = b"ab" + bytes([IAC, IAC]) + b"c\x00d" + b"\x1b[A\x1b[3~"
    assert decode(transport, client, raw) == b"ab\xffcd\x1b[A\x1b[3~"


def test_telnet_editing_commands(telnet_pair):
    transport, client = telnet_pair
    raw = b"x" + bytes([IAC, EC, IAC, EL, IAC, NOP, IAC, AYT]) + b"y"
    assert decode(transport, client, raw) == b"x\x08\x15y"
    assert sent(transport, client) == b"\x07"  # AYT: a bell


def test_telnet_unterminated_subnegotiation_is_given_up(telnet_pair):
    transport, client = telnet_pair
    raw = bytes([IAC, SB, TTYPE]) + b"z" * 70 + b"q"
    # The option and 63 bytes fit in the limit (64): the 64th byte ends the block
    assert decode(transport, client, raw) == b"z" * 6 + b"q"


def test_telnet_command_inside_subnegotiation_ends_it(telnet_pair):
    transport, client = telnet_pair
    raw = bytes([IAC, SB, TTYPE, 0, IAC, EC]) + b"q"
    assert decode(transport, client, raw) == b"\x08q"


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
    transport, _ = telnet_pair
    sock = transport._sock
    assert sock.getsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE) != 0
    idle = getattr(socket, "TCP_KEEPIDLE", getattr(socket, "TCP_KEEPALIVE", None))
    if idle is not None:
        assert sock.getsockopt(socket.IPPROTO_TCP, idle) == telnet.KEEPALIVE_IDLE
    if hasattr(socket, "TCP_KEEPINTVL"):
        assert sock.getsockopt(socket.IPPROTO_TCP, socket.TCP_KEEPINTVL) == telnet.KEEPALIVE_INTERVAL
    if hasattr(socket, "TCP_KEEPCNT"):
        assert sock.getsockopt(socket.IPPROTO_TCP, socket.TCP_KEEPCNT) == telnet.KEEPALIVE_COUNT


# ── Telnet: output ───────────────────────────────────────────────────────────

def test_telnet_output_escapes_iac(telnet_pair):
    transport, client = telnet_pair
    assert transport._write(b"a\xffb") == 3
    assert sent(transport, client) == b"a\xff\xffb"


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
    decode(transport, client, naws(100))
    assert session.cli_get_terminal_width() == 100
    decode(transport, client, naws(0x1FF))  # an escaped 0xFF in the payload
    assert session.cli_get_terminal_width() == 0x1FF
    decode(transport, client, naws(0))  # unknown: not used
    assert session.cli_get_terminal_width() == 0x1FF


def test_telnet_width_follows_the_input_sent_before_it(session_on):
    session, transport, client = session_on
    client.sendall(b"x" + naws(90) + bytes([_END]))
    deadline = time.monotonic() + 5
    while transport._available() == 0:
        transport.wait(0.5)
        assert time.monotonic() < deadline, "no input"
    assert session.cli_get_terminal_width() == 0  # "x" is not read yet
    assert next_byte(transport, deadline) == ord("x")
    assert next_byte(transport, deadline) == _END
    assert session.cli_get_terminal_width() == 90


def test_telnet_width_known_before_the_session_is_applied(telnet_pair):
    transport, client = telnet_pair
    decode(transport, client, naws(120))
    session = cli.Session("host", transport, cmd_pool_size=16)
    try:
        transport.set_session(session)
        assert session.cli_get_terminal_width() == 120
    finally:
        session.cli_free()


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
