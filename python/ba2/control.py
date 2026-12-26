"""Version, status, error log, restart and time of a BA2, next to its CAN channels.
They work while other programs use J4 and J5. The numbers and layouts are those of
firmBoard735/Core/Inc/health.h and fault_log.h."""
from __future__ import annotations

import ctypes
import glob
import os
import struct
import sys
import time
from dataclasses import asdict, dataclass

from .errors import Ba2Error

VID, PID = 0x1209, 0x2323
PRODUCT = "BusAnalyzerII gs_usb"
RECORDS_GUID = "{cd7bba7e-63aa-4d2e-8c57-df1222a6e727}"   # usbd_gs_winusb.c
SYS_USB = "/sys/bus/usb/devices"

VERSION, STATUS, ERRORS, RESTART, TIME = 0x65, 0x66, 0x67, 0x68, 0x69
PLAY_STATUS, PLAY_PREPARE, PLAY_START, PLAY_STOP = 0x6A, 0x6B, 0x6C, 0x6D
PLAY_ENDPOINT = 0x02
RESTART_KEY = 0xBA20
ERRORS_AT_ONCE = 8

RESETS = ("unknown", "power on", "supply voltage dropped", "reset pin", "program hung",
          "command over USB", "command on the console", "fatal error", "crash",
          "supervision", "debugger or software")
PARTS = ("BA2", "J4", "J5", "USB", "HyperRAM", "3.3 V", "temperature")
FAULTS = ("none", "was reset", "fatal error", "crash", "main program hangs", "frames lost",
          "bus-off", "bus line always dominant", "frame not sent for 1 s",
          "controller stopped", "PC does not read", "connection dead", "copy did not work",
          "data damaged", "test area read back wrong", "faulty", "voltage out of range",
          "voltage dropped below 2.8 V", "temperature high", "too hot",
          "self-test at the start did not pass", "playback ended early")
ACTIONS = ("reported", "BA2 stopped", "BA2 restarted", "part restarted", "data dropped",
           "sending switched off")
STAGES = ("start", "CAN", "USB", "HyperRAM buffers", "SD card", "reports")
STATES = ("active", "warning", "passive", "bus-off", "stopped")

STOPPED = ("BA2 stopped after a fault and is not on the bus any more. `ba2 errors` tells why, "
           "`ba2 restart` starts it again")
OLD = "its firmware is older than this function, flash a newer one"


def _name(names: tuple[str, ...], n: int) -> str:
    return names[n] if n < len(names) else f"number {n}"


def _text(raw: bytes) -> str:
    return raw.split(b"\0")[0].decode("ascii", "replace")


@dataclass(frozen=True)
class Version:
    firmware: str
    commit: str              # git commit, "unknown" = built by hand
    modified: bool           # built from files that are not in git
    production: bool         # restarts at an error; a development build stops
    board: str
    serial: str

    def __str__(self) -> str:
        return (f"firmware {self.firmware}, commit {self.commit}"
                f"{' with changes' if self.modified else ''}, "
                f"{'production' if self.production else 'development'} build, "
                f"board {self.board}, serial number {self.serial}")

    @classmethod
    def unpack(cls, raw: bytes) -> Version:
        magic, _, _, version, commit, modified, production, _, *uid, board = \
            struct.unpack_from("<4sHH16s16sBBH3I32s", raw)
        if magic != b"BA2V":
            raise Ba2Error("BA2 gave a version that can't be read")
        return cls(_text(version), _text(commit), bool(modified), bool(production),
                   _text(board), "-".join(f"{u:08X}" for u in uid))


@dataclass(frozen=True)
class ChannelStatus:
    """Counters since BA2 started."""

    started: bool
    listen_only: bool
    fd: bool
    state: str               # active, warning, passive, bus-off or stopped
    send_errors: int         # error counters of the controller (TEC, REC)
    receive_errors: int
    stuck: bool              # the bus is dominant all the time
    bitrate: int
    data_bitrate: int
    received: int
    sent: int
    waiting: int
    rejected: int
    lost: int                # frames that BA2 did not bring to the PC
    bus_errors: int
    bus_offs: int
    restarts: int            # by the supervision of BA2
    silent_s: float | None   # since the last frame, None = none yet

    FORMAT = "<8B11I"

    @classmethod
    def unpack(cls, raw: bytes, offset: int) -> ChannelStatus | None:
        v = struct.unpack_from(cls.FORMAT, raw, offset)
        if not v[0]:
            return None      # this board does not have it
        return cls(bool(v[1]), bool(v[2]), bool(v[3]), _name(STATES, v[4]), v[5], v[6],
                   bool(v[7]), *v[8:18], None if v[18] == 0xFFFFFFFF else v[18] / 1000)


