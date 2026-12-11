"""
OpenLibCLI Telnet server for MicroPython network boards (Pico W, ESP32, ...) and the unix
port.

Copy cli_transport_telnet.py, cli_telnet.py (the Telnet protocol, from
bindings/python/src/openlibcli), wifi_conn_mgr.py (micropython/ in the wifi_conn_mgr
library, the git submodule examples-embedded/libs/wifi_conn_mgr) and this file to the board,
set WIFI_SSID and WIFI_PASSWORD below, and run it; then connect with
`telnet <board address> 2323`. One client at a time: a client that connects while a session
runs is turned away.

The WiFi connection is wifi_conn_mgr's: it joins, backs off after a failure, waits for the
driver's own recovery, and restarts the radio after repeated failures. `show wifi` shows its
state, and a radio restart ends the session (its connection is gone).
"""

import select
import socket

import openlibcli
import wifi_conn_mgr
from cli_transport_telnet import TelnetTransport

WIFI_SSID = "your-network"
WIFI_PASSWORD = "your-password"

PORT = 2323

# Longest wait for input in the session loop (the engine's CLI_TRANSPORT_POLL_MS): timers
# such as the idle timeout still run in between. The WiFi manager shortens it to its own
# poll period (50 ms).
POLL_MS = 1000

BANNER = (
    "************************************************************\r\n"
    "*             OpenLibCLI  --  Telnet Transport             *\r\n"
    "*                 MicroPython | PicoCLI Demo               *\r\n"
    "************************************************************"
)

try:
    import network
except ImportError:
    network = None  # a host port (unix): the host's network is used

try:
    from machine import Pin  # type: ignore
    try:
        _led = Pin('LED', Pin.OUT)
    except Exception:
        _led = Pin(25, Pin.OUT)
except Exception:
    _led = None

# What `led` last set. On the Pico W the LED is on the WiFi chip, which a radio restart
# powers off: the WiFi event callback sets it again.
_led_value = 0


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


def demo_register_commands(session, wifi):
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

    def cmd_show_wifi(s, cmd, argc, argv):
        for line in wifi_conn_mgr.status_lines(wifi):
            s.cli_println(line)
        return openlibcli.CLI_OK

    session.cli_add_command(
        show_h, "wifi", cmd_show_wifi,
        openlibcli.PRIV_USER, openlibcli.MODE_ANY,
        "WiFi state, connection and counters",
    )

    def cmd_led(s, cmd, argc, argv):
        global _led_value
        if argc < 2:
            s.cli_println("Usage: led <on|off>")
            return openlibcli.CLI_ERR
        if _led is None:
            s.cli_println("No LED pin available")
            return openlibcli.CLI_ERR
        if argv[1] == "on":
            _led_value = 1
            _led.value(1)
            s.cli_println("LED turned on")
        elif argv[1] == "off":
            _led_value = 0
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


def wifi_start():
    """Bring the station up (the boot bring-up; after repeated failures the manager restarts
    the radio itself) and start the manager, which joins from its first poll(). A host port
    (unix) uses the host's network."""
    wlan = None
    if network is not None and hasattr(network, "WLAN"):
        wlan = network.WLAN(network.STA_IF)
        wlan.active(True)
    wifi = wifi_conn_mgr.WifiConnMgr(wifi_conn_mgr.link_for(wlan), WIFI_SSID, WIFI_PASSWORD)

    def wifi_event(event):
        """The manager's events: the log line, and what the demo does on them."""
        line = "WIFI " + wifi_conn_mgr.EVENT_NAMES[event.id]
        if event.reason != wifi_conn_mgr.NONE:
            line += " reason=" + wifi_conn_mgr.REASON_NAMES[event.reason]
        if event.id == wifi_conn_mgr.EVENT_FAILED:
            line += " code=%d retry_ms=%d" % (event.raw, event.retry_ms)
        print(line)
        if event.id == wifi_conn_mgr.EVENT_CONNECTED:
            print("WiFi connected: %s (telnet port %d)" % (wifi.info()["ip"] or "host network",
                                                          PORT))
        elif event.id == wifi_conn_mgr.EVENT_RADIO_RESTARTED and _led is not None:
            # On the Pico W the LED is on the WiFi chip, which the restart powered off
            _led.value(_led_value)

    wifi.set_event_cb(wifi_event)
    print("Connecting to %s ..." % WIFI_SSID)
    wifi.start()
    return wifi


def ready(poller, timeout_ms):
    """Whether the socket registered with poller is ready within timeout_ms."""
    for _ in poller.ipoll(timeout_ms):  # ipoll(): no allocation per call
        return True
    return False


def turn_away(listener, waiting):
    """Close the connections of clients that came while a session runs."""
    while ready(waiting, 0):
        client, _ = listener.accept()
        client.close()


def serve(client, session_num, listener, waiting, wifi):
    """Run a session for one client until its connection ends or the radio restarts; return
    the engine's result."""
    transport = TelnetTransport(client)
    session = openlibcli.Session("PicoCLI", transport)
    # The client's window width (NAWS) goes to the line editor, also after a resize
    transport.set_session(session)
    demo_setup_session(session, DemoAppData(session_num, 12345, 11000), session_num, 12345,
                       11000, BANNER)
    demo_register_commands(session, wifi)
    restarts = wifi.counters["radio_restarts"]

    session.cli_start()
    try:
        while True:
            turn_away(listener, waiting)
            wait_ms = min(POLL_MS, wifi.poll())
            if wifi.counters["radio_restarts"] != restarts:
                # A radio restart since the session began: its connection is gone. (A client
                # that is unreachable otherwise ends through the transport's keepalive probes.)
                print("WiFi radio restarted: ending the session")
                return openlibcli.CLI_OK
            # Wait for input (timers still run in between). Not before the banner and the
            # first prompt, which are shown at once.
            if session.cli_get_session_state() == openlibcli.SESSION_RUN:
                transport.wait(wait_ms)
            rc = session.cli_session_engine()
            if rc != openlibcli.CLI_OK:
                return rc
    finally:
        session.cli_free()
        transport.close()


def main():
    wifi = wifi_start()

    listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(socket.getaddrinfo("0.0.0.0", PORT)[0][-1])
    listener.listen(1)
    waiting = select.poll()
    waiting.register(listener, select.POLLIN)
    print("Telnet server listening on port %d" % PORT)

    session_num = 0
    try:
        # One session at a time; when it ends the next client is accepted. The listening
        # socket is bound to any address, so it keeps working across a rejoin.
        while True:
            if not ready(waiting, min(POLL_MS, wifi.poll())):
                continue
            client, _ = listener.accept()
            session_num += 1
            print("Client connected (session %d)" % session_num)
            rc = serve(client, session_num, listener, waiting, wifi)
            print("Session %d ended (rc=%d)" % (session_num, rc))
    finally:
        waiting.unregister(listener)
        listener.close()


main()
