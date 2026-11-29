"""
OpenLibCLI Telnet server for MicroPython network boards (Pico W, ESP32, ...) and the unix
port.

Copy cli_demo_setup.py, cli_transport_telnet.py and this file to the board, set WIFI_SSID and
WIFI_PASSWORD below, and run it; then connect with `telnet <board address> 2323`. One client
at a time: a client that connects while a session runs is turned away.
"""

import select
import socket
import sys
import time

import openlibcli
from cli_demo_setup import DemoAppData, demo_register_commands, demo_setup_session
from cli_transport_telnet import TelnetTransport

WIFI_SSID = "your-network"
WIFI_PASSWORD = "your-password"

PORT = 2323

# Longest wait for input in the session loop (the engine's CLI_TRANSPORT_POLL_MS): timers
# such as the idle timeout still run in between.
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


def wifi_connect():
    """Join the WiFi network, retrying until it succeeds.

    Return the interface, or None on a board without WiFi (or a host port).
    """
    if network is None or not hasattr(network, "WLAN"):
        return None
    wlan = network.WLAN(network.STA_IF)
    wlan.active(True)
    while not wlan.isconnected():
        print("Connecting to %s ..." % WIFI_SSID)
        wlan.connect(WIFI_SSID, WIFI_PASSWORD)
        deadline = time.ticks_add(time.ticks_ms(), 20000)  # each attempt: up to 20 s
        while not wlan.isconnected() and time.ticks_diff(deadline, time.ticks_ms()) > 0:
            time.sleep_ms(200)
        if not wlan.isconnected():
            print("WiFi connection failed (status %d), retrying" % wlan.status())
    print("WiFi connected:", wlan.ifconfig()[0])
    return wlan


def wifi_keep_connected(wlan):
    """Join the network again when the Pico W was dropped from it.

    Its WiFi chip rejoins by itself after a lost signal (connecting, then waiting for an
    address), but not after the access point disconnected it or an attempt failed. (ESP32
    reconnects by itself in every case.)
    """
    if wlan is not None and sys.platform == "rp2" and wlan.status() in (
            network.STAT_IDLE, network.STAT_CONNECT_FAIL, network.STAT_NO_AP_FOUND,
            network.STAT_WRONG_PASSWORD):
        wlan.connect(WIFI_SSID, WIFI_PASSWORD)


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


def serve(client, session_num, listener, waiting, wlan):
    """Run a session for one client until its connection ends; return the engine's result."""
    transport = TelnetTransport(client)
    session = openlibcli.Session("PicoCLI", transport)
    # The client's window width (NAWS) goes to the line editor, also after a resize
    transport.set_session(session)
    demo_setup_session(session, DemoAppData(session_num, 12345, 11000), session_num, 12345,
                       11000, BANNER)
    demo_register_commands(session)

    session.cli_start()
    try:
        while True:
            turn_away(listener, waiting)
            # A session whose client is unreachable after a rejoin ends through the
            # transport's keepalive probes
            wifi_keep_connected(wlan)
            # Wait for input (timers still run in between). Not before the banner and the
            # first prompt, which are shown at once.
            if session.cli_get_session_state() == openlibcli.SESSION_RUN:
                transport.wait(POLL_MS)
            rc = session.cli_session_engine()
            if rc != openlibcli.CLI_OK:
                return rc
    finally:
        session.cli_free()
        transport.close()


def main():
    wlan = wifi_connect()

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
            wifi_keep_connected(wlan)
            if not ready(waiting, POLL_MS):
                continue
            client, _ = listener.accept()
            session_num += 1
            print("Client connected (session %d)" % session_num)
            rc = serve(client, session_num, listener, waiting, wlan)
            print("Session %d ended (rc=%d)" % (session_num, rc))
    finally:
        waiting.unregister(listener)
        listener.close()


main()
