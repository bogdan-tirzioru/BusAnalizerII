"""An emulated ECU on the BA1 board (F52), to try tests without a real ECU.

BA1 runs the firmware generator_CAN of the BusAnalizer repository. This module
turns names from a DBC or ARXML file into its "ecu ..." commands, which are
described in USAGE.md there. Change both together.
"""
from __future__ import annotations

import math
import os
import re
import time
from collections.abc import Mapping

import serial
from serial.tools import list_ports

from .database import Database, raw_value, signal_of
from .errors import Ba2Error

VID, PID = 0x1209, 0x0001
PRODUCT = "BusAnalizer CAN generator"
BIT_RATES = {125_000: "125k", 250_000: "250k", 500_000: "500k", 1_000_000: "1m"}
DATA_BIT_RATES = {1_000_000: "1m", 2_000_000: "2m", 4_000_000: "4m", 5_000_000: "5m"}
MESSAGES = 16
# With a negative factor the raw values run the other way.
MIRRORED = {"=": "=", "!=": "!=", "<": ">", "<=": ">=", ">": "<", ">=": "<="}


def find_ba1() -> str:
    """The serial port of BA1. The environment variable BA1_PORT sets another."""
    if port := os.environ.get("BA1_PORT"):
        return port
    # Windows does not tell the product name.
    found = [p.device for p in list_ports.comports()
             if (p.vid, p.pid) == (VID, PID) and PRODUCT in (p.product or PRODUCT)]
    if len(found) == 1:
        return found[0]
    if found:
        raise Ba2Error(f"several BA1 are connected, choose one with port=: {', '.join(found)}")
    raise Ba2Error("no BA1 found. Is its USB cable plugged in? Another port can be given with "
                   "port= or in BA1_PORT")


class Console:
    """The command line of BA1."""

    def __init__(self, port: str | None = None):
        port = port or find_ba1()
        try:
            self._serial = serial.Serial(port, 115200, timeout=0.05, write_timeout=2,
                                         exclusive=True)
        except (OSError, ValueError) as e:      # SerialException is an OSError
            raise Ba2Error(f"can't open BA1 at {port}: {e}") from e
        self.port = port
        self._pending = b""
        try:
            # Finish a half-typed line and skip output from before.
            self._write("\r")
            end = time.monotonic() + 0.3
            while time.monotonic() < end:
                self._lines()
        except BaseException:
            self.close()
            raise

    def close(self) -> None:
        self._serial.close()

    def command(self, text: str, timeout: float = 3.0) -> list[str]:
        """Send one command and return the lines that BA1 printed up to its reply.
        Ba2Error if BA1 refuses it."""
        self._write(text + "\r")
        reply = r"ECU OK" if text.startswith("ecu") else r"TRAFFIC state|CAN STATUS|STRESS"
        out = []
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            for line in self._lines():
                if line.startswith("Unknown command"):
                    raise Ba2Error(f"BA1 does not know '{text}'" + (
                        ". It needs the generator_CAN firmware with the emulated ECU"
                        if text.startswith("ecu") else ""))
                if re.match(r"ECU invalid|TRAFFIC invalid|CAN command failed|CAN config failed|"
                            r"Command too long", line):
                    raise Ba2Error(f"BA1 refused '{text}': {line}")
                out.append(line)
                if re.match(reply, line):
                    return out
        raise Ba2Error(f"BA1 at {self.port} did not answer '{text}'")

    def _write(self, text: str) -> None:
        try:
            self._serial.write(text.encode("ascii"))
        except OSError as e:
            raise Ba2Error(f"lost the connection to BA1: {e}") from e

    def _lines(self) -> list[str]:
        """Complete lines, waits a moment if there are none."""
        try:
            data = self._serial.read(max(1, self._serial.in_waiting))
        except OSError as e:
            raise Ba2Error(f"lost the connection to BA1: {e}") from e
        *lines, self._pending = (self._pending + data).split(b"\n")
        return [line.decode("ascii", errors="replace").strip() for line in lines]


