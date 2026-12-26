#!/usr/bin/env python3
"""Trigger recordings and SD card logs of BusAnalizerII, on Linux and Windows.

BA2 records all CAN traffic into its HyperRAM and stops some time after a
trigger, so the frames before and after it can be read. It works while can0
and can1 are in use.

  ba2_capture.py status
  ba2_capture.py arm --bus-error            after power-up this is already armed
  ba2_capture.py arm --id 1A3 --after 1000  trigger on ID 0x1A3
  ba2_capture.py arm --id 18FF0000 --mask 1FFF0000 --ext --channel can0
  ba2_capture.py force                      trigger now
  ba2_capture.py read out.log [--wait 60]   candump log, or raw with .ba2
  ba2_capture.py convert LOG00001.BA2 out.log   file from the SD card
  ba2_capture.py off

The log has the format of `candump -L` (can0 = J4, can1 = J5), so canplayer and
SavvyCAN open it. Times are seconds since BA2 was switched on. Bus errors and
the trigger are listed on the screen and in out.log.events.txt.

Linux: needs nothing but Python, and write access to the USB device:
hil/udev/99-busanalizer-usb.rules, or sudo. Windows: needs the package in python/
(pip install ./python) and firmware with the USB description for Windows.
"""
import argparse
import ctypes
import glob
import os
import struct
import sys
import time

VID, PID = "1209", "2323"
PRODUCT = "BusAnalyzerII gs_usb"
RECORD = 72
STATUS, ARM, FORCE, READ, DISARM = 0x60, 0x61, 0x62, 0x63, 0x64
READ_BYTES = 56 * RECORD
RECORDS_INTERFACE, RECORDS_EP = 1, 0x82
RECORDS_GUID = "{cd7bba7e-63aa-4d2e-8c57-df1222a6e727}"   # usbd_gs_winusb.c
STATES = ("off", "armed", "triggered", "done")
CAUSES = {0: "forced", 1: "bus error", 2: "ID"}
SD_STATES = ("idle", "no card", "ready", "logging", "error")
EXT, RTR, FD, BRS, ESI, CH2, EVENT = 1, 2, 4, 8, 16, 32, 128
EV_TIME, EV_BUS_ERROR, EV_FORCED, EV_FILE, EV_STATE, EV_DAMAGED = 1, 2, 3, 4, 5, 6
BUS_STATES = ("active", "warning", "passive", "bus-off", "stopped")
LENGTHS = (0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64)
LEC = ("none", "stuff", "form", "acknowledge", "bit 1", "bit 0", "CRC", "no change")


class Ba2Error(Exception):
    pass


class ControlTransfer(ctypes.Structure):
    _fields_ = [("request_type", ctypes.c_uint8), ("request", ctypes.c_uint8),
                ("value", ctypes.c_uint16), ("index", ctypes.c_uint16),
                ("length", ctypes.c_uint16), ("timeout", ctypes.c_uint32),
                ("data", ctypes.c_void_p)]


class BulkTransfer(ctypes.Structure):
    _fields_ = [("endpoint", ctypes.c_uint), ("length", ctypes.c_uint),
                ("timeout", ctypes.c_uint), ("data", ctypes.c_void_p)]


# _IOWR('U', 0, struct usbdevfs_ctrltransfer)
USBDEVFS_CONTROL = (3 << 30) | (ctypes.sizeof(ControlTransfer) << 16) | (ord("U") << 8)
# _IOWR('U', 2, struct usbdevfs_bulktransfer), _IOR('U', 15, unsigned int)
USBDEVFS_BULK = (3 << 30) | (ctypes.sizeof(BulkTransfer) << 16) | (ord("U") << 8) | 2
USBDEVFS_CLAIMINTERFACE = (2 << 30) | (4 << 16) | (ord("U") << 8) | 15


