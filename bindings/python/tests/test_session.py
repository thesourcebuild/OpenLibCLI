"""Session tests against the compiled engine, through an in-memory transport."""

from __future__ import annotations

import gc
import os
import weakref

import pytest

import openlibcli as cli
from openlibcli.transports import BaseTransport, TRANSPORT_PIPE


class MemoryTransport(BaseTransport):
    """Input is fed with ``feed()``; everything the engine writes lands in ``output``."""

    TRANSPORT_KIND = TRANSPORT_PIPE

    def __init__(self) -> None:
        super().__init__()
        self.pending = bytearray()
        self.output = bytearray()

    def feed(self, text: str) -> None:
        self.pending.extend(text.encode("utf-8"))

    def take_output(self) -> str:
        text = self.output.decode("utf-8", errors="replace")
        self.output.clear()
        return text

    def _available(self) -> int:
        return len(self.pending)

    def _read_into(self, buf: bytearray) -> int:
        n = 0
        if self.pending:
            buf[0] = self.pending.pop(0)
            n = 1
        return n

    def _write(self, data: bytes) -> int:
        self.output.extend(data)
        return len(data)


def run(session: cli.Session, transport: MemoryTransport, text: str = "") -> str:
    """Feed ``text``, tick the engine until it is consumed, return what was written."""
    transport.feed(text)
    for _ in range(50):
        session.cli_session_engine()
        if not transport.pending:
            break
    session.cli_session_engine()
    return transport.take_output()


@pytest.fixture
def setup():
    transport = MemoryTransport()
    session = cli.Session("host", transport, cmd_pool_size=64)
    yield session, transport
    session.cli_free()


def started(session: cli.Session, transport: MemoryTransport) -> str:
    session.cli_start()
    return run(session, transport)


# ── Engine and constants ──────────────────────────────────────────────────────


def test_engine_is_the_repository_engine():
    version_file = _repo_file("version")
    if not os.path.isfile(version_file):
        pytest.skip("not run from an OpenLibCLI checkout")
    with open(version_file, encoding="utf-8") as f:
        expected = f.read().strip()
    assert cli.ENGINE_VERSION == expected


def test_session_states_match_engine(setup):
    session, transport = setup
    assert session.cli_get_session_state() == cli.SESSION_STOP  # until cli_start()
    started(session, transport)
    assert session.cli_get_session_state() == cli.SESSION_RUN
    assert (cli.SESSION_INIT, cli.SESSION_SHOW_BANNER, cli.SESSION_RUN, cli.SESSION_STOP) == (0, 1, 2, 3)


def test_setters_return_engine_codes(setup):
    session, _ = setup
    assert session.cli_add_builtin_commands() == cli.CLI_OK
    assert session.cli_set_hostname("router") == cli.CLI_OK
    assert session.cli_set_banner("Welcome") == cli.CLI_OK
    assert session.cli_set_enable_secret("s3cret") == cli.CLI_OK
    assert session.cli_set_mode_name(cli.MODE_USER_BASE, "lab") == cli.CLI_OK
    assert session.cli_set_mode(cli.MODE_CONFIG) == cli.CLI_OK
    assert session.cli_get_mode() == cli.MODE_CONFIG


def test_terminal_width(setup):
    session, _ = setup
    assert session.cli_get_terminal_width() == 0  # unknown
    session.cli_set_terminal_width(132)
    assert session.cli_get_terminal_width() == 132


def test_package_version():
    version_file = _repo_file(os.path.join("bindings", "python", "version"))
    if not os.path.isfile(version_file):
        pytest.skip("not run from an OpenLibCLI checkout")
    with open(version_file, encoding="utf-8") as f:
        expected = f.read().strip()
    assert cli.__version__.split("+")[0] == expected  # an installed build may add +<local>


# ── Lifetime ─────────────────────────────────────────────────────────────────


class _Data:
    pass


def test_userdata_and_transport_live_only_with_the_session():
    transport = MemoryTransport()
    session = cli.Session("host", transport)
    data = _Data()
    session.cli_set_userdata(data)
    assert session.cli_get_userdata() is data

    data_ref = weakref.ref(data)
    transport_ref = weakref.ref(transport)
    session.cli_free()
    del session, data, transport
    gc.collect()
    assert data_ref() is None and transport_ref() is None  # nothing global keeps them


def test_dropped_session_frees_its_memory():
    session = cli.Session("host", MemoryTransport())
    free_memory = session._free_memory
    assert free_memory.alive
    del session
    gc.collect()
    assert not free_memory.alive  # freed by the finalizer, without cli_free()


# ── Commands ─────────────────────────────────────────────────────────────────


def test_command_receives_argv_and_prints(setup):
    session, transport = setup
    calls = []

    def handler(s, cmd, argc, argv):
        calls.append((cmd, argc, list(argv)))
        s.cli_println("handled %d", argc)

    show = session.cli_add_command(cli.CLI_CMD_ROOT, "show", lambda *a: None)
    assert session.cli_add_command(show, "thing", handler, help="A thing") >= 0
    started(session, transport)

    out = run(session, transport, "show thing alpha beta\r")
    assert calls == [("thing", 3, ["thing", "alpha", "beta"])]  # argv[0] is the command word
    assert "handled 3" in out


