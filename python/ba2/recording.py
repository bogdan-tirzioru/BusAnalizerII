"""Log files (BLF, ASC, candump and what else python-can reads) as a list of frames to
play: which channel goes where, what is left out, and when each frame starts."""
from __future__ import annotations

import array
import collections
import mmap
import os
import struct
import tempfile
from collections.abc import Iterable, Mapping

import can

from .database import Database, _pick
from .errors import Ba2Error
from .frame import FD_LENGTHS, Frame
from .length import bits

# CAN_PlayRecord in can_play.h: time, then CAN_SnifferFrame
RECORD = struct.Struct("<QIHBB64s")
_BODY = struct.Struct("<IHBB64s")
EXTENDED, REMOTE, FD, BRS, J4 = 1, 2, 4, 8, 32
CHANNELS = ("J4", "J5")

# How exact a time in a log file is: BLF often counts in steps of 10 us.
TOLERANCE_US = 12.0
# So many frames per channel are looked at to find out what the times mean.
LOOK_AT = 20_000
STAMPS = ("auto", "start", "end")


class _Stamps:
    """Does the time of a frame in the file say when it started or when it was complete?
    On one bus a frame can't start before the one in front of it is over. For the wrong
    answer that would happen as soon as frames of different length are close together."""

    def __init__(self, bitrate: int, data_bitrate: int | None):
        self.rates = bitrate, data_bitrate
        self.last: tuple[float, float] | None = None
        self.wrong = {"start": 0, "end": 0}
        self.seen = 0

    def add(self, time_us: float, frame: Frame) -> None:
        if self.seen >= LOOK_AT:
            return
        self.seen += 1
        length = duration_us(frame, *self.rates)
        if self.last:
            gap = time_us - self.last[0]
            self.wrong["start"] += gap < self.last[1] - TOLERANCE_US
            self.wrong["end"] += gap < length - TOLERANCE_US
        self.last = time_us, length


def duration_us(frame: Frame, bitrate: int, data_bitrate: int | None) -> float:
    """From the start bit to the end of the frame, without the pause of 3 bits."""
    slow, fast = bits(frame)
    return (slow - 3) * 1e6 / bitrate + fast * 1e6 / (data_bitrate or bitrate)


def _decide(looks: Iterable[_Stamps]) -> tuple[str, bool]:
    """(start or end, is it certain)"""
    looks = list(looks)
    seen = sum(look.seen for look in looks)
    wrong = {kind: sum(look.wrong[kind] for look in looks) for kind in ("start", "end")}
    few = 1 + seen // 1000       # a log can have a few odd times
    if wrong["end"] > few >= wrong["start"]:
        return "start", True
    if wrong["start"] > few >= wrong["end"]:
        return "end", True
    return "start", False


class _Filter:
    """Messages by ID, by name, or all that an ECU sends."""

    def __init__(self, items, ecus, databases: Mapping[str, Database | None]):
        self.ids: set[tuple[str, int, bool]] = set()
        self.texts: dict[tuple[str, int, bool], str] = {}
        for item in _several(items):
            where, name = CHANNELS, item
            if isinstance(item, str) and item[:3].upper() in ("J4:", "J5:"):
                where, name = (item[:2].upper(),), item[3:]
            found = [(c, *key) for c in where if c in databases
                     for key in self._keys(name, databases[c])]
            if not found:
                raise Ba2Error(f"{item} is neither a message of the database nor an ID in hex")
            self._add(found, str(item) if isinstance(item, str) else f"{item:X}")
        for ecu in _several(ecus):
            senders: dict[str, list] = collections.defaultdict(list)
            for c, database in databases.items():
                for m in database.messages if database else ():
                    for sender in m.senders:
                        senders[sender].append((c, m.frame_id, m.is_extended_frame))
            if not senders:
                raise Ba2Error(f"{ecu}: no database says which ECU sends which message")
            self._add(_pick(senders, ecu, "ECU"), ecu)

    def _add(self, keys, text: str) -> None:
        for key in keys:
            self.ids.add(key)
            self.texts.setdefault(key, text)

    @staticmethod
    def _keys(name: str | int, database: Database | None) -> list[tuple[int, bool]]:
        if isinstance(name, int):
            return [(name, name > 0x7FF)]
        if database and name in database.names:
            m = database.message(name)
            return [(m.frame_id, m.is_extended_frame)]
        try:
            can_id = int(name, 16)
        except ValueError:
            return []
        return [(can_id, len(name.lower().removeprefix("0x")) == 8 or can_id > 0x7FF)]


