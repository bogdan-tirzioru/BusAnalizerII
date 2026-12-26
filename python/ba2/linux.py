"""BA2 through SocketCAN: the Linux driver makes it can0, can1 and so on."""
from __future__ import annotations

import ctypes
import glob
import json
import os
import shlex
import socket
import struct
import subprocess
from collections.abc import Callable

import can

from .errors import Ba2Error
from .timing import Timing

SYS_NET = "/sys/class/net"
PROC_CAN = "/proc/net/can"
PRODUCT = "BusAnalyzerII gs_usb"
ARPHRD_CAN = "280"
SO_TIMESTAMPNS = 35
SO_TIMESTAMPING = 37
SOFTWARE_TIMES = 1 << 3 | 1 << 4         # SOF_TIMESTAMPING_RX_SOFTWARE, _SOFTWARE
HARDWARE_TIMES = 1 << 2 | 1 << 6         # SOF_TIMESTAMPING_RX_HARDWARE, _RAW_HARDWARE
SO_RXQ_OVFL = 40                         # tells how many frames did not fit into the socket
SIOCETHTOOL = 0x8946
ETHTOOL_GET_TS_INFO = 0x41
HINT = ("Is it plugged in, and is the driver loaded (sudo modprobe gs_usb)? A program that opened "
        "BA2 with interface=\"usb\" takes it from the driver until it is plugged in again")


def _read(*path: str) -> str:
    try:
        with open(os.path.join(*path), encoding="utf-8", errors="replace") as f:
            return f.read().strip()
    except OSError:
        return ""


def find() -> list[tuple[str, dict[int, str], bool | None]]:
    """(serial number, {USB channel: interface name}, can it send) of each BA2."""
    found: dict[str, tuple[str, dict[int, str], bool | None]] = {}
    for net in glob.glob(os.path.join(SYS_NET, "*")):
        if _read(net, "type") != ARPHRD_CAN:
            continue
        usb = os.path.dirname(os.path.realpath(os.path.join(net, "device")))
        if PRODUCT not in _read(usb, "product"):
            continue
        # Firmware that can't send asks for 100 mA, the other for 500 mA. There
        # is no better sign yet (F13).
        power = _read(usb, "bMaxPower")
        can_send = None if not power else power != "100mA"
        entry = found.setdefault(usb, (_read(usb, "serial"), {}, can_send))
        entry[1][int(_read(net, "dev_id") or "0", 0)] = os.path.basename(net)
    return sorted(found.values(), key=lambda d: d[0])


def _ip_command() -> list[str]:
    command = os.environ.get("BA2_IP_CMD")
    if command:
        return shlex.split(command)
    return ["ip"] if os.geteuid() == 0 else ["sudo", "-n", "ip"]


def _link(name: str) -> dict:
    """Up or down and the CAN settings. Needs no rights."""
    try:
        r = subprocess.run(["ip", "-details", "-json", "link", "show", "dev", name],
                           capture_output=True, text=True)
        return json.loads(r.stdout)[0]
    except (OSError, ValueError, IndexError):
        return {}


def _in_use(name: str) -> bool:
    """Whether a program receives from this interface."""
    return any(line.split()[:1] == [name]
               for path in glob.glob(os.path.join(PROC_CAN, "rcvlist_*"))
               for line in _read(path).splitlines())


def _set(name: str, commands: list[list[str]]) -> None:
    ip = _ip_command()
    for c in commands:
        try:
            r = subprocess.run([*ip, *c], capture_output=True, text=True)
            error = (r.stderr or r.stdout).strip() if r.returncode else None
        except OSError as e:
            error = str(e)
        if error is not None:
            by_hand = "\n".join("  sudo ip " + shlex.join(x) for x in commands)
            raise Ba2Error(f"can't set the bit rate of {name}: {error or 'ip failed'}\n"
                           f"Run these commands once and start again:\n{by_hand}\n"
                           "or allow them without a password, see hil/README.md")