@dataclass(frozen=True)
class Status:
    uptime_s: float
    boots: int               # starts since power-up
    reset_reason: str        # of the last start
    reset_detail: str
    previous_uptime_s: float
    resets: dict[str, int]
    errors: int              # lines written to the error log since power-up
    time: float | None       # BA2's time of day, None = not set
    zone_min: int
    supply_mv: tuple[int, int, int] | None      # now, lowest, highest
    temperature: tuple[float, float, float] | None      # of the MCU chip, degrees C
    load: float              # of the processor, 0 to 1
    usb_load: float
    loop_max_ms: float
    queue: tuple[int, int, int]     # frames in the internal RAM: now, most, room for
    buffer: tuple[int, int, int]    # the same for the HyperRAM
    hyperram_copy_errors: int
    hyperram_damaged: int
    hyperram_test_errors: int
    hyperram_faulty: bool
    high_speed: bool
    sending_off: bool        # BA2 is too hot
    stopped: bool            # after a fault, only restart helps
    usb_restarts: int
    console_lost: int
    channels: dict[str, ChannelStatus]

    FORMAT = "<4sHH5I11I3IiHHHhhhHH10I4B2I"

    @property
    def problems(self) -> list[str]:
        """What is wrong now or was since BA2 started."""
        out = []
        if self.stopped:
            out.append(STOPPED)
        if self.hyperram_faulty:
            out.append("the HyperRAM is faulty")
        for what, n in (("copy errors", self.hyperram_copy_errors),
                        ("damaged blocks", self.hyperram_damaged),
                        ("wrong memory tests", self.hyperram_test_errors)):
            if n:
                out.append(f"HyperRAM: {n} {what}")
        if self.sending_off:
            out.append("too hot, sending is switched off")
        if self.usb_restarts:
            out.append(f"USB restarted {self.usb_restarts} times")
        for name, c in self.channels.items():
            if c.lost:
                out.append(f"{name}: {c.lost} frames lost")
            if c.stuck:
                out.append(f"{name}: the bus is dominant all the time")
            if c.bus_offs:
                out.append(f"{name}: {c.bus_offs} times bus-off")
            if c.restarts:
                out.append(f"{name}: controller restarted {c.restarts} times")
        return out

    def as_dict(self) -> dict:
        return {**asdict(self), "problems": self.problems}

    def __str__(self) -> str:
        now = "not set" if self.time is None else \
            time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(self.time))
        lines = [f"running for {self.uptime_s:.0f} s, time {now}",
                 f"last reset: {self.reset_reason}"
                 + (f" ({self.reset_detail})" if self.reset_detail else "")
                 + f", {self.boots} starts since power-up"]
        if self.supply_mv and self.temperature:
            lines.append("3.3 V: {} mV ({} to {})".format(*self.supply_mv)
                         + ", chip {:.0f} C ({:.0f} to {:.0f})".format(*self.temperature))
        else:
            lines.append("3.3 V and chip temperature: NOT MEASURED")
        lines.append(f"processor load {self.load:.0%}, frames waiting at most "
                     f"{self.queue[1]} of {self.queue[2]} in the RAM, "
                     f"{self.buffer[1]} of {self.buffer[2]} in the HyperRAM")
        for name, c in self.channels.items():
            rate = f"{c.bitrate / 1000:g}k" + (f"/{c.data_bitrate / 1000:g}k" if c.fd else "")
            lines.append(f"{name}: " + (f"{c.state}, {rate}{', listen-only' if c.listen_only else ''}"
                                       if c.started else "off")
                         + f"; received {c.received}, sent {c.sent}, lost {c.lost}, "
                           f"bus errors {c.bus_errors}, bus-off {c.bus_offs}")
        lines.append(f"error log: {self.errors} lines since power-up (ba2 errors)")
        lines += [f"PROBLEM: {p}" for p in self.problems]
        return "\n".join(lines)

    @classmethod
    def unpack(cls, raw: bytes) -> Status:
        size = struct.calcsize(cls.FORMAT)
        one = struct.calcsize(ChannelStatus.FORMAT)
        if len(raw) < size + 2 * one or raw[:4] != b"BA2S":
            raise Ba2Error("BA2 gave a status that can't be read")
        v = struct.unpack_from(cls.FORMAT, raw)
        uptime, boots, reason, detail, previous = v[3:8]
        errors, utc_low, utc_high, zone = v[19:23]
        mv, mv_min, mv_max, t, t_min, t_max, load, usb_load = v[23:31]
        loop, q_used, q_max, q_size, b_used, b_max, b_size, copy, damaged, test = v[31:41]
        faulty, _, high_speed, condition, usb_restarts, console_lost = v[41:47]
        channels = {name: ChannelStatus.unpack(raw, size + n * one)
                    for n, name in enumerate(("J4", "J5"))}
        utc = utc_high << 32 | utc_low
        return cls(uptime / 1000, boots, _name(RESETS, reason), _detail(reason, detail),
                   previous / 1000, {_name(RESETS, n): c for n, c in enumerate(v[8:19]) if c},
                   errors, utc / 1e6 if utc else None, zone,
                   (mv, mv_min, mv_max) if mv else None,
                   (t / 10, t_min / 10, t_max / 10) if mv else None,
                   load / 1000, usb_load / 1000, loop / 1000, (q_used, q_max, q_size),
                   (b_used, b_max, b_size), copy, damaged, test, bool(faulty),
                   bool(high_speed), bool(condition & 1), bool(condition & 2),
                   usb_restarts, console_lost,
                   {n: c for n, c in channels.items() if c})


