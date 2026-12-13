"""Tests for the openlibcli MicroPython module.

Run with a MicroPython that has the module built in, for example the unix port built by
scripts/build_micropython_unix.sh (or the Windows port: scripts\\build_micropython_windows.bat):

    ../build/linux/micropython-<version>/unix/micropython test_openlibcli.py
"""

import time

import openlibcli as cli


class MemoryTransport:
    """Input is fed with feed(); everything the engine writes lands in output."""

    def __init__(self):
        self.pending = bytearray()
        self.output = bytearray()
        self.fail_write = None

    def feed(self, data):
        self.pending.extend(data)

    def available(self):
        return len(self.pending)

    def read(self):
        byte = self.pending[0]
        self.pending = self.pending[1:]
        return byte

    def write(self, data):
        if self.fail_write is not None:
            raise self.fail_write
        assert isinstance(data, bytes), "write() gets bytes"
        self.output.extend(data)
        return len(data)

    def take(self):
        out = bytes(self.output)
        self.output = bytearray()
        return out


def run(session, transport, data=b""):
    """Feed data, tick the engine until it is consumed, return what was written."""
    transport.feed(data)
    for _ in range(100):
        session.cli_session_engine()
        if not transport.pending:
            break
    session.cli_session_engine()
    return transport.take()


def new_session():
    transport = MemoryTransport()
    session = cli.Session("mp", transport, 64)
    session.cli_add_builtin_commands()
    return session, transport


def started(session, transport):
    session.cli_start()
    return run(session, transport)


def test_constants():
    assert (cli.CLI_OK, cli.CLI_ERR, cli.CLI_ERR_QUIT, cli.CLI_ERR_AUTH) == (0, -1, -2, -4)
    assert (cli.CLI_CMD_ROOT, cli.CLI_CMD_INVALID, cli.CLI_CMD_BUILTIN) == (-2, -1, -3)
    assert (cli.PRIV_USER, cli.PRIV_PRIVILEGED) == (0, 10)
    assert (cli.MODE_ANY, cli.MODE_EXEC, cli.MODE_ENABLE, cli.MODE_CONFIG) == (0, 1, 2, 3)
    assert cli.MODE_USER_BASE == 20
    assert cli.ENGINE_VERSION.count(".") == 2, cli.ENGINE_VERSION
    assert (cli.SESSION_INIT, cli.SESSION_SHOW_BANNER, cli.SESSION_RUN, cli.SESSION_STOP) == (0, 1, 2, 3)
    assert (cli.EXIT_ROOT_POLICY_CLOSE_SESSION, cli.EXIT_ROOT_POLICY_RESET_SESSION,
            cli.EXIT_ROOT_POLICY_IGNORE) == (0, 1, 2)
    assert (cli.QUIT_POLICY_CLOSE_SESSION, cli.QUIT_POLICY_RESET_SESSION,
            cli.QUIT_POLICY_IGNORE) == (0, 1, 2)
    assert (cli.IDLE_TIMEOUT_MODE_CLOSE, cli.IDLE_TIMEOUT_MODE_RESET_SESSION,
            cli.IDLE_TIMEOUT_MODE_IGNORE) == (0, 1, 2)
    assert (cli.AUTH_FAILURE_MODE_CLOSE, cli.AUTH_FAILURE_MODE_LOCKOUT) == (0, 1)


def test_same_name_under_two_parents():
    session, transport = new_session()
    calls = []
    show = session.cli_add_command(cli.CLI_CMD_ROOT, "show", None, cli.PRIV_USER, cli.MODE_ANY, None)
    debug = session.cli_add_command(cli.CLI_CMD_ROOT, "debug", None, cli.PRIV_USER, cli.MODE_ANY, None)
    assert show >= 0 and debug >= 0, (show, debug)
    session.cli_add_command(show, "interface", lambda s, c, n, a: calls.append(("show", a)),
                            cli.PRIV_USER, cli.MODE_ANY, "Show an interface")
    session.cli_add_command(debug, "interface", lambda s, c, n, a: calls.append(("debug", a)),
                            cli.PRIV_USER, cli.MODE_ANY, "Debug an interface")
    started(session, transport)

    run(session, transport, b"show interface eth0\r")
    run(session, transport, b"debug interface eth1\r")
    assert calls == [("show", ["interface", "eth0"]), ("debug", ["interface", "eth1"])], calls


