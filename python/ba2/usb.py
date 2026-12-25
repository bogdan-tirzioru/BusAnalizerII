"""BA2 without a CAN driver of the system: the way on Windows, also possible on
Linux. The package python-can-gs-usb-fd talks to it."""
from __future__ import annotations

import can

from .errors import Ba2Error
from .timing import Timing

VID, PID = 0x1209, 0x2323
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


def open_bus(name: str, timing: Timing, listen_only: bool) -> can.BusABC:
    _package()
    return can.Bus(interface="gs_usb_fd", channel=name, timing=timing.python_can(),
                   listen_only=listen_only, receive_own_messages=True)