class LinuxUsb:
    def __init__(self):
        for d in glob.glob("/sys/bus/usb/devices/*"):
            if (self._sys(d, "idVendor"), self._sys(d, "idProduct")) == (VID, PID) \
                    and PRODUCT in self._sys(d, "product"):
                break
        else:
            raise Ba2Error("no BusAnalizerII with gs_usb firmware on USB")
        path = "/dev/bus/usb/{:03d}/{:03d}".format(int(self._sys(d, "busnum")),
                                                   int(self._sys(d, "devnum")))
        try:
            self.fd = os.open(path, os.O_RDWR)
        except PermissionError:
            raise Ba2Error(f"no write access to {path}: install "
                           "hil/udev/99-busanalizer-usb.rules or use sudo")

    @staticmethod
    def _sys(d, name):
        try:
            with open(os.path.join(d, name)) as f:
                return f.read().strip()
        except OSError:
            return ""

    def control(self, direction_in, request, value, index, data, length):
        import fcntl
        buf = ctypes.create_string_buffer(bytes(data), max(length, len(data), 1))
        t = ControlTransfer((0x80 if direction_in else 0) | 0x40, request, value, index,
                            length if direction_in else len(data), 2000,
                            ctypes.cast(buf, ctypes.c_void_p))
        n = fcntl.ioctl(self.fd, USBDEVFS_CONTROL, t)
        return buf.raw[:n] if direction_in else b""

    def claim(self):
        import fcntl
        fcntl.ioctl(self.fd, USBDEVFS_CLAIMINTERFACE, struct.pack("I", RECORDS_INTERFACE))

    def bulk(self, size):
        import fcntl
        buf = ctypes.create_string_buffer(size)
        t = BulkTransfer(RECORDS_EP, size, 2000, ctypes.cast(buf, ctypes.c_void_p))
        n = fcntl.ioctl(self.fd, USBDEVFS_BULK, t)     # fills buf
        return buf.raw[:n]


class WindowsUsb:
    """Opens only the interface for recordings, so a CAN program can use the other
    one meanwhile."""

    def __init__(self):
        try:
            from python_can_gs_usb_fd import _winusb
        except ImportError:
            raise Ba2Error("the package ba2 is missing: pip install ./python") from None
        found = _winusb.list_interfaces(RECORDS_GUID)
        if not found:
            raise Ba2Error("no BusAnalizerII found, or its firmware is from before the "
                           "USB description for Windows")
        if len(found) > 1:
            raise Ba2Error("several BusAnalizerII are connected, unplug the others")
        self.usb = _winusb.WinUsbInterface(found[0])

    def control(self, direction_in, request, value, index, data, length):
        answer = self.usb.ctrl_transfer((0x80 if direction_in else 0) | 0x40, request, value,
                                        index, length if direction_in else data, 2000)
        return bytes(answer) if direction_in else b""

    def claim(self):
        pass

    def bulk(self, size):
        return bytes(self.usb.read(RECORDS_EP, size, 2000))


class Device:
    FIELDS = ("magic version state cause channel records index lost usb_used usb_max "
              "usb_spilled usb_lost sd_state sd_used sd_max sd_kib sd_lost dma_errors")
    FORMAT = "<I4B13I"

    def __init__(self):
        self.usb = WindowsUsb() if sys.platform == "win32" else LinuxUsb()

    def control(self, direction_in, request, value=0, index=0, data=b"", length=0):
        return self.usb.control(direction_in, request, value, index, data, length)

    def status(self):
        size = struct.calcsize(self.FORMAT)
        raw = self.control(True, STATUS, length=size)
        s = dict(zip(self.FIELDS.split(), struct.unpack(self.FORMAT, raw)))
        if s["magic"] != 0x42324142:
            raise Ba2Error("unexpected answer from the board")
        return s

    def arm(self, sources, can_id=0, mask=0, ext=False, channels=3, after_ms=2000):
        self.control(False, ARM, data=struct.pack("<6I", sources, can_id, mask,
                                                  int(ext), channels, after_ms))

    def force(self):
        self.control(False, FORCE)

    def disarm(self):
        self.control(False, DISARM)

    def wait_done(self, seconds):
        end = time.monotonic() + seconds
        while True:
            s = self.status()
            if s["state"] == 3:
                return s
            if time.monotonic() >= end:
                raise Ba2Error(f"no finished recording, trigger is {STATES[s['state']]}")
            time.sleep(0.1)

    def read(self, records, meanwhile=None):
        """All records of a finished recording; calls meanwhile() now and then."""
        self.usb.claim()
        out = bytearray()
        while len(out) < records * RECORD:
            n = len(out) // RECORD
            self.control(False, READ, n & 0xFFFF, n >> 16)
            part = self.usb.bulk(READ_BYTES)
            if not part or len(part) % RECORD:
                raise Ba2Error(f"short answer ({len(part)} bytes) at record {n}")
            out += part
            if meanwhile:
                meanwhile()
        return bytes(out)