def test_builtin_runs_in_a_submenu_top_level_command_does_not():
    session, transport = new_session()
    ran = []
    menu = session.cli_add_command(cli.CLI_CMD_ROOT, "menu", lambda s, c, n, a: None,
                                   cli.PRIV_USER, cli.MODE_ANY, "")
    session.cli_add_command(menu, "item", lambda s, c, n, a: ran.append(c),
                            cli.PRIV_USER, cli.MODE_ANY, "")
    session.cli_add_command(cli.CLI_CMD_BUILTIN, "anywhere", lambda s, c, n, a: ran.append(c),
                            cli.PRIV_USER, cli.MODE_ANY, "")
    session.cli_add_command(cli.CLI_CMD_ROOT, "toponly", lambda s, c, n, a: ran.append(c),
                            cli.PRIV_USER, cli.MODE_ANY, "")
    started(session, transport)

    run(session, transport, b"menu\r")
    out = run(session, transport, b"anywhere\r") + run(session, transport, b"toponly\r")
    assert ran == ["anywhere"], ran
    assert b"Unknown command: toponly" in out, out


def test_handler_output_and_result():
    session, transport = new_session()

    def handler(s, cmd, argc, argv):
        s.cli_println("ran %s with %d" % (cmd, argc))
        return cli.CLI_OK

    session.cli_add_command(cli.CLI_CMD_ROOT, "probe", handler, cli.PRIV_USER, cli.MODE_ANY, "")
    started(session, transport)
    out = run(session, transport, b"probe a b\r")
    assert b"ran probe with 3" in out, out


def test_handler_exception_is_raised_after_the_engine_call():
    session, transport = new_session()
    ran = []

    def broken(s, cmd, argc, argv):
        raise ValueError("handler failed")

    session.cli_add_command(cli.CLI_CMD_ROOT, "boom", broken, cli.PRIV_USER, cli.MODE_ANY, "")
    session.cli_add_command(cli.CLI_CMD_ROOT, "ok", lambda s, c, n, a: ran.append(c),
                            cli.PRIV_USER, cli.MODE_ANY, "")
    started(session, transport)

    raised = None
    try:
        run(session, transport, b"boom\r")
    except ValueError as e:
        raised = e
    assert raised is not None and str(raised) == "handler failed", raised
    run(session, transport, b"ok\r")  # the engine was not left half-way
    assert ran == ["ok"], ran


def test_transport_exception_is_raised():
    """A write that raises is a failed write: the exception reaches Python, and the engine
    ends the session (it never writes to a failed transport again)."""
    session, transport = new_session()
    started(session, transport)
    transport.fail_write = OSError(5)
    raised = None
    try:
        session.cli_println("lost")
    except OSError as e:
        raised = e
    assert raised is not None
    transport.fail_write = None
    assert session.cli_session_engine() < 0


def test_login():
    session, transport = new_session()
    ran = []
    assert session.cli_add_user("alice", "pw", cli.PRIV_USER) == cli.CLI_OK
    session.cli_require_authorization(True)
    session.cli_add_command(cli.CLI_CMD_ROOT, "probe", lambda s, c, n, a: ran.append(c),
                            cli.PRIV_USER, cli.MODE_ANY, "")
    out = started(session, transport)
    assert b"Username:" in out, out

    out = run(session, transport, b"alice\rwrong\r")
    assert b"Username:" in out, out  # refused: asked again
    run(session, transport, b"alice\rpw\r")
    run(session, transport, b"probe\r")
    assert ran == ["probe"], ran


