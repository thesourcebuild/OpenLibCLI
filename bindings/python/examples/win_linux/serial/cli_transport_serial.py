"""
Serial (stdin / stdout) transport.

stdin and stdout as the process got them: a terminal (a console on Windows), a pipe or a
file. Input is read without waiting; the session loop waits for it with ``wait()``.
Output is written unbuffered, straight to the file descriptor / handle.

Before the session starts:

- ``vt_output_enable()`` has the Windows console interpret the VT100 sequences the CLI
  writes. When it returns False (stdout is not a console, or an old one), tell the session
  with ``cli_set_ansi_supported(False)`` before the built-in commands are registered.
- ``raw_mode_enable()`` passes a POSIX terminal's keys on at once and unechoed (Ctrl+C
  included). A Windows console needs no mode: its key events are read as they come.

After it ends, ``raw_mode_disable()`` and ``vt_output_disable()`` restore both.
"""

from __future__ import annotations

import os
import select
import sys
import time

from openlibcli.transports import BaseTransport, TRANSPORT_SERIAL

IS_WINDOWS = sys.platform == "win32"

# Console keys (virtual-key codes) that the line editor knows by their VT100 sequence
_VK_SEQUENCES = {
    0x26: b"\x1b[A",   # VK_UP
    0x28: b"\x1b[B",   # VK_DOWN
    0x27: b"\x1b[C",   # VK_RIGHT
    0x25: b"\x1b[D",   # VK_LEFT
    0x24: b"\x1b[H",   # VK_HOME
    0x23: b"\x1b[F",   # VK_END
    0x2E: b"\x1b[3~",  # VK_DELETE: not Ctrl+D, which quits on an empty line
}


def console_key_input(key_down: bool, virtual_key: int, char: int) -> bytes:
    """The CLI input for one Windows console key event.

    Keys are told apart by their virtual-key code, so a character is never taken for a key
    (0xE0 is 'à' in code page 1252, 'α' in 437). The arrows, Home, End and Delete become
    the VT100 sequences the line editor understands; a key that types a character (in the
    console's input code page) or a control code (Enter, Tab, Backspace, Esc, Ctrl+letter)
    gives that byte; other keys (function keys, Shift, ...) and key releases give none.
    """
    if not key_down:
        return b""
    sequence = _VK_SEQUENCES.get(virtual_key)
    if sequence is not None:
        return sequence
    return bytes((char,)) if char else b""


