"""Minimal use of the openlibcli native module: one command, input and output in memory.

Copy dist/openlibcli-<arch>.mpy to the board as openlibcli.mpy, then run this file
(e.g. mpremote run basic.py).
"""
import openlibcli


class MemoryTransport:
    def __init__(self):
        self.pending = bytearray()
        self.output = bytearray()

    def available(self):
        return len(self.pending)

    def read(self):
        byte = self.pending[0]
        self.pending = self.pending[1:]
        return byte

    def write(self, data):
        self.output.extend(data)
        return len(data)


def greet(session, cmd, argc, argv):
    session.cli_println("You typed: " + " ".join(argv))


transport = MemoryTransport()
s = openlibcli.Session("myhost", transport, 16)
s.cli_set_banner("Welcome!")
s.cli_add_builtin_commands()
s.cli_add_command(openlibcli.CLI_CMD_ROOT, "greet", greet,
                  openlibcli.PRIV_USER, openlibcli.MODE_ANY, "Greet the user")

s.cli_start()
transport.pending.extend(b"greet world\r")
for _ in range(8):
    s.cli_session_engine()
print(bytes(transport.output).decode())  # banner, prompt, "You typed: greet world", prompt
