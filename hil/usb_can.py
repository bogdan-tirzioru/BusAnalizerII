"""BA2 over direct USB instead of SocketCAN, for can_suite.py: the way on Windows.
Needs the package in python/."""
import struct
import threading

from ba2 import Ba2Error, usb
from ba2.timing import Timing

from socketcan_check import CAN_EFF_FLAG, CAN_ERR_FLAG, CAN_RTR_FLAG


def find(serial=None):
    """[(name, channel, serial)] like find_ifaces(), of one BA2."""
    boards = [b for b in usb.find() if serial in (None, b[0])]
    if len(boards) > 1:
        raise OSError("several BA2 are connected, choose one with --serial: "
                      + ", ".join(b[0] for b in boards))
    return [(name, channel, b[0]) for b in boards for channel, name in sorted(b[1].items())]


def raw(m):
    """A python-can message as the bytes a raw CAN socket of Linux gives."""
    can_id = m.arbitration_id | (CAN_EFF_FLAG if m.is_extended_id else 0)
    if m.is_error_frame:
        can_id |= CAN_ERR_FLAG
    if m.is_remote_frame:
        return struct.pack("=IB3x8x", can_id | CAN_RTR_FLAG, m.dlc)
    data = bytes(m.data)
    if m.is_fd:
        flags = int(m.bitrate_switch) | int(m.error_state_indicator) << 1
        return struct.pack("=IBB2x64s", can_id, len(data), flags, data)
    return struct.pack("=IB3x8s", can_id, len(data), data)


class Receiver:
    """One BA2 channel, opened listen-only. A thread keeps (time, frame bytes)."""

    def __init__(self, name, plan):
        self.raw = []
        self.failure = None
        self.closing = False
        try:
            timing = Timing(plan.bitrate, plan.dbitrate if plan.fd else None)
            self.bus = usb.open_bus(name, timing, listen_only=True)
        except Ba2Error as e:
            raise OSError(str(e)) from None
        self.thread = threading.Thread(target=self._read, daemon=True)
        self.thread.start()

    def _read(self):
        while not self.closing:
            try:
                m = self.bus.recv(0.1)
            except Exception as e:      # whatever it is, the test must hear of it
                self.failure = e
                return
            if m is not None:
                self.raw.append((m.timestamp, raw(m)))

    def new_drops(self):
        """Lost frames show up as missing; only a lost connection is told here."""
        if self.failure:
            raise OSError(f"lost the connection to BA2: {self.failure}")
        return 0

    def close(self):
        self.closing = True
        self.thread.join()
        self.bus.shutdown()