def _several(items) -> list:
    return [items] if isinstance(items, (str, int)) else list(items or ())


class Recording:
    """The frames of a log file for J4 and J5, sorted by time. They are kept in a
    temporary file, so a long log does not fill the memory of the PC."""

    def __init__(self, path: str | os.PathLike,
                 channels: Mapping[int | str, str] | None = None, *,
                 leave_out: Iterable[str | int] | str | int = (),
                 leave_out_ecu: Iterable[str] | str = (),
                 only: Iterable[str | int] | str | int = (),
                 databases: Mapping[str, Database | None] | None = None,
                 rates: Mapping[str, tuple[int, int | None]] | None = None,
                 stamps: str = "auto"):
        """channels: which channel of the file goes to which connector, {1: "J4", 2: "J5"}
        if nothing is given. rates: bit rate and data bit rate per connector."""
        if stamps not in STAMPS:
            raise Ba2Error(f"stamps is one of {', '.join(STAMPS)}")
        self.path = os.fspath(path)
        self.channels = {str(k): v.upper() for k, v in (channels or {1: "J4", 2: "J5"}).items()}
        for v in self.channels.values():
            if v not in CHANNELS:
                raise Ba2Error(f"{v} is not a connector of BA2, there are J4 and J5")
        databases = {c: (databases or {}).get(c) for c in set(self.channels.values())}
        self._rates = {c: (rates or {}).get(c, (1_000_000, None)) for c in databases}
        self._out = _Filter(leave_out, leave_out_ecu, databases)
        self._only = _Filter(only, (), databases)
        self.count: collections.Counter[str] = collections.Counter()      # to play, per connector
        self.left_out: collections.Counter[str] = collections.Counter()   # why, how many
        self.fd: collections.Counter[str] = collections.Counter()         # CAN FD, per connector
        self.in_file: collections.Counter[str] = collections.Counter()    # per channel of the file
        self.stamps, self.stamps_certain = stamps, True
        self._file = tempfile.TemporaryFile(prefix="ba2-play-")
        self._map: mmap.mmap | None = None
        self._order: list[int] | None = None
        self._read()
        self.used = [c for c in CHANNELS if self.count[c]]
        if not len(self):
            raise Ba2Error(f"{self.path}: nothing to play. " + (
                "Frames per channel of the file: "
                + ", ".join(f"{k}: {n}" for k, n in sorted(self.in_file.items()))
                + "; left out: " + (", ".join(f"{k}: {n}" for k, n in self.left_out.items()) or "0")
                if self.in_file else "It has no CAN frames"))

    def __len__(self) -> int:
        return len(self._times)

    @property
    def seconds(self) -> float:
        """Between the first and the last frame."""
        return self._time(len(self) - 1) / 1e6

    def _read(self) -> None:
        times = array.array("d")
        looks = {c: _Stamps(*self._rates[c]) for c in self._rates}
        try:
            reader = can.LogReader(self.path)
        except Exception as e:                # each format has its own errors
            raise Ba2Error(f"can't read {self.path}: {e}") from e
        try:
            with reader:
                for m in reader:
                    self._take(m, times, looks)
        except Exception as e:
            raise Ba2Error(f"{self.path}: damaged behind frame {sum(self.in_file.values())}: "
                           f"{e}") from e
        if self.stamps == "auto":
            self.stamps, self.stamps_certain = _decide(looks.values())
        self._file.flush()
        if times:
            self._map = mmap.mmap(self._file.fileno(), 0, access=mmap.ACCESS_READ)
        if self.stamps == "end":
            for n, t in enumerate(times):
                channel, frame = self._frame(n)
                times[n] = t - duration_us(frame, *self._rates[channel])
        if any(b < a for a, b in zip(times, times[1:])):
            self._order = sorted(range(len(times)), key=times.__getitem__)
        first = min(times, default=0.0)
        self._times = array.array("Q", (round(t - first) for t in times))

    def _take(self, m: can.Message, times: array.array, looks: Mapping[str, _Stamps]) -> None:
        name = str(m.channel + 1) if isinstance(m.channel, int) else str(m.channel or 1)
        if m.is_error_frame:
            self.left_out["error frames"] += 1
            return
        self.in_file[name] += 1
        channel = self.channels.get(name)
        if channel is None:
            self.left_out[f"channel {name}"] += 1
            return
        flags = (m.is_extended_id * EXTENDED | m.is_remote_frame * REMOTE | m.is_fd * FD
                 | (m.is_fd and m.bitrate_switch) * BRS | (channel == "J4") * J4)
        length = min(m.dlc, 64 if m.is_fd else 8)
        dlc = next(n for n, size in enumerate(FD_LENGTHS) if size >= length)
        data = b"" if m.is_remote_frame else bytes(m.data[:length])
        time_us = m.timestamp * 1e6
        # Also what is left out was on that bus.
        if self.stamps == "auto" and not m.is_remote_frame:
            looks[channel].add(time_us, Frame(m.arbitration_id, data.ljust(FD_LENGTHS[dlc], b"\0"),
                                              m.is_extended_id, m.is_fd, bool(flags & BRS)))
        key = channel, m.arbitration_id, m.is_extended_id
        if key in self._out.ids:
            self.left_out[self._out.texts[key]] += 1
            return
        if self._only.ids and key not in self._only.ids:
            self.left_out["not chosen"] += 1
            return
        self._file.write(_BODY.pack(m.arbitration_id, 0, dlc, flags, data))
        times.append(time_us)
        self.count[channel] += 1
        self.fd[channel] += m.is_fd

    def _frame(self, n: int) -> tuple[str, Frame]:
        can_id, _, dlc, flags, data = _BODY.unpack_from(self._map, n * _BODY.size)
        remote = bool(flags & REMOTE)
        return ("J4" if flags & J4 else "J5",
                Frame(can_id, b"" if remote else data[:FD_LENGTHS[dlc]], bool(flags & EXTENDED),
                      bool(flags & FD), bool(flags & BRS), remote))

    def _time(self, n: int) -> int:
        return self._times[self._order[n] if self._order else n]

    def frames(self) -> Iterable[Frame]:
        """What will be played: timestamp = seconds from the start."""
        for n in range(len(self)):
            channel, f = self._frame(self._order[n] if self._order else n)
            yield Frame(f.id, f.data, f.extended, f.fd, f.brs, f.remote, self._time(n) / 1e6,
                        channel)

    def records(self, first: int, count: int) -> bytes:
        """As BA2 wants them (CAN_PlayRecord)."""
        size = _BODY.size
        out = []
        for n in range(first, min(first + count, len(self))):
            at = self._order[n] if self._order else n
            out.append(self._times[at].to_bytes(8, "little"))
            out.append(self._map[at * size:(at + 1) * size])
        return b"".join(out)

    def close(self) -> None:
        if self._map:
            self._map.close()
        self._file.close()

    def as_dict(self) -> dict:
        return {"file": self.path, "frames": dict(self.count), "seconds": self.seconds,
                "left_out": dict(self.left_out), "stamps": self.stamps,
                "stamps_certain": self.stamps_certain}

    def __str__(self) -> str:
        text = (f"{self.path}: {len(self)} frames in {self.seconds:.3f} s ("
                + ", ".join(f"{c}: {self.count[c]}" for c in self.used) + ")")
        if self.left_out:
            text += "; left out: " + ", ".join(f"{k}: {n}" for k, n in self.left_out.items())
        text += f"; the times say the {self.stamps} of a frame"
        return text if self.stamps_certain else text + " (assumed, the file does not show it)"
