#!/usr/bin/env python3
"""PC test of the decoder in tools/ba2_capture.py (no board needed)."""
import os
import struct
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
import ba2_capture as ba2  # noqa: E402


def frame(t, can_id, dlc, flags, data=b""):
    return struct.pack("<IHBB64s", can_id, t & 0xFFFF, dlc, flags, data)


def event(kind, t, flags=0, psr=0, ecr=0, count=0):
    return struct.pack("<IHBBQ8I24x", kind, t & 0xFFFF, 1, ba2.EVENT | flags, t,
                       0, 0, 0, psr, ecr, count, 0, 0)


T = 0x1_0000_0000 + 65530          # past 32 bits and close to a 16-bit wrap
raw = b"".join([
    frame(T - 300, 0x123, 8, ba2.CH2, bytes(range(8))),
    event(ba2.EV_TIME, T),
    frame(T - 5, 0x100, 15, ba2.CH2 | ba2.FD | ba2.BRS, bytes(64)),
    frame(T + 10, 0x1ABCDEF0, 9, ba2.EXT | ba2.FD | ba2.ESI, b"\x11" * 12),
    event(ba2.EV_BUS_ERROR, T + 20, ba2.CH2, psr=0x0102, ecr=0x0500, count=7),
    frame(T + 20000, 0x7FF, 3, ba2.RTR),
])
r = list(ba2.decode(raw))
assert [x.time_us - T for x in r] == [-300, 0, -5, 10, 20, 20000]
lines = [ba2.candump_line(x).split(" ", 1)[1] for x in r if x.kind == 0]
assert lines == ["can0 123#0001020304050607", "can0 100##1" + "00" * 64,
                 "can1 1ABCDEF0##2" + "11" * 12, "can1 7FF#R3"], lines
assert ba2.candump_line(r[0]).startswith("(0000004295.032526) ")
assert "form error, in the data phase: stuff" in ba2.event_text(r[4])
assert "counter 5, error no. 7" in ba2.event_text(r[4])
with tempfile.TemporaryDirectory() as d:
    ba2.write_log(raw, d + "/x.log", 3)
    assert len(open(d + "/x.log").readlines()) == 4
    assert "TRIGGER  frame can1 1ABCDEF0" in open(d + "/x.log.events.txt").read()
assert struct.calcsize(ba2.Device.FORMAT) == 60

# A state event of version 2, and damaged records with a lost marker behind them.
state = bytearray(event(ba2.EV_STATE, T))
state[6] = 2
struct.pack_into("<2I2B", state, 48, 7, 9, 0, 2)
hole = struct.pack("<IHBB64x", ba2.EV_DAMAGED, 0, 2, ba2.EVENT)
raw = b"".join([bytes(state), frame(T + 5, 1, 0, 0), hole, hole,
                frame(T + 90000, 2, 0, 0), event(ba2.EV_TIME, T + 90010), frame(T + 90020, 3, 0, 0)])
r = list(ba2.decode(raw))
assert [x.time_us - T for x in r if x.kind == 0] == [5, 90000, 90020]
assert "J4: bus passive, 9 frames lost" in ba2.event_text(r[0])
assert "J5: bus active, 7 frames lost" in ba2.event_text(r[0])
assert "damaged" in ba2.event_text(r[2])

def test_linux_bulk():
    """The kernel writes the records into the buffer during the ioctl."""
    import ctypes
    import fcntl

    def ioctl(fd, request, transfer):
        ctypes.memmove(transfer.data, b"\x5a" * 72, 72)
        return 72

    real, fcntl.ioctl = fcntl.ioctl, ioctl
    try:
        usb = ba2.LinuxUsb.__new__(ba2.LinuxUsb)
        usb.fd = 0
        assert usb.bulk(ba2.READ_BYTES) == b"\x5a" * 72
    finally:
        fcntl.ioctl = real


test_linux_bulk()
print("ba2_capture: all tests passed")
