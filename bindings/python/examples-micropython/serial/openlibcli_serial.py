"""
OpenLibCLI on the serial console (USB CDC or UART) of a MicroPython board.

Copy cli_transport_serial.py and this file to the board and run it; then connect with a
serial terminal at 115200 baud.
"""

import openlibcli
from cli_transport_serial import SerialTransport

try:
    from machine import Pin  # type: ignore
    try:
        _led = Pin('LED', Pin.OUT)
    except Exception:
        _led = Pin(25, Pin.OUT)
except Exception:
    _led = None

# Longest wait for input in the session loop (the engine's CLI_TRANSPORT_POLL_MS): timers
# such as the idle timeout still run in between.
POLL_MS = 1000


class DemoAppData:
    def __init__(self, session_id, rx_packets, tx_packets):
        self.session_id = session_id
        self.rx_packets = rx_packets
        self.tx_packets = tx_packets


def demo_periodic_cb(session):
    app = session.cli_get_userdata()
    if app:
        app.rx_packets += 7
        app.tx_packets += 3
    return openlibcli.CLI_OK


def demo_setup_session(session, app, session_id, rx_packets, tx_packets, banner):
    app.session_id = session_id
    app.rx_packets = rx_packets
    app.tx_packets = tx_packets
    session.cli_set_userdata(app)
    session.cli_set_banner(banner)

    # Normally for RTOS / bare-metal devices: 'exit' / 'quit' and the idle timeout start the
    # session again at the banner and login, and failed logins lock the input for a while.
    session.cli_set_exit_root_policy(openlibcli.EXIT_ROOT_POLICY_RESET_SESSION)
    session.cli_set_quit_policy(openlibcli.QUIT_POLICY_RESET_SESSION)
    session.cli_set_idle_timeout(60)
    session.cli_set_idle_timeout_mode(openlibcli.IDLE_TIMEOUT_MODE_RESET_SESSION)
    session.cli_set_auth_failure_mode(openlibcli.AUTH_FAILURE_MODE_LOCKOUT)

    session.cli_set_enable_secret("cisco")
    session.cli_set_mode_name(openlibcli.MODE_CONFIG, "config")
    session.cli_add_user("admin", "admin", openlibcli.PRIV_PRIVILEGED)
    session.cli_add_user("guest", "guest", openlibcli.PRIV_USER)
    session.cli_require_authorization(True)
    session.cli_set_periodic_cb(demo_periodic_cb)
    session.cli_set_periodic_interval(5)