class EmulatedEcu:
    """BA1 as an ECU:

        with ba2.EmulatedEcu("network.dbc", data_bitrate=2_000_000) as ecu:
            ecu.copy("EngineData", "EngineSpeed", "EngineStatus", "MeasuredSpeed")
            ecu.answer("EngineData", "EngineStatus", delay=0.005)
            ecu.send_every("EngineLog", 0.1, counter="Counter")
            ecu.start()

    Opening it stops the CAN generator that BA1 normally is, sets the bit rate
    and empties the table of the ECU. Closing it stops the ECU.
    """

    def __init__(self, database, *, bitrate: int = 1_000_000, data_bitrate: int | None = None,
                 port: str | None = None):
        if bitrate not in BIT_RATES or data_bitrate not in (None, *DATA_BIT_RATES):
            raise Ba2Error("BA1 can do 125k, 250k, 500k and 1M, with CAN FD data at 1M, 2M, 4M "
                           "and 5M")
        self.database = Database.load(database)
        if self.database is None:
            raise Ba2Error("the emulated ECU needs a DBC or ARXML file")
        self.fd = data_bitrate is not None
        self._numbers: dict[str, int] = {}
        self.console = Console(port)
        try:
            self.console.command("stop")
            self.console.command(
                f"can fd {BIT_RATES[bitrate]} {DATA_BIT_RATES[data_bitrate]}" if self.fd
                else f"can classic {BIT_RATES[bitrate]}")
            self.console.command("ecu clear")
        except BaseException:
            self.console.close()
            raise

    def __enter__(self) -> EmulatedEcu:
        return self

    def __exit__(self, *exc) -> None:
        self.close()

    def close(self) -> None:
        try:
            self.stop()
        finally:
            self.console.close()

    # ---- what the ECU does

    def message(self, name: str, signals: Mapping[str, float | str] | None = None) -> None:
        """Values of a message that the ECU sends, also while it runs. Signals that
        are not given have the initial value of the file. Without this call all
        have it."""
        number = self._numbers.get(name, len(self._numbers))
        if number >= MESSAGES:
            raise Ba2Error(f"the emulated ECU can send {MESSAGES} different messages")
        frame = self.database.encode(name, signals)
        if frame.fd and not self.fd:
            raise Ba2Error(f"{name} is CAN FD. Open the ECU with data_bitrate=")
        kind = "brs" if frame.brs else "fd" if frame.fd else "classic"
        self.console.command(f"ecu msg {number} {_id(frame.id, frame.extended)} {kind} "
                             f"{frame.data.hex() or '-'}")
        self._numbers[name] = number

    def send_every(self, name: str, seconds: float | None, counter: str | None = None) -> None:
        """Send this message in cycles, None = no longer. counter: a signal that
        goes up by 1 with each message."""
        number = self._number(name)
        if counter:
            self.console.command(f"ecu counter {number} {self._field(name, counter)}")
        self.console.command(f"ecu cycle {number} "
                             + ("off" if seconds is None else _time(seconds)))

    def copy(self, received: str, signal: str, message: str, target: str) -> None:
        """When `received` arrives, copy its signal to a signal of `message`."""
        a, b = self._signal(received, signal), self._signal(message, target)
        if (a.scale, a.offset) != (b.scale, b.offset) or a.is_signed and not b.is_signed:
            raise Ba2Error(f"{signal} and {target} have different scaling, BA1 can copy only raw "
                           "values")
        self.console.command(f"ecu copy {self._id(received)} {_field(a)} {self._number(message)} "
                             f"{_field(b)}")

    def set_when(self, received: str, signal: str, operator: str, value: float | str,
                 message: str, target: str, new: float | str) -> None:
        """When `received` arrives and its signal fits, set a signal of `message`:
        set_when("EngineData", "EngineSpeed", ">", 0, "EngineStatus", "State", "Running")"""
        self.console.command(
            f"ecu set {self._id(received)} {self._condition(received, signal, operator, value)} "
            f"{self._number(message)} {self._field(message, target)} "
            f"{self._raw(message, target, new)}")

    def answer(self, received: str, message: str, delay: float = 0.0,
               when: tuple[str, str, float | str] | None = None) -> None:
        """When `received` arrives, send `message` after `delay` seconds.
        when: only if a signal of it fits, such as ("EngineSpeed", ">", 0).

        The ECU does things in the order in which they were entered, so call this
        after the copy() and set_when() that belong to the answer."""
        self.console.command(f"ecu answer {self._id(received)} {self._number(message)} "
                             f"{_time(delay)}"
                             + (f" {self._condition(received, *when)}" if when else ""))

    # ---- running

    def start(self) -> None:
        self.console.command("ecu start")

    def stop(self) -> None:
        """The table is kept, start() begins again."""
        self.console.command("ecu stop")

    def restart(self, seconds: float) -> None:
        """A sudden restart: the ECU leaves the bus at once, acknowledges nothing,
        and comes back with its first values after this time."""
        self.console.command(f"ecu restart {_time(seconds)}")

    def status(self) -> dict[str, int | str]:
        """Counters since start(): sent, onBus, rx (messages of others), answers,
        faults, restarts, dropped (no room to send) and more."""
        line = next(x for x in reversed(self.console.command("ecu status"))
                    if x.startswith("ECUSTAT "))
        return {k: int(v) if v.isdigit() else v for k, v in re.findall(r"(\w+)=(\w+)", line)}

    # ---- faults. times: only for the next messages, otherwise until no_fault()

    def missing(self, message: str, times: int | None = None) -> None:
        """Don't send it."""
        self._fault(message, "missing", times)

    def late(self, message: str, seconds: float, times: int | None = None) -> None:
        """Send it this much later."""
        self._fault(message, f"late {_time(seconds)}", times)

    def wrong(self, message: str, signal: str, value: float | str,
              times: int | None = None) -> None:
        """Send it with this value, whatever the ECU has calculated."""
        self._fault(message, f"wrong {self._field(message, signal)} "
                             f"{self._raw(message, signal, value)}", times)

    def no_fault(self, message: str) -> None:
        self._fault(message, "off", None)

    def _fault(self, message: str, what: str, times: int | None) -> None:
        self.console.command(f"ecu fault {self._number(message)} {what}"
                             + ("" if times is None else f" {times}"))

    # ---- names to numbers

    def _number(self, name: str) -> int:
        if name not in self._numbers:
            self.message(name)
        return self._numbers[name]

    def _id(self, name: str) -> str:
        m = self.database.message(name)
        return _id(m.frame_id, m.is_extended_frame)

    def _signal(self, message: str, name: str):
        s = signal_of(self.database.message(message), name)
        if s.conversion.is_float:
            raise Ba2Error(f"{message}: {name} is a floating point signal, BA1 can't use it")
        if s.multiplexer_ids is not None:
            raise Ba2Error(f"{message}: {name} is a multiplexed signal, BA1 can't use it")
        return s

    def _field(self, message: str, name: str) -> str:
        return _field(self._signal(message, name))

    def _raw(self, message: str, name: str, value: float | str) -> int:
        self._signal(message, name)
        return round(raw_value(self.database.message(message), name, value))

    def _condition(self, message: str, name: str, operator: str, value: float | str) -> str:
        if operator not in MIRRORED:
            raise Ba2Error(f"unknown comparison {operator}, use {' '.join(MIRRORED)}")
        s = self._signal(message, name)
        raw = self._raw(message, name, value)
        if not isinstance(value, str) and not math.isclose(raw * s.scale + s.offset, value,
                                                           rel_tol=1e-6, abs_tol=1e-9):
            raise Ba2Error(f"{message}: {name} goes in steps of {s.scale}, so it can't be "
                           f"compared with {value}")
        return f"{_field(s)} {MIRRORED[operator] if s.scale < 0 else operator} {raw}"


def _id(can_id: int, extended: bool) -> str:
    return f"{can_id:x}" + ("x" if extended else "")


def _field(signal) -> str:
    """As in a DBC file. cantools counts the start bit in the same way for an ARXML."""
    order = 1 if signal.byte_order == "little_endian" else 0
    return f"{signal.start}|{signal.length}@{order}{'-' if signal.is_signed else '+'}"


def _time(seconds: float) -> str:
    if not 0 <= seconds <= 60:
        raise Ba2Error(f"{seconds} s: BA1 can do 0 to 60 s")
    return f"{round(seconds * 1e6)}us"