class Record:
    __slots__ = ("kind", "time_us", "channel", "id", "flags", "length", "data", "event")


def decode(raw):
    """Yields Records with full time stamps.

    A frame has the low 16 bits of its time. A marker with the full time comes
    just before the frames that BA2 took from the CAN controller, so a frame is
    at most a few ms older and 20 ms newer than the marker in front of it."""
    records = [raw[o:o + RECORD] for o in range(0, len(raw) - RECORD + 1, RECORD)]
    base = None

    def next_marker(start):
        return next((struct.unpack_from("<Q", r, 8)[0] for r in records[start:]
                     if r[7] & EVENT and r[0] != EV_DAMAGED), None)

    base = next_marker(0)     # frames in front of the first marker use that one
    for n, r in enumerate(records):
        rec = Record()
        rec.id, stamp, dlc, rec.flags = struct.unpack_from("<IHBB", r)
        rec.channel = 0 if rec.flags & CH2 else 1
        rec.event = None
        if rec.flags & EVENT:
            if rec.id != EV_DAMAGED:
                base = struct.unpack_from("<Q", r, 8)[0]
            elif n + 1 == len(records) or records[n + 1][0] != EV_DAMAGED \
                    or not records[n + 1][7] & EVENT:
                base = next_marker(n + 1) or base      # a marker may be among the lost ones
            rec.kind, rec.time_us, rec.length, rec.data = rec.id, base or 0, 0, b""
            rec.event = dict(zip(("dropped", "fifo_j5", "fifo_j4", "psr", "ecr", "count",
                                  "nominal", "data"), struct.unpack_from("<8I", r, 16)))
            # Behind them since version 2 of the record (can_buffers.h).
            if dlc >= 2:
                rec.event.update(zip(("lost_j5", "lost_j4", "state_j5", "state_j4"),
                                     struct.unpack_from("<2I2B", r, 48)))
        else:
            rec.kind = 0
            rec.length = LENGTHS[dlc & 15] if rec.flags & FD else min(dlc, 8)
            rec.data = b"" if rec.flags & RTR else r[8:8 + rec.length]
            diff = (stamp - (base or 0)) & 0xFFFF
            rec.time_us = (base or 0) + (diff - 0x10000 if diff >= 0x8000 else diff)
        yield rec


def candump_line(r):
    can_id = f"{r.id:08X}" if r.flags & EXT else f"{r.id:03X}"
    if r.flags & FD:
        flags = (1 if r.flags & BRS else 0) | (2 if r.flags & ESI else 0)
        body = f"##{flags:X}{r.data.hex().upper()}"
    elif r.flags & RTR:
        body = f"#R{r.length or ''}"
    else:
        body = f"#{r.data.hex().upper()}"
    sec, us = divmod(max(r.time_us, 0), 1000000)
    return f"({sec:010d}.{us:06d}) can{r.channel} {can_id}{body}"


def event_text(r, trigger=False):
    name = {EV_BUS_ERROR: f"bus error on {'J4' if r.channel == 0 else 'J5'}",
            EV_FORCED: "forced trigger", EV_FILE: "start of file",
            EV_DAMAGED: "a record that was damaged in the HyperRAM"}.get(r.kind)
    if r.kind == EV_STATE:
        name = ", ".join(f"{c}: bus {BUS_STATES[min(r.event[f'state_{c.lower()}'], 4)]}, "
                         f"{r.event[f'lost_{c.lower()}']} frames lost since power-up"
                         for c in ("J4", "J5"))
    if r.kind == 0:
        name = f"frame {candump_line(r).split(' ', 1)[1]}"
    elif name is None:
        name = f"event {r.kind}"
    if r.kind == EV_BUS_ERROR:
        psr = r.event["psr"]
        name += (f": {LEC[psr & 7]} error, in the data phase: {LEC[(psr >> 8) & 7]}, "
                 f"receive error counter {(r.event['ecr'] >> 8) & 0x7F}, "
                 f"error no. {r.event['count']}")
    return f"{r.time_us / 1e6:.6f}  {'TRIGGER  ' if trigger else ''}{name}"


