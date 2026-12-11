"""Types of cli_telnet.py, which has no annotations so that it also runs on MicroPython."""

from collections.abc import Callable

IAC: int
DONT: int
DO: int
WONT: int
WILL: int
SB: int
EL: int
EC: int
AYT: int
NOP: int
SE: int

TELNET_OPT_ECHO: int
TELNET_OPT_SGA: int
TELNET_OPT_NAWS: int
TELNET_OPT_LINEMODE: int

RX_SIZE: int
MAX_SB_LEN: int


class TelnetProtocol:
    def __init__(
        self,
        recv: Callable[[int], bytes | None],
        send: Callable[[bytes], bool],
        flush: Callable[[], bool] | None = ...,
    ) -> None: ...
    def negotiate(self) -> bool: ...
    def set_width_sink(self, sink: Callable[[int], object] | None) -> None: ...
    def pending(self) -> bool: ...
    def probe(self) -> bool: ...
    def available(self) -> int: ...
    def read(self) -> int: ...
    def write(self, data: bytes) -> int: ...
    def flush(self) -> int: ...