def has_exact_times(name: str) -> bool:
    """Whether BA2 itself measures the times of the frames (like `ethtool -T can0`)."""
    import fcntl
    info = ctypes.create_string_buffer(struct.pack("=I40x", ETHTOOL_GET_TS_INFO), 44)
    request = struct.pack("16sP16x", name.encode(), ctypes.addressof(info))
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            fcntl.ioctl(s, SIOCETHTOOL, request)
    except OSError:
        return False
    return struct.unpack_from("=I", info.raw, 4)[0] & HARDWARE_TIMES == HARDWARE_TIMES


def _exact_time(ancillary: list[tuple[int, int, bytes]]) -> list[tuple[int, int, bytes]]:
    """What the socket tells about a frame: the times of Linux and of BA2 in, only the
    one of BA2 out, in the form that python-can expects."""
    for level, kind, value in ancillary:
        if (level, kind) == (socket.SOL_SOCKET, SO_TIMESTAMPING):
            linux_s, linux_ns, _, _, ba2_s, ba2_ns = struct.unpack("@6l", value)
            exact = (ba2_s, ba2_ns) if ba2_s or ba2_ns else (linux_s, linux_ns)
            return [(level, SO_TIMESTAMPNS, struct.pack("@2l", *exact))]
        if (level, kind) == (socket.SOL_SOCKET, SO_TIMESTAMPNS):
            return [(level, kind, value)]
    return []


class _Socket(socket.socket):
    """For python-can. It counts the frames that Linux dropped because this program did
    not read in time. When asked for the time at which Linux got a frame, it answers with
    the time at which BA2 saw it on the bus, if BA2 measures it."""

    dropped = told = 0

    def recvmsg(self, size, *_):
        data, ancillary, flags, address = super().recvmsg(
            size, socket.CMSG_SPACE(48) + socket.CMSG_SPACE(4))
        for level, kind, value in ancillary:
            if (level, kind) == (socket.SOL_SOCKET, SO_RXQ_OVFL):
                self.dropped = struct.unpack("=I", value)[0]
        return data, _exact_time(ancillary), flags, address

    def take_lost(self) -> int:
        """How many were dropped before the last frame, since the last call."""
        lost, self.told = (self.dropped - self.told) & 0xFFFFFFFF, self.dropped
        return lost


def _count_lost_frames(bus: can.BusABC) -> None:
    bus.socket = _Socket(fileno=bus.socket.detach())
    bus.socket.setsockopt(socket.SOL_SOCKET, SO_RXQ_OVFL, 1)
    bus.socket.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 8 << 20)
    bus.take_lost = bus.socket.take_lost


def _use_exact_times(bus: can.BusABC) -> None:
    bus.socket.setsockopt(socket.SOL_SOCKET, SO_TIMESTAMPNS, 0)
    bus.socket.setsockopt(socket.SOL_SOCKET, SO_TIMESTAMPING, SOFTWARE_TIMES | HARDWARE_TIMES)


def open_bus(name: str, timing: Timing, listen_only: bool
             ) -> tuple[can.BusABC, Callable[[], None] | None]:
    link = _link(name)
    info = link.get("linkinfo", {}).get("info_data", {})
    down = ["link", "set", "dev", name, "down"]
    on_close = None
    up = "UP" in link.get("flags", ())
    if not up or not timing.is_set(info, listen_only):
        if up and _in_use(name):
            raise Ba2Error(f"{name} is in use with other settings. Close the other program, or "
                           "use the same bit rates and listen_only")
        settings = ["link", "set", "dev", name, "type", "can", *timing.ip_arguments(listen_only)]
        go = ["link", "set", "dev", name, "up"]
        try:
            _set(name, [down, [*settings, "berr-reporting", "on"], go])
        except Ba2Error:             # firmware without reports of bus errors
            _set(name, [down, settings, go])

        def on_close() -> None:      # BA2 leaves the bus and drops unsent frames
            if not _in_use(name):
                try:
                    _set(name, [down])
                except Ba2Error:
                    # Gone after a restart or unplugged: the channel has told that.
                    if os.path.exists(os.path.join(SYS_NET, name)):
                        raise
    try:
        bus = can.Bus(interface="socketcan", channel=name, fd=timing.fd,
                      receive_own_messages=True)
        _count_lost_frames(bus)
        if has_exact_times(name):
            _use_exact_times(bus)
    except Exception:
        if on_close:
            on_close()
        raise
    return bus, on_close