def write_log(raw, path, trigger_index=None):
    frames, damaged, events, last = 0, 0, [], None
    with open(path, "w", encoding="ascii") as f:
        for n, r in enumerate(decode(raw)):
            if r.kind == 0:
                f.write(candump_line(r) + "\n")
                frames += 1
            damaged += r.kind == EV_DAMAGED
            if n == trigger_index or r.kind not in (0, EV_TIME, EV_DAMAGED):
                events.append(event_text(r, n == trigger_index))
            if r.event and r.kind != EV_DAMAGED:
                last = r.event
    with open(path + ".events.txt", "w", encoding="ascii") as f:
        f.write("".join(e + "\n" for e in events))
    for e in events[:20]:
        print(e)
    if len(events) > 20:
        print(f"... {len(events) - 20} more in {path}.events.txt")
    print(f"{frames} frames written to {path}")
    if damaged:
        print(f"WARNING: {damaged} records were damaged in the HyperRAM and are missing")
    if last and (last["dropped"] or last["fifo_j4"] or last["fifo_j5"]):
        print(f"BA2 lost frames before the recording: {last['dropped']} in its queue, "
              f"{last['fifo_j4']} / {last['fifo_j5']} FIFO overflows on J4 / J5 "
              "since power-up")


def print_status(s):
    print(f"trigger     : {STATES[s['state']]}, {s['records']} records")
    if s["state"] >= 2:
        where = "" if s["cause"] == 0 else f" on {'J4' if s['channel'] == 0 else 'J5'}"
        print(f"              cause: {CAUSES.get(s['cause'], '?')}{where}, "
              f"at record {s['index']}")
    print(f"USB buffer  : {s['usb_used']} records waiting, most {s['usb_max']}, "
          f"{s['usb_spilled']} went through, {s['usb_lost']} lost")
    sd = SD_STATES[s["sd_state"]] if s["sd_state"] < len(SD_STATES) else "?"
    print(f"SD card     : {sd}, {s['sd_kib']} KiB written, most waiting "
          f"{s['sd_max']} bytes, {s['sd_lost']} lost")
    print(f"HyperRAM    : {s['dma_errors']} copy errors")


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="command", required=True)
    sub.add_parser("status")
    arm = sub.add_parser("arm")
    arm.add_argument("--bus-error", action="store_true")
    arm.add_argument("--id", type=lambda t: int(t, 16), help="hex")
    arm.add_argument("--mask", type=lambda t: int(t, 16), help="hex, default: all bits")
    arm.add_argument("--ext", action="store_true", help="29-bit ID")
    arm.add_argument("--channel", choices=("can0", "can1", "both"), default="both")
    arm.add_argument("--after", type=int, default=2000, metavar="MS",
                     help="time to record after the trigger (default 2000)")
    sub.add_parser("force")
    sub.add_parser("off")
    rd = sub.add_parser("read")
    rd.add_argument("out")
    rd.add_argument("--wait", type=float, default=0, metavar="S")
    cv = sub.add_parser("convert")
    cv.add_argument("file")
    cv.add_argument("out")
    a = ap.parse_args()

    if a.command == "convert":
        with open(a.file, "rb") as f:
            raw = f.read()
        if len(raw) < RECORD or not raw[7] & EVENT or raw[0] != EV_FILE:
            raise Ba2Error(f"{a.file} is not a BA2 log")
        write_log(raw, a.out)
        return 0

    dev = Device()
    if a.command == "status":
        print_status(dev.status())
    elif a.command == "arm":
        if a.id is None and not a.bus_error:
            ap.error("arm needs --bus-error, --id or both")
        ext = a.ext or (a.id or 0) > 0x7FF
        full = 0x1FFFFFFF if ext else 0x7FF
        dev.arm((1 if a.bus_error else 0) | (2 if a.id is not None else 0),
                a.id or 0, full if a.mask is None else a.mask, ext,
                {"can0": 1, "can1": 2, "both": 3}[a.channel], a.after)
        print("armed")
    elif a.command == "force":
        dev.force()
    elif a.command == "off":
        dev.disarm()
    elif a.command == "read":
        s = dev.wait_done(a.wait)
        print_status(s)
        start = time.monotonic()
        raw = dev.read(s["records"])
        print(f"read {len(raw) / 1e6:.1f} MB in {time.monotonic() - start:.1f} s")
        if a.out.lower().endswith(".ba2"):
            with open(a.out, "wb") as f:
                f.write(raw)
        else:
            write_log(raw, a.out, s["index"])
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (Ba2Error, OSError) as e:
        print(f"ERROR: {e}", file=sys.stderr)
        sys.exit(2)
