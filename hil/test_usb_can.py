#!/usr/bin/env python3
"""Tests for the Windows way of the rig scripts, without a board, on Windows and
Linux. Needs the package in python/: python hil/test_usb_can.py"""

import os
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, "..", "tools")]
import can  # noqa: E402
import ba2_capture  # noqa: E402
import can_suite  # noqa: E402
import station  # noqa: E402
import usb_can  # noqa: E402
from can_plan import Plan  # noqa: E402

BUS_ERROR = can.Message(is_error_frame=True)


def message(f):
    return can.Message(arbitration_id=f.id, is_extended_id=f.ext, is_remote_frame=f.kind == "remote",
                       is_fd=f.kind in ("fd", "brs"), bitrate_switch=f.kind == "brs",
                       error_state_indicator=f.esi, dlc=len(f.data),
                       data=b"" if f.kind == "remote" else f.data)


def make_plan(*commands):
    plan = Plan()
    for c in commands:
        plan.command(c)
    return plan


def test_frames():
    """What usb_can delivers is judged like the frames of a Linux socket."""
    plans = (make_plan("can fd 1m 5m", "frame mix", "len all", "id mix 100 1ff", "esi mix", "count 500"),
             make_plan("can classic 500k", "frame mix", "len all", "id 000 7ff", "count 500"))
    for n, plan in enumerate(plans):
        sender = can.Bus(interface="virtual", channel=f"t{n}")
        opened = {}

        def open_bus(name, timing, listen_only):
            opened.update(timing=timing, listen_only=listen_only)
            return can.Bus(interface="virtual", channel=name)

        usb_can.usb.open_bus = open_bus
        receiver = usb_can.Receiver(f"t{n}", plan)
        assert opened["listen_only"] and opened["timing"].bitrate == plan.bitrate
        assert opened["timing"].data_bitrate == (plan.dbitrate or None)
        for i in range(plan.count):
            sender.send(message(plan.frame(i)))
        sender.send(BUS_ERROR)
        end = time.monotonic() + 5
        while len(receiver.raw) <= plan.count and time.monotonic() < end:
            time.sleep(0.01)
        assert receiver.new_drops() == 0
        receiver.close()
        sender.shutdown()
        result = can_suite.Result(plan, receiver.raw)
        assert result.ok and result.errors == 1, (result.missing, result.wrong, result.example)


def test_lost_connection():
    class Bus:
        def recv(self, timeout):
            raise can.CanOperationError("gone")

        def shutdown(self):
            pass

    usb_can.usb.open_bus = lambda *a, **k: Bus()
    receiver = usb_can.Receiver("x", Plan())
    receiver.thread.join()
    try:
        receiver.new_drops()
        raise SystemExit("a lost connection was not noticed")
    except OSError:
        pass
    receiver.close()


def test_find():
    usb_can.usb.find = lambda: [("A", {0: "A@0", 1: "A@1"}, None), ("B", {0: "B@0", 1: "B@1"}, None)]
    assert usb_can.find("B") == [("B@0", 0, "B"), ("B@1", 1, "B")]
    try:
        usb_can.find()
        raise SystemExit("two boards were not noticed")
    except OSError:
        pass


def test_recording_over_winusb():
    """ba2_capture.py on Windows, with a pretended WinUSB interface."""
    from python_can_gs_usb_fd import _winusb
    status = struct.pack(ba2_capture.Device.FORMAT, 0x42324142, 1, 3, 0, 0, 70000, *[0] * 11, 5)
    records = bytes(range(ba2_capture.RECORD)) * 100
    log = []

    class Interface:
        def __init__(self, where):
            assert where == "board"

        def ctrl_transfer(self, kind, request, value, index, data, timeout):
            log.append((kind, request, value, index))
            return status[:data] if kind == 0xC0 else len(data)

        def read(self, endpoint, size, timeout):
            assert endpoint == 0x82
            at = (log[-1][2] | log[-1][3] << 16) * ba2_capture.RECORD
            return records[at:at + size]

    _winusb.WinUsbInterface = Interface
    _winusb.list_interfaces = lambda guid: ["board"] if guid == ba2_capture.RECORDS_GUID else []
    dev = ba2_capture.Device.__new__(ba2_capture.Device)
    dev.usb = ba2_capture.WindowsUsb()
    s = dev.status()
    assert (s["state"], s["records"], s["dma_errors"]) == (3, 70000, 5)
    assert dev.read(100) == records
    assert log[1:] == [(0x40, 0x63, 0, 0), (0x40, 0x63, 56, 0)]


def test_generator_rates():
    assert station.generator_rate(500_000, None) == "can classic 500k"
    assert station.generator_rate(1_000_000, 5_000_000) == "can fd 1m 5m"


if __name__ == "__main__":
    for name, test in list(globals().items()):
        if name.startswith("test_"):
            test()
            print(f"{name}: ok")
