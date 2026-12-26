"""Finds BA2 and opens its channels, on Linux and Windows."""
from __future__ import annotations

import os
import sys
import time
from dataclasses import dataclass, field

import can

from . import control, linux, usb
from .channel import Channel
from .database import Database
from .errors import Ba2Error
from .timing import Timing

CONNECTORS = ("J4", "J5")        # USB channel 0 and 1
INTERFACES = ("auto", "socketcan", "usb", "virtual")


@dataclass(frozen=True)
class Device:
    """A BA2 that is connected to this PC."""

    serial: str
    interface: str                    # "socketcan" (Linux) or "usb" (Windows)
    channels: dict[str, str] = field(hash=False)   # connector -> name in python-can
    can_send: bool | None = None      # None = this interface does not tell


def _interface(name: str | None) -> str:
    name = name or os.environ.get("BA2_INTERFACE") or "auto"
    if name not in INTERFACES:
        raise Ba2Error(f"unknown interface {name}, use one of {', '.join(INTERFACES)}")
    if name == "auto":
        return "socketcan" if sys.platform.startswith("linux") else "usb"
    return name


def devices(interface: str | None = None) -> list[Device]:
    """The BA2 boards connected to this PC."""
    interface = _interface(interface)
    if interface == "virtual":
        return [Device("virtual", interface, {c: c for c in CONNECTORS}, True)]
    found = linux.find() if interface == "socketcan" else usb.find()
    return [Device(serial, interface, {CONNECTORS[n]: name for n, name in sorted(channels.items())
                                       if n < len(CONNECTORS)}, can_send)
            for serial, channels, can_send in found]


def _find(serial: str | None, interface: str, connector: str, wait: float) -> Device:
    end = time.monotonic() + wait
    while True:
        found = devices(interface)
        fits = [d for d in found if serial in (None, d.serial) and connector in d.channels]
        if len(fits) == 1:
            return fits[0]
        if len(fits) > 1:
            raise Ba2Error("several BA2 are connected, choose one with serial=: "
                           + ", ".join(d.serial for d in fits))
        if time.monotonic() >= end:
            break
        time.sleep(0.2)
    if found:
        raise Ba2Error(f"no BA2 with {connector}" + (f" and serial number {serial}" if serial else "")
                       + ", but " + ", ".join(f"{d.serial} ({', '.join(d.channels)})" for d in found))
    raise Ba2Error("no BA2 found. " + (linux.HINT if interface == "socketcan" else usb.HINT))


def open(connector: str = "J4", *, bitrate: int = 1_000_000,
         data_bitrate: int | None = None, listen_only: bool = False,
         database=None, serial: str | None = None, interface: str | None = None,
         wait: float = 0.0, allow_loss: bool = False) -> Channel:
    """Open J4 or J5 of a BA2.

    bitrate:      1 Mbit/s if not given.
    data_bitrate: switches CAN FD on, for example 2_000_000. None = classic CAN.
    listen_only:  BA2 stays silent on the bus. Otherwise it acknowledges the
                  frames of all other nodes, so all bit rates must be right.
    database:     DBC or ARXML file, a list of them, or a Database.
    serial:       serial number, needed when several BA2 are connected.
    interface:    "socketcan" (the default on Linux), "usb" (Windows) or
                  "virtual": no board, J4 and J5 of this program are on one
                  simulated bus. The environment variable BA2_INTERFACE sets
                  another default.
    wait:         seconds to wait for BA2 to appear, for example after a reset.
    allow_loss:   only count the frames that BA2 could not bring to the PC
                  (channel.lost). Otherwise reading raises FramesLost at the gap.
    """
    connector = connector.upper()
    if connector not in CONNECTORS:
        raise Ba2Error(f"unknown channel {connector}, use {' or '.join(CONNECTORS)}")
    timing = Timing(bitrate, data_bitrate)
    database = Database.load(database)
    device = _find(serial, _interface(interface), connector, wait)
    if device.can_send is False and not listen_only:
        raise Ba2Error("the firmware of this BA2 can only listen. Open it with listen_only=True, "
                       "or flash firmware that can send (master since 2026-12-25)")
    name, on_close, exact = device.channels[connector], None, False
    try:
        if device.interface == "virtual":
            bus = can.Bus(interface="virtual", channel="ba2", receive_own_messages=True)
        elif device.interface == "socketcan":
            bus, on_close = linux.open_bus(name, timing, listen_only)
            exact = linux.has_exact_times(name)
        else:
            bus = usb.open_bus(name, timing, listen_only)
            exact = usb.has_exact_times(bus)
    except Ba2Error:
        raise
    except (can.CanError, OSError) as e:
        raise Ba2Error(f"can't open {connector} ({name}): {e}") from e
    if device.interface != "virtual":
        try:                         # for the times in BA2's error log
            with control.Board(device.serial, wait=0.2) as board:
                board.set_time()
                stopped = board.status().stopped
        except Ba2Error:             # older firmware, or no rights: the log says "not set"
            stopped = False
        if stopped:
            bus.shutdown()
            if on_close:
                on_close()
            raise Ba2Error(f"can't open {connector}: {control.STOPPED}")
    return Channel(bus, connector, timing.fd, listen_only, database, on_close, exact,
                   bitrate, data_bitrate, allow_loss)