def _detail(reason: int, detail: int) -> str:
    kind = _name(RESETS, reason)
    if kind == "program hung":
        return f"in {_name(STAGES, detail)}"
    if kind in ("fatal error", "crash"):
        return f"at 0x{detail:08X}"
    if kind == "supervision":
        return f"{_name(PARTS, detail >> 8)}: {_name(FAULTS, detail & 0xFF)}"
    return ""


@dataclass(frozen=True)
class LogEntry:
    """One line of BA2's error log."""

    number: int              # counts from 1 since power-up
    boot: int                # in which run of BA2, 1 = first after power-up
    uptime_s: float
    time: float | None       # None = BA2 did not know the time
    part: str
    fault: str
    action: str
    detail: str
    count: int               # times in a row

    def __str__(self) -> str:
        when = "time not set" if self.time is None else \
            time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(self.time))
        text = f"#{self.number} {when}, start {self.boot} + {self.uptime_s:.3f} s: " \
               f"{self.part}: {self.fault}"
        if self.detail:
            text += f" ({self.detail})"
        if self.count > 1:
            text += f", {self.count} times"
        return f"{text}, {self.action}"

    @classmethod
    def unpack(cls, raw: bytes) -> LogEntry | None:
        number, boot, uptime, utc, part, fault, action, _, a, b, count = \
            struct.unpack("<4I4B3I", raw)
        if not number:
            return None      # a reset came while BA2 wrote this line
        kind = _name(FAULTS, fault)
        where = ("receive FIFO of the CAN controller", "queue in the RAM", "HyperRAM buffer")
        detail = {
            "was reset": lambda: ": ".join(x for x in (_name(RESETS, a), _detail(a, b)) if x),
            "fatal error": lambda: f"at 0x{a:08X}",
            "crash": lambda: f"at 0x{a:08X}, CFSR 0x{b:08X}",
            "main program hangs": lambda: f"in {_name(STAGES, a)}",
            "frames lost": lambda: f"{a}, {_name(where, b)}",
            "bus-off": lambda: f"no. {a} since the channel was opened",
            "frame not sent for 1 s": lambda: f"{a} waiting",
            "controller stopped": lambda: f"CCCR 0x{a:X}",
            "data damaged": lambda: f"{a} frames",
            "voltage out of range": lambda: f"{a} mV",
            "temperature high": lambda: f"{a} C",
            "too hot": lambda: f"{a} C",
            "playback ended early": lambda: _playback_reason(a),
        }.get(kind, lambda: "")()
        return cls(number, boot, uptime / 1000, utc or None, _name(PARTS, part), kind,
                   _name(ACTIONS, action), detail, count)


def _playback_reason(n: int) -> str:
    from .playback import REASONS
    return _name(REASONS, n)


# ---- the way to the board -------------------------------------------------


class _ControlTransfer(ctypes.Structure):
    _fields_ = [("request_type", ctypes.c_uint8), ("request", ctypes.c_uint8),
                ("value", ctypes.c_uint16), ("index", ctypes.c_uint16),
                ("length", ctypes.c_uint16), ("timeout", ctypes.c_uint32),
                ("data", ctypes.c_void_p)]


class _BulkTransfer(ctypes.Structure):
    _fields_ = [("endpoint", ctypes.c_uint), ("length", ctypes.c_uint),
                ("timeout", ctypes.c_uint), ("data", ctypes.c_void_p)]


