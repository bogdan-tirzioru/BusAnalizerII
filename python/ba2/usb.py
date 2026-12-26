"""BA2 without a CAN driver of the system: the way on Windows, also possible on
Linux. The package python-can-gs-usb-fd talks to it."""
from __future__ import annotations

import struct
import sys
import time
import warnings

import can

from .errors import Ba2Error
from .timing import Timing

VID, PID = 0x1209, 0x2323
BREQ_MODE = 2
BREQ_TIMESTAMP = 6
FEATURE_HW_TIMESTAMP = 1 << 4
FEATURE_BERR_REPORTING = 1 << 12
BUSY_S = 1.5
PRODUCT = "BusAnalyzerII gs_usb"
HINT = ("Is it plugged in? Windows needs a firmware with the USB description for Windows "
        "(docs/WINDOWS.md), Linux the rights to the USB device (hil/udev/99-busanalizer-usb.rules)")


def _package():
    try:
        import usb.core
        from python_can_gs_usb_fd import device
    except ImportError as e:
        raise Ba2Error("interface \"usb\" needs the package python-can-gs-usb-fd: "
                       "pip install python-can-gs-usb-fd==0.2.0") from e
    return device, usb.core


def _is_ba2(target) -> bool:
    if hasattr(target, "vid"):          # WinUSB, which does not tell the product name
        return (target.vid, target.pid) == (VID, PID)
    if (target.idVendor, target.idProduct) != (VID, PID):
        return False
    try:
        return PRODUCT in (target.product or "")
    except Exception:                   # no rights to read it: opening will tell
        return True


def find() -> list[tuple[str, dict[int, str], bool | None]]:
    device, usb_core = _package()
    try:
        ports = [p for p in device.find_ports() if _is_ba2(p.target)]
    except usb_core.NoBackendError as e:
        raise Ba2Error(f"no USB library: {e}") from e
    return [(p.serial, {n: f"{p.serial}@{n}" for n in (0, 1)}, None) for p in ports]


if sys.platform == "win32" and sys.version_info < (3, 13):
    # time.time() moves in steps of up to 16 ms there.
    import ctypes

    def _now() -> float:
        ticks = ctypes.c_uint64()       # 100 ns since 1601
        ctypes.windll.kernel32.GetSystemTimePreciseAsFileTime(ctypes.byref(ticks))
        return (ticks.value - 116444736000000000) / 1e7
else:
    _now = time.time


class _Clock:
    """BA2 counts microseconds in 32 bits, so from 0 again after 72 minutes. This turns
    them into the time of the PC: read once at the start, from then on BA2's clock counts.
    J4 and J5 share it. The clock of the package needs frames all the time and in order."""

    TURN = 2 ** 32 / 1e6

    def __init__(self, board):
        def read():
            before = _now()
            us, = struct.unpack("<I", board.ctrl_in(BREQ_TIMESTAMP, 4))
            after = _now()
            return after - before, (before + after) / 2 - us / 1e6
        self.zero = min(read() for _ in range(5))[1]     # the fastest answer is the best

    def __call__(self, us: int, now: float) -> float:
        t = self.zero + us / 1e6
        return t + round((now - t) / self.TURN) * self.TURN


def has_exact_times(bus: can.BusABC) -> bool:
    """Whether BA2 itself measures the times of the frames."""
    return bool(bus._dev.bt_const.feature & FEATURE_HW_TIMESTAMP)


def _acquire(device, name: str):
    """The board, once nobody else has it: Windows needs a moment to end a killed program."""
    serial, _, number = name.rpartition("@")
    end = time.monotonic() + BUSY_S
    while True:
        try:
            return device.GsUsbDevice.acquire_channel(serial, int(number))[0]
        except LookupError as e:
            # The package counts a board that is in use as one with a single channel.
            busy = isinstance(e, device.InterfaceBusyError) or "out of range" in str(e)
            if not busy:
                raise can.CanInitializationError(str(e)) from e
            if time.monotonic() >= end:
                raise can.CanInitializationError(
                    f"BA2 {serial} is in use by another program") from e
        time.sleep(0.05)


def _start_clean(board, timeout_error: type[Exception]) -> None:
    """Takes the channels off the bus that a killed program left on, and drops the last
    frames that nobody collected."""
    for channel in range(board.channel_count):
        board.ctrl_out(BREQ_MODE, bytes(8), channel)
    end = time.monotonic() + 0.5
    while time.monotonic() < end:
        try:
            board.usb.read(board.ep_in, 512, 20)
        except timeout_error:
            return


def open_bus(name: str, timing: Timing, listen_only: bool) -> can.BusABC:
    device, usb_core = _package()
    board = _acquire(device, name)
    try:
        if board._reader is None:        # no channel is open, and only we have BA2
            _start_clean(board, usb_core.USBTimeoutError)
        # Before the first channel is on the bus: its frames need the clock.
        if board.bt_const.feature & FEATURE_HW_TIMESTAMP and not isinstance(board._clock, _Clock):
            board._clock = _Clock(board)
        return _open(name, timing, listen_only,
                     bool(board.bt_const.feature & FEATURE_BERR_REPORTING))
    finally:
        board.release()          # the bus holds it now


def _open(name: str, timing: Timing, listen_only: bool, error_frames: bool) -> can.BusABC:
    # The package warns of lost frames, ba2.Channel raises an error for them.
    warnings.filterwarnings("ignore", "gs_usb_fd: the device dropped frames", RuntimeWarning)
    return can.Bus(interface="gs_usb_fd", channel=name, timing=timing.python_can(),
                   listen_only=listen_only, receive_own_messages=True,
                   error_frames=error_frames)