def demo_register_commands(session):
    session.cli_add_builtin_commands()

    def cmd_hostname(s, cmd, argc, argv):
        if argc < 2:
            s.cli_println("Usage: hostname <name>")
            return openlibcli.CLI_ERR
        s.cli_set_hostname(argv[1])
        s.cli_println("Hostname set to: " + argv[1])
        return openlibcli.CLI_OK

    session.cli_add_command(
        openlibcli.CLI_CMD_ROOT, "hostname", cmd_hostname,
        openlibcli.PRIV_PRIVILEGED, openlibcli.MODE_CONFIG,
        "Set system hostname",
    )

    show_h = session.cli_add_command(
        openlibcli.CLI_CMD_ROOT, "show", None,  # a submenu: no handler of its own
        openlibcli.PRIV_USER, openlibcli.MODE_ANY,
        "Show system information",
    )

    def cmd_show_version(s, cmd, argc, argv):
        s.cli_println("OpenLibCLI Library version: " + openlibcli.ENGINE_VERSION)
        s.cli_println("Platforms   : Embedded (MicroPython)")
        s.cli_println("Transports  : Serial (USB CDC, UART), Telnet")
        s.cli_println("Python port : MicroPython")
        return openlibcli.CLI_OK

    session.cli_add_command(
        show_h, "version", cmd_show_version,
        openlibcli.PRIV_USER, openlibcli.MODE_ANY,
        "Show software version",
    )

    def cmd_show_counters(s, cmd, argc, argv):
        app = s.cli_get_userdata()
        if app:
            s.cli_println("RX packets : " + str(app.rx_packets))
            s.cli_println("TX packets : " + str(app.tx_packets))
        return openlibcli.CLI_OK

    session.cli_add_command(
        show_h, "counters", cmd_show_counters,
        openlibcli.PRIV_USER, openlibcli.MODE_ANY,
        "Show packet counters",
    )

    def cmd_show_interfaces(s, cmd, argc, argv):
        s.cli_println("Interface GigE0/0  status up")
        s.cli_println("Interface GigE0/1  status down")
        s.cli_println("Interface GigE0/2  status up")
        return openlibcli.CLI_OK

    session.cli_add_command(
        show_h, "interfaces", cmd_show_interfaces,
        openlibcli.PRIV_USER, openlibcli.MODE_ANY,
        "Show interface status",
    )

    def cmd_led(s, cmd, argc, argv):
        if argc < 2:
            s.cli_println("Usage: led <on|off>")
            return openlibcli.CLI_ERR
        if _led is None:
            s.cli_println("No LED pin available")
            return openlibcli.CLI_ERR
        if argv[1] == "on":
            _led.value(1)
            s.cli_println("LED turned on")
        elif argv[1] == "off":
            _led.value(0)
            s.cli_println("LED turned off")
        else:
            s.cli_println("Invalid state. Use 'on' or 'off'")
            return openlibcli.CLI_ERR
        return openlibcli.CLI_OK

    session.cli_add_command(
        openlibcli.CLI_CMD_ROOT, "led", cmd_led,
        openlibcli.PRIV_USER, openlibcli.MODE_ANY,
        "Set LED state (on/off)",
    )

    def cmd_reboot(s, cmd, argc, argv):
        s.cli_println("System reload scheduled.")
        s.cli_println("(Demo mode: no actual reload performed)")
        return openlibcli.CLI_OK

    session.cli_add_command(
        openlibcli.CLI_CMD_ROOT, "reboot", cmd_reboot,
        openlibcli.PRIV_PRIVILEGED, openlibcli.MODE_ENABLE,
        "Reload / reboot the system",
    )

    APP_MODE_CALCULATOR = openlibcli.MODE_USER_BASE
    APP_MODE_ARITHMETIC = openlibcli.MODE_USER_BASE + 1

    def cmd_calculator(s, cmd, argc, argv):
        s.cli_set_mode_name(APP_MODE_CALCULATOR, "")
        s.cli_set_mode_name(APP_MODE_ARITHMETIC, "")
        s.cli_set_mode(APP_MODE_CALCULATOR)
        return openlibcli.CLI_OK

    calc_h = session.cli_add_command(
        openlibcli.CLI_CMD_ROOT, "calc", cmd_calculator,
        openlibcli.PRIV_USER, openlibcli.MODE_EXEC,
        "Enter calc menu",
    )

    def cmd_arithmetic(s, cmd, argc, argv):
        s.cli_set_mode(APP_MODE_ARITHMETIC)
        return openlibcli.CLI_OK

    arith_h = session.cli_add_command(
        calc_h, "arith", cmd_arithmetic,
        openlibcli.PRIV_USER, openlibcli.MODE_ANY,
        "Enter arithmetic submenu",
    )

    def cmd_add(s, cmd, argc, argv):
        if argc < 3 or argc > 4:
            s.cli_println("Usage: add <a> <b>  or  add <a> + <b>")
            return openlibcli.CLI_ERR
        if argc == 4 and argv[2] != "+":
            s.cli_println("Usage: add <a> + <b>")
            return openlibcli.CLI_ERR
        try:
            a = int(argv[1])
            b = int(argv[argc - 1])
            s.cli_println(str(a + b))
        except ValueError:
            s.cli_println("Error: arguments must be integers")
            return openlibcli.CLI_ERR
        return openlibcli.CLI_OK

    session.cli_add_command(
        arith_h, "add", cmd_add,
        openlibcli.PRIV_USER, openlibcli.MODE_ANY,
        "Add two numbers (add <a> <b>)",
    )

    def cmd_sub(s, cmd, argc, argv):
        if argc < 3 or argc > 4:
            s.cli_println("Usage: sub <a> <b>  or  sub <a> - <b>")
            return openlibcli.CLI_ERR
        if argc == 4 and argv[2] != "-":
            s.cli_println("Usage: sub <a> - <b>")
            return openlibcli.CLI_ERR
        try:
            a = int(argv[1])
            b = int(argv[argc - 1])
            s.cli_println(str(a - b))
        except ValueError:
            s.cli_println("Error: arguments must be integers")
            return openlibcli.CLI_ERR
        return openlibcli.CLI_OK

    session.cli_add_command(
        arith_h, "sub", cmd_sub,
        openlibcli.PRIV_USER, openlibcli.MODE_ANY,
        "Subtract two numbers (sub <a> <b>)",
    )


print("Starting OpenLibCLI on Pico USB Serial (REPL)...")

transport = SerialTransport()
session = openlibcli.Session("PicoCLI", transport)

app = DemoAppData(1, 0, 0)
demo_setup_session(session, app, 1, 0, 0, "Welcome to PicoCLI Demo")
demo_register_commands(session)

session.cli_start()

try:
    while True:
        # Wait for input (timers still run in between). Not before the banner and the first
        # prompt, which are shown at once.
        if session.cli_get_session_state() == openlibcli.SESSION_RUN:
            transport.wait(POLL_MS)
        if session.cli_session_engine() != openlibcli.CLI_OK:
            if transport.ended:
                break
            # A serial line cannot reconnect: a session that ended starts again with the
            # banner and login.
            session.cli_start()
finally:
    session.cli_free()