# _IOWR('U', 0, struct usbdevfs_ctrltransfer), _IOWR('U', 2, struct usbdevfs_bulktransfer),
# _IOR('U', 15, unsigned int)
_USBDEVFS_CONTROL = 3 << 30 | ctypes.sizeof(_ControlTransfer) << 16 | ord("U") << 8
_USBDEVFS_BULK = 3 << 30 | ctypes.sizeof(_BulkTransfer) << 16 | ord("U") << 8 | 2
_USBDEVFS_CLAIMINTERFACE = 2 << 30 | 4 << 16 | ord("U") << 8 | 15
_OTHER_INTERFACE = 1         # not that of the CAN driver


def _read(*path: str) -> str:
    try:
        with open(os.path.join(*path), encoding="utf-8", errors="replace") as f:
            return f.read().strip()
    except OSError:
        return ""


def _choose(found: dict[str, str], serial: str | None) -> str:
    if serial is not None:
        found = {s: d for s, d in found.items() if s.upper() == serial.upper()}
    if not found:
        raise Ba2Error("no BA2 found" + (f" with serial number {serial}" if serial else "")
                       + " on USB")
    if len(found) > 1:
        raise Ba2Error("several BA2 are connected, choose one with serial=: " + ", ".join(found))
    return next(iter(found.values()))


class _Linux:
    """Requests to the device itself go past the CAN driver, which keeps the board."""

    def __init__(self, serial: str | None, wait: float):
        found = {_read(d, "serial"): d for d in sorted(glob.glob(os.path.join(SYS_USB, "*")))
                 if (_read(d, "idVendor"), _read(d, "idProduct")) == (f"{VID:04x}", f"{PID:04x}")
                 and PRODUCT in _read(d, "product")}
        d = _choose(found, serial)
        path = f"/dev/bus/usb/{int(_read(d, 'busnum')):03d}/{int(_read(d, 'devnum')):03d}"
        try:
            self.fd = os.open(path, os.O_RDWR)
        except OSError as e:
            raise Ba2Error(f"can't open {path}: {e.strerror}. For the rights see "
                           "hil/udev/99-busanalizer-usb.rules") from e
        self.claimed = False

    def transfer(self, kind: int, request: int, value: int, data: bytes, length: int) -> bytes:
        import fcntl
        buffer = ctypes.create_string_buffer(bytes(data), max(length, len(data), 1))
        t = _ControlTransfer(kind, request, value, 0, length or len(data), 1000,
                             ctypes.cast(buffer, ctypes.c_void_p))
        n = fcntl.ioctl(self.fd, _USBDEVFS_CONTROL, t)
        return buffer.raw[:n]

    def write(self, endpoint: int, data: bytes) -> None:
        import fcntl
        if not self.claimed:
            try:
                fcntl.ioctl(self.fd, _USBDEVFS_CLAIMINTERFACE, struct.pack("I", _OTHER_INTERFACE))
            except OSError as e:
                raise Ba2Error("another program loads a playback into BA2 or reads a "
                               f"recording from it: {e.strerror}") from e
            self.claimed = True
        buffer = ctypes.create_string_buffer(data, len(data))
        t = _BulkTransfer(endpoint, len(data), 2000, ctypes.cast(buffer, ctypes.c_void_p))
        n = fcntl.ioctl(self.fd, _USBDEVFS_BULK, t)
        if n != len(data):
            raise OSError(f"BA2 took {n} of {len(data)} bytes")

    def close(self) -> None:
        os.close(self.fd)


class _Windows:
    """The interface for recordings: programs that use J4 and J5 have the other one."""

    def __init__(self, serial: str | None, wait: float):
        from python_can_gs_usb_fd import _winusb
        found = {i.serial: i for i in _winusb.list_interfaces(RECORDS_GUID)}
        if not found:
            raise Ba2Error("no BA2 found on USB, or its firmware has no USB description for "
                           "Windows (docs/WINDOWS.md)")
        where = _choose(found, serial)
        end = time.monotonic() + wait
        while True:                       # one program at a time can have it
            try:
                self.usb = _winusb.WinUsbInterface(where)
                return
            except OSError as e:
                if time.monotonic() >= end:
                    raise Ba2Error(f"can't reach BA2: {e}. Is a recording being read?") from e
                time.sleep(0.05)

    def transfer(self, kind: int, request: int, value: int, data: bytes, length: int) -> bytes:
        answer = self.usb.ctrl_transfer(kind, request, value, 0, length if kind & 0x80 else data,
                                        1000)
        return bytes(answer) if kind & 0x80 else b""

    def write(self, endpoint: int, data: bytes) -> None:
        n = self.usb.write(endpoint, data, 2000)
        if n != len(data):
            raise OSError(f"BA2 took {n} of {len(data)} bytes")

    def close(self) -> None:
        self.usb.close()