class SerialTransport(BaseTransport):
    TRANSPORT_KIND = TRANSPORT_SERIAL

    def __init__(self) -> None:
        super().__init__()
        if IS_WINDOWS:
            self._in = _GetStdHandle(_STD_INPUT_HANDLE)
            self._out = _GetStdHandle(_STD_OUTPUT_HANDLE)
            self._in_kind = _input_kind(self._in)
            self._key = b""       # the console key being delivered
            self._key_pos = 0     # its next byte
            self._key_repeat = 0  # further times it is delivered (held down)
            self._saved_out_mode: int | None = None
        else:
            self._rfd = sys.stdin.fileno()
            self._wfd = sys.stdout.fileno()
            self._saved_termios: list | None = None

    def wait(self, timeout: float) -> int:
        """Wait up to timeout seconds for input.

        Return 1 when it is there, 0 when not, -1 on error or at the end of the input.
        """
        result = self._available()
        if IS_WINDOWS:
            # A console handle is signalled while input events wait; one that brings no
            # input (focus, mouse, a resize) is discarded by the check, and the wait goes
            # on. A pipe handle is never signalled: it is checked again every few ms.
            deadline = time.monotonic() + timeout
            remaining = timeout
            while result == 0 and remaining > 0:
                if self._in_kind == _INPUT_CONSOLE:
                    ms = max(1, int(remaining * 1000))
                    if _WaitForSingleObject(self._in, ms) == _WAIT_FAILED:
                        result = -1
                else:
                    time.sleep(_PIPE_POLL_SECONDS)
                if result == 0:
                    result = self._available()
                remaining = deadline - time.monotonic()
        elif result == 0:
            result = _fd_readable(self._rfd, timeout)
        return result

    # ── Terminal modes ───────────────────────────────────────────────────────

    def vt_output_enable(self) -> bool:
        """Have the terminal interpret the VT100 sequences the CLI writes.

        Return False on Windows when stdout is not a console that can (Windows 10 and
        later). A POSIX terminal interprets them as it is.
        """
        if not IS_WINDOWS:
            return True
        mode = _wt.DWORD(0)
        if self._saved_out_mode is None and _GetConsoleMode(self._out, _ct.byref(mode)):
            if _SetConsoleMode(self._out, mode.value | _ENABLE_VIRTUAL_TERMINAL_PROCESSING):
                self._saved_out_mode = mode.value
        return self._saved_out_mode is not None

    def vt_output_disable(self) -> None:
        """Restore the console output mode changed by vt_output_enable()."""
        if IS_WINDOWS and self._saved_out_mode is not None:
            _SetConsoleMode(self._out, self._saved_out_mode)
            self._saved_out_mode = None

    def raw_mode_enable(self) -> None:
        """Pass a POSIX terminal's keys on at once and unechoed; Ctrl+C reaches the CLI.

        Nothing to do when stdin is not a terminal, or on Windows.
        """
        if IS_WINDOWS or self._saved_termios is not None or not os.isatty(self._rfd):
            return
        self._saved_termios = termios.tcgetattr(self._rfd)
        mode = termios.tcgetattr(self._rfd)
        # IXON / IEXTEN off as well: Ctrl+S would otherwise stop all output (and the next
        # large write would block this single-threaded server), Ctrl+V / Ctrl+O would be
        # swallowed.
        mode[tty.LFLAG] &= ~(termios.ICANON | termios.ECHO | termios.ECHOE | termios.ISIG
                             | termios.IEXTEN)
        mode[tty.IFLAG] &= ~termios.IXON
        mode[tty.CC][termios.VMIN] = 0
        mode[tty.CC][termios.VTIME] = 0
        termios.tcsetattr(self._rfd, termios.TCSANOW, mode)

    def raw_mode_disable(self) -> None:
        """Restore the terminal mode changed by raw_mode_enable()."""
        if not IS_WINDOWS and self._saved_termios is not None:
            termios.tcsetattr(self._rfd, termios.TCSANOW, self._saved_termios)
            self._saved_termios = None

    # ── Transport callbacks ──────────────────────────────────────────────────

    def _available(self) -> int:
        if not IS_WINDOWS:
            return _fd_readable(self._rfd, 0.0)
        if self._in_kind == _INPUT_CONSOLE:
            if self._key_pos < len(self._key):
                return 1  # the rest of a key
            return self._console_available()
        if self._in_kind == _INPUT_PIPE:
            waiting = _wt.DWORD(0)
            if not _PeekNamedPipe(self._in, None, 0, None, _ct.byref(waiting), None):
                return -1  # the writer closed it (the end of the input), or an error
            return 1 if waiting.value > 0 else 0
        return 1  # a read returns data, or reports the end

    def _read_into(self, buf: bytearray) -> int:
        if not IS_WINDOWS:
            try:
                data = os.read(self._rfd, len(buf))
            except OSError:
                return -1
            buf[:len(data)] = data
            return len(data)  # 0: the end of the input
        if self._in_kind == _INPUT_CONSOLE:
            if self._key_pos >= len(self._key):
                self._console_available()
            if self._key_pos >= len(self._key):
                return 0
            buf[0] = self._key[self._key_pos]
            self._key_pos += 1
            if self._key_pos >= len(self._key) and self._key_repeat > 0:
                self._key_pos = 0  # the key again: it is held down
                self._key_repeat -= 1
            return 1
        got = _wt.DWORD(0)
        c_buf = (_ct.c_char * len(buf)).from_buffer(buf)
        if not _ReadFile(self._in, c_buf, len(buf), _ct.byref(got), None):
            return -1
        return got.value  # 0: the end of the input

    def _write(self, data: bytes) -> int:
        # A short write is continued; a failed one (a closed pipe) is reported
        view = memoryview(data)
        try:
            while view:
                if IS_WINDOWS:
                    done = _wt.DWORD(0)
                    ok = _WriteFile(self._out, bytes(view), len(view), _ct.byref(done), None)
                    if not ok or done.value == 0:
                        return -1
                    view = view[done.value:]
                else:
                    view = view[os.write(self._wfd, view):]
        except OSError:
            return -1
        return len(data)

    def _console_available(self) -> int:
        """Translate the console's waiting input events until one gives input.

        Return 1 when input bytes are ready, 0 when no waiting event gave any, -1 on error.
        """
        while True:
            waiting = _wt.DWORD(0)
            if not _GetNumberOfConsoleInputEvents(self._in, _ct.byref(waiting)):
                return -1
            if waiting.value == 0:
                return 0
            record = _INPUT_RECORD()
            got = _wt.DWORD(0)
            if not _ReadConsoleInputA(self._in, _ct.byref(record), 1, _ct.byref(got)):
                return -1
            if got.value == 1 and record.EventType == _KEY_EVENT:
                key = record.Event.KeyEvent
                self._key = console_key_input(bool(key.bKeyDown), key.wVirtualKeyCode,
                                              key.uChar.AsciiChar)
                self._key_pos = 0
                self._key_repeat = max(key.wRepeatCount, 1) - 1 if self._key else 0
                if self._key:
                    return 1
            # Not a key (focus, mouse, a resize), or one that gives no input