def test_cli_exec_runs_handler_and_reports_unknown(setup):
    session, _ = setup
    ran = []
    session.cli_add_command(cli.CLI_CMD_ROOT, "ping", lambda s, c, n, a: ran.append(c))
    assert session.cli_exec("ping") == cli.CLI_OK
    assert ran == ["ping"]
    assert session.cli_exec("nosuchcommand") != cli.CLI_OK


def test_builtin_runs_in_a_submenu_top_level_command_does_not(setup):
    session, transport = setup
    ran = []
    menu = session.cli_add_command(cli.CLI_CMD_ROOT, "menu", lambda *a: None)
    session.cli_add_command(menu, "item", lambda s, c, n, a: ran.append(c))
    session.cli_add_command(cli.CLI_CMD_BUILTIN, "anywhere", lambda s, c, n, a: ran.append(c))
    session.cli_add_command(cli.CLI_CMD_ROOT, "toponly", lambda s, c, n, a: ran.append(c))
    started(session, transport)

    run(session, transport, "menu\r")
    out = run(session, transport, "anywhere\r") + run(session, transport, "toponly\r")
    assert ran == ["anywhere"]
    assert "Unknown command: toponly" in out


def test_command_exception_is_raised_to_the_caller(setup):
    session, _ = setup

    def broken(s, cmd, argc, argv):
        raise ValueError("handler failed")

    session.cli_add_command(cli.CLI_CMD_ROOT, "boom", broken)
    with pytest.raises(ValueError, match="handler failed"):
        session.cli_exec("boom")
    # The session is still usable afterwards
    ran = []
    session.cli_add_command(cli.CLI_CMD_ROOT, "ok", lambda s, c, n, a: ran.append(c))
    assert session.cli_exec("ok") == cli.CLI_OK
    assert ran == ["ok"]


def test_print_cb_receives_output(setup):
    session, _ = setup
    seen = []
    session.cli_set_print_cb(lambda s, text, kind: seen.append((text, kind)))
    session.cli_add_command(cli.CLI_CMD_ROOT, "say", lambda s, c, n, a: s.cli_println("hello"))
    session.cli_exec("say")
    assert any("hello" in text and kind == cli.PRINT_KIND_PRINTLN for text, kind in seen)


# ── Authentication ───────────────────────────────────────────────────────────


def _login_session(session, transport, auth_cb):
    session.cli_add_builtin_commands()
    session.cli_require_authorization(True)
    session.cli_set_authorization_cb(auth_cb)
    assert "Username:" in started(session, transport)


def test_authorization_cb_gets_credentials_and_grants(setup):
    session, transport = setup
    seen = []

    def auth(user, password):
        seen.append((user, password))
        return cli.CLI_OK if password == "pw" else cli.CLI_ERR_AUTH

    ran = []
    session.cli_add_command(cli.CLI_CMD_ROOT, "probe", lambda s, c, n, a: ran.append(c))
    _login_session(session, transport, auth)

    run(session, transport, "admin\rpw\r")
    assert seen == [("admin", "pw")]
    run(session, transport, "probe\r")
    assert ran == ["probe"]


def test_authorization_cb_refusal_keeps_session_locked(setup):
    session, transport = setup
    ran = []
    session.cli_add_command(cli.CLI_CMD_ROOT, "probe", lambda s, c, n, a: ran.append(c))
    _login_session(session, transport, lambda u, p: cli.CLI_ERR_AUTH)

    out = run(session, transport, "admin\rwrong\r")
    assert "Username:" in out
    run(session, transport, "probe\r")
    assert ran == []


@pytest.mark.parametrize("bad_result", [None, "ok", 0.0])
def test_authorization_cb_without_int_verdict_refuses(setup, bad_result):
    session, transport = setup
    ran = []
    session.cli_add_command(cli.CLI_CMD_ROOT, "probe", lambda s, c, n, a: ran.append(c))
    _login_session(session, transport, lambda u, p: bad_result)

    with pytest.raises(TypeError, match="authorization callback must return an int"):
        run(session, transport, "admin\rpw\r")
    run(session, transport, "probe\r")
    assert ran == []


def test_authorization_cb_exception_refuses_and_is_raised(setup):
    session, transport = setup
    ran = []

    def auth(user, password):
        raise RuntimeError("directory unavailable")

    session.cli_add_command(cli.CLI_CMD_ROOT, "probe", lambda s, c, n, a: ran.append(c))
    _login_session(session, transport, auth)

    with pytest.raises(RuntimeError, match="directory unavailable"):
        run(session, transport, "admin\rpw\r")
    run(session, transport, "probe\r")
    assert ran == []