def _connect(serial: str | None, wait: float):
    return (_Windows if sys.platform == "win32" else _Linux)(serial, wait)


class Board:
    """The connection for these requests. Close it soon: on Windows only one
    program at a time can have it."""

    def __init__(self, serial: str | None = None, wait: float = 3.0):
        self._way = _connect(serial, wait)

    def __enter__(self) -> Board:
        return self

    def __exit__(self, *exc) -> None:
        self.close()

    def close(self) -> None:
        self._way.close()

    def _in(self, request: int, length: int, value: int = 0) -> bytes:
        try:
            return self._way.transfer(0xC0, request, value, b"", length)
        except OSError as e:
            raise Ba2Error(f"BA2 did not answer: {e}. If it is connected, {OLD}") from e

    def _out(self, request: int, value: int, data: bytes) -> None:
        try:
            self._way.transfer(0x40, request, value, data, 0)
        except OSError as e:
            raise Ba2Error(f"BA2 did not take the command: {e}. If it is connected, {OLD}") from e

    def version(self) -> Version:
        return Version.unpack(self._in(VERSION, 256))

    def status(self) -> Status:
        return Status.unpack(self._in(STATUS, 512))

    def errors(self) -> list[LogEntry]:
        """The error log, oldest line first. BA2 keeps the last 32 until it loses power."""
        out: dict[int, LogEntry] = {}
        size = struct.calcsize("<4I4B3I")
        age = 0
        while True:
            raw = self._in(ERRORS, ERRORS_AT_ONCE * size, age)
            for o in range(0, len(raw) - size + 1, size):
                entry = LogEntry.unpack(raw[o:o + size])
                if entry:
                    out[entry.number] = entry
            if len(raw) < ERRORS_AT_ONCE * size:
                return [out[n] for n in sorted(out)]
            age += ERRORS_AT_ONCE

    def set_time(self) -> None:
        """Gives BA2 the time of the PC, for its error log."""
        now = time.time()
        zone = time.localtime(now).tm_gmtoff // 60
        self._out(TIME, 0, struct.pack("<QiI", round(now * 1e6), zone, 0))

    def restart(self) -> None:
        self._out(RESTART, RESTART_KEY, b"")

    # For playback.py

    def play_status(self) -> bytes:
        return self._in(PLAY_STATUS, 512)

    def play_prepare(self, play_id: int, total: int, channels: int, max_late_us: int) -> None:
        self._out(PLAY_PREPARE, 0, struct.pack("<4I", play_id, total, channels, max_late_us))

    def play_write(self, packets: bytes) -> None:
        self._way.write(PLAY_ENDPOINT, packets)

    def play_start(self, play_id: int) -> None:
        self._out(PLAY_START, play_id & 0xFFFF, b"")

    def play_stop(self) -> None:
        self._out(PLAY_STOP, 0, b"")


# ---- for tests ------------------------------------------------------------


def version(serial: str | None = None) -> Version:
    """Which firmware is on BA2."""
    with Board(serial) as b:
        return b.version()


def status(serial: str | None = None) -> Status:
    """How BA2 is: supply voltage, temperature, load, lost frames, bus errors and so on."""
    with Board(serial) as b:
        return b.status()


def errors(serial: str | None = None) -> list[LogEntry]:
    """BA2's error log, oldest line first. It outlives a restart, but not a loss of power."""
    with Board(serial) as b:
        return b.errors()


def restart(serial: str | None = None, timeout: float = 15.0) -> Status:
    """Restarts BA2 and waits until it is back. Channels that are open lose their
    connection, so close them before and open them again after it."""
    with Board(serial) as b:
        before = b.status()
        b.restart()
    end = time.monotonic() + timeout
    time.sleep(0.5)
    while True:
        try:
            with Board(serial) as b:
                now = b.status()
                if now.boots > before.boots:
                    b.set_time()
                    return now
                problem = "it did not restart"
        except (Ba2Error, OSError) as e:
            problem = str(e)
        if time.monotonic() >= end:
            raise Ba2Error(f"BA2 is not back {timeout:g} s after the restart: {problem}")
        time.sleep(0.2)