def test_cut_utf8_output_is_bytes():
    """The engine cuts a long line inside a two-byte character; write() gets the bytes
    (a str could not hold half a character)."""
    session, transport = new_session()
    started(session, transport)
    text = "é" * 1500  # 3000 bytes of UTF-8: more than one output buffer
    session.cli_println(text)  # no UnicodeError from the cut
    out = transport.take()
    assert b"\xc3\xa9" * 500 in out, len(out)


def test_userdata_and_setters():
    session, transport = new_session()
    data = {"rx": 1}
    session.cli_set_userdata(data)
    assert session.cli_get_userdata() is data
    assert session.cli_set_hostname("router") == cli.CLI_OK
    assert session.cli_set_banner("Welcome") == cli.CLI_OK
    assert session.cli_set_mode_name(cli.MODE_USER_BASE, "lab") == cli.CLI_OK
    assert session.cli_set_mode(cli.MODE_CONFIG) == cli.CLI_OK
    assert session.cli_get_mode() == cli.MODE_CONFIG


def test_session_state():
    session, transport = new_session()
    assert session.cli_get_session_state() == cli.SESSION_STOP  # until cli_start()
    started(session, transport)
    assert session.cli_get_session_state() == cli.SESSION_RUN


def test_terminal_width():
    session, transport = new_session()
    assert session.cli_get_terminal_width() == 0  # unknown
    session.cli_set_terminal_width(132)
    assert session.cli_get_terminal_width() == 132


def test_ansi_off():
    """A plain terminal is never sent VT100 sequences (here: the width query at the start)."""
    outputs = []
    for ansi in (True, False):
        transport = MemoryTransport()
        session = cli.Session("mp", transport, 64)
        session.cli_set_ansi_supported(ansi)
        session.cli_add_builtin_commands()
        outputs.append(started(session, transport))
    assert b"\x1b[" in outputs[0], outputs[0]
    assert b"\x1b" not in outputs[1], outputs[1]


def test_exit_and_quit_policies():
    for command, set_policy, close in (
            (b"exit\r", "cli_set_exit_root_policy", cli.EXIT_ROOT_POLICY_CLOSE_SESSION),
            (b"quit\r", "cli_set_quit_policy", cli.QUIT_POLICY_CLOSE_SESSION)):
        session, transport = new_session()
        session.cli_set_banner("Hello")
        started(session, transport)
        out = run(session, transport, command)  # the module's default: start again
        assert b"Hello" in out, out
        assert session.cli_get_session_state() == cli.SESSION_RUN

        getattr(session, set_policy)(close)
        transport.feed(command)
        results = [session.cli_session_engine() for _ in range(len(command) + 2)]
        assert cli.CLI_ERR_QUIT in results, (command, results)


def failed_logins(mode):
    """Three failed logins under the given failure mode: the engine's results."""
    session, transport = new_session()
    session.cli_add_user("alice", "pw", cli.PRIV_USER)
    session.cli_require_authorization(True)
    session.cli_set_auth_failure_mode(mode)
    started(session, transport)
    transport.feed(b"alice\rwrong\r" * 3)
    results = []
    while transport.pending and len(results) < 200:
        results.append(session.cli_session_engine())
    results.append(session.cli_session_engine())
    return results


def test_auth_failure_mode():
    assert cli.CLI_ERR_AUTH in failed_logins(cli.AUTH_FAILURE_MODE_CLOSE)
    results = failed_logins(cli.AUTH_FAILURE_MODE_LOCKOUT)
    assert all(rc == cli.CLI_OK for rc in results), results  # locked, not ended


def test_idle_timeout_mode():
    session, transport = new_session()
    session.cli_set_idle_timeout(1)
    session.cli_set_idle_timeout_mode(cli.IDLE_TIMEOUT_MODE_CLOSE)
    started(session, transport)
    deadline = time.ticks_add(time.ticks_ms(), 3500)
    rc = cli.CLI_OK
    while rc == cli.CLI_OK and time.ticks_diff(deadline, time.ticks_ms()) > 0:
        rc = session.cli_session_engine()
        time.sleep_ms(50)
    assert rc < 0, rc  # idle for a second: the session was closed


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