def test_add_user_login(setup):
    session, transport = setup
    session.cli_add_builtin_commands()
    assert session.cli_add_user("alice", "pw", cli.PRIV_USER) == cli.CLI_OK
    session.cli_require_authorization(True)
    ran = []
    session.cli_add_command(cli.CLI_CMD_ROOT, "probe", lambda s, c, n, a: ran.append(c))
    assert "Username:" in started(session, transport)

    run(session, transport, "alice\rpw\rprobe\r")
    assert ran == ["probe"]


def test_enable_cb_and_mode_change_cb(setup):
    session, transport = setup
    session.cli_add_builtin_commands()
    seen = []
    modes = []

    def enable(user, password):
        seen.append(password)
        return cli.CLI_OK if password == "secret" else cli.CLI_ERR_AUTH

    session.cli_set_enable_cb(enable)
    session.cli_set_mode_change_cb(lambda s, mode, priv: modes.append((mode, priv)))
    started(session, transport)

    run(session, transport, "enable\rsecret\r")
    assert seen == ["secret"]
    assert session.cli_get_mode() == cli.MODE_ENABLE
    assert modes and modes[-1][0] == cli.MODE_ENABLE


def test_command_log_cb_and_username(setup):
    session, transport = setup
    session.cli_add_builtin_commands()
    assert session.cli_add_user("alice", "pw", cli.PRIV_USER) == cli.CLI_OK
    session.cli_require_authorization(True)
    session.cli_add_command(cli.CLI_CMD_ROOT, "probe", lambda s, c, n, a: cli.CLI_OK)
    logged = []
    session.cli_set_command_log_cb(
        lambda s, mode, argv, rc: logged.append((s.cli_get_username(), mode, argv, rc)))
    started(session, transport)
    assert session.cli_get_username() == ""

    run(session, transport, "alice\rpw\rprobe \"a b\"\rbogus\r")
    assert session.cli_get_username() == "alice"
    assert logged == [("alice", cli.MODE_EXEC, ["probe", "a b"], cli.CLI_OK),
                      ("alice", cli.MODE_EXEC, ["bogus"], cli.CLI_ERR)]

    session.cli_set_command_log_cb(None)
    run(session, transport, "probe\r")
    assert len(logged) == 2


def test_callbacks_cleared_with_none(setup):
    session, transport = setup
    session.cli_add_builtin_commands()
    modes = []
    session.cli_set_mode_change_cb(lambda s, mode, priv: modes.append(mode))
    for name in ("cli_set_enable_cb", "cli_set_exit_cb", "cli_set_quit_cb",
                 "cli_set_mode_change_cb", "cli_set_command_log_cb", "cli_set_time_source",
                 "cli_set_periodic_cb", "cli_set_authorization_cb", "cli_set_print_transport_cb",
                 "cli_set_print_cb"):
        getattr(session, name)(None)
    session.cli_set_idle_timeout_cb(5, None)
    started(session, transport)

    run(session, transport, "enable\r")
    assert session.cli_get_mode() == cli.MODE_ENABLE
    assert modes == []


def test_enable_cb_exception_refuses_and_is_raised(setup):
    session, transport = setup
    session.cli_add_builtin_commands()

    def enable(user, password):
        raise RuntimeError("enable check failed")

    session.cli_set_enable_cb(enable)
    started(session, transport)

    with pytest.raises(RuntimeError, match="enable check failed"):
        run(session, transport, "enable\rsecret\r")
    assert session.cli_get_mode() != cli.MODE_ENABLE


# ── Text the engine cuts inside a UTF-8 character ────────────────────────────


def test_cut_utf8_output_reaches_print_transport_cb(setup):
    """A line longer than the engine's output buffer is cut, here inside a two-byte
    character: the callback still gets the text (the cut byte as a surrogate), not a
    decode error, and turning it back into bytes gives exactly what the engine wrote."""
    session, _ = setup
    lines = []
    session.cli_set_print_transport_cb(lambda s, line: lines.append(line))
    text = "é" * 1500  # 3000 bytes of UTF-8: more than one output buffer
    session.cli_println(text)

    raw = "".join(lines).encode("utf-8", "surrogateescape")
    assert raw and text.encode("utf-8").startswith(raw)
    assert "".join(lines)[-1] == "\udcc3"  # cut after the first byte of a character


# ── Timing statistics ────────────────────────────────────────────────────────


def test_tick_stats(setup):
    session, transport = setup
    clock = [0]

    def micros(ctx):
        clock[0] += 5
        return clock[0]

    session.cli_set_micros_source(micros)
    session.cli_tick_stats_reset()
    started(session, transport)
    run(session, transport, "\r\r\r")
    stats = session.cli_tick_stats_get()
    assert set(stats) == {"min_us", "max_us", "avg_us", "count"}
    assert stats["count"] > 0


# ── Helpers ──────────────────────────────────────────────────────────────────


def _repo_file(name: str) -> str:
    return os.path.join(os.path.dirname(__file__), "..", "..", "..", name)