def _fd_readable(fd: int, timeout: float) -> int:
    """1 if fd has input (or its end) to read within timeout seconds, 0 if not, -1 on error."""
    try:
        readable, _, _ = select.select([fd], [], [], timeout)
    except OSError:
        return -1
    return 1 if readable else 0


if not IS_WINDOWS:
    import termios
    import tty

if IS_WINDOWS:
    import ctypes as _ct
    from ctypes import wintypes as _wt

    _STD_INPUT_HANDLE = -10
    _STD_OUTPUT_HANDLE = -11
    _FILE_TYPE_PIPE = 0x0003
    _KEY_EVENT = 0x0001
    _WAIT_FAILED = 0xFFFFFFFF
    _ENABLE_VIRTUAL_TERMINAL_PROCESSING = 0x0004

    # How often a pipe is checked for input while wait() waits (a pipe handle cannot be
    # waited on)
    _PIPE_POLL_SECONDS = 0.01

    # What stdin is, which decides how it is read and waited for
    _INPUT_CONSOLE = 0  # a console: key events, read with ReadConsoleInputA()
    _INPUT_PIPE = 1     # a pipe: bytes, checked with PeekNamedPipe()
    _INPUT_STREAM = 2   # a file or another device: a read returns data, or the end

    class _CHAR(_ct.Union):
        _fields_ = [("UnicodeChar", _wt.WCHAR), ("AsciiChar", _ct.c_ubyte)]

    class _KEY_EVENT_RECORD(_ct.Structure):
        _fields_ = [
            ("bKeyDown", _wt.BOOL),
            ("wRepeatCount", _wt.WORD),
            ("wVirtualKeyCode", _wt.WORD),
            ("wVirtualScanCode", _wt.WORD),
            ("uChar", _CHAR),
            ("dwControlKeyState", _wt.DWORD),
        ]

    class _INPUT_EVENT(_ct.Union):
        # The key record is as large as the largest member (the mouse record): 16 bytes
        _fields_ = [("KeyEvent", _KEY_EVENT_RECORD)]

    class _INPUT_RECORD(_ct.Structure):
        _fields_ = [("EventType", _wt.WORD), ("Event", _INPUT_EVENT)]

    _kernel32 = _ct.WinDLL("kernel32", use_last_error=True)

    def _api(name: str, restype, *argtypes):
        fn = getattr(_kernel32, name)
        fn.restype = restype
        fn.argtypes = argtypes
        return fn

    _GetStdHandle = _api("GetStdHandle", _wt.HANDLE, _wt.DWORD)
    _GetConsoleMode = _api("GetConsoleMode", _wt.BOOL, _wt.HANDLE, _wt.LPDWORD)
    _SetConsoleMode = _api("SetConsoleMode", _wt.BOOL, _wt.HANDLE, _wt.DWORD)
    _GetFileType = _api("GetFileType", _wt.DWORD, _wt.HANDLE)
    _PeekNamedPipe = _api("PeekNamedPipe", _wt.BOOL, _wt.HANDLE, _ct.c_void_p, _wt.DWORD,
                          _wt.LPDWORD, _wt.LPDWORD, _wt.LPDWORD)
    _ReadFile = _api("ReadFile", _wt.BOOL, _wt.HANDLE, _ct.c_void_p, _wt.DWORD,
                     _wt.LPDWORD, _ct.c_void_p)
    _WriteFile = _api("WriteFile", _wt.BOOL, _wt.HANDLE, _ct.c_void_p, _wt.DWORD,
                      _wt.LPDWORD, _ct.c_void_p)
    _GetNumberOfConsoleInputEvents = _api("GetNumberOfConsoleInputEvents", _wt.BOOL,
                                          _wt.HANDLE, _wt.LPDWORD)
    _ReadConsoleInputA = _api("ReadConsoleInputA", _wt.BOOL, _wt.HANDLE,
                              _ct.POINTER(_INPUT_RECORD), _wt.DWORD, _wt.LPDWORD)
    _WaitForSingleObject = _api("WaitForSingleObject", _wt.DWORD, _wt.HANDLE, _wt.DWORD)

    def _input_kind(handle) -> int:
        mode = _wt.DWORD(0)
        if _GetConsoleMode(handle, _ct.byref(mode)):
            return _INPUT_CONSOLE
        if _GetFileType(handle) == _FILE_TYPE_PIPE:
            return _INPUT_PIPE
        return _INPUT_STREAM
