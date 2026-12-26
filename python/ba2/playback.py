"""Plays a log file from the RAM of BA2: BA2 itself starts each frame at its microsecond.
Guide: docs/BLF_PLAYBACK.md. Numbers and layouts are those of
firmBoard735/Core/Inc/can_play.h."""
from __future__ import annotations

import os
import random
import struct
import threading
import time
from collections.abc import Iterable, Mapping
from dataclasses import asdict, dataclass

from .channel import Channel
from .control import Board
from .errors import Ba2Error, PlaybackEnded
from .recording import CHANNELS, Recording

MAGIC = b"BA2P"
PACKET_RECORDS = 6
PACKETS_AT_ONCE = 32
_STATUS = struct.Struct("<4sHHI4B6IQQ")
_CHANNEL = struct.Struct("<IiiIIIq")
_WORDS = struct.Struct("<124I")
IDLE, LOADING, READY, PLAYING, STOPPING, ENDED = range(6)
DONE, COMMAND = 0, 1
REASONS = (
    "every frame was sent",
    "stopped by command",
    "the PC did not refill BA2's RAM in time",
    "no other node acknowledges the frames",
    "the bus has no room for the frames: they came too late",
    "bus-off: too many errors while sending",
    "the channel was closed or the USB connection was lost",
    "a block was damaged in BA2's HyperRAM",
    "a packet from the PC was missing or damaged",
    "BA2 can't send this frame on this channel (CAN FD on a channel for classic CAN?)",
    "BA2 is too hot to send",
    "the SD card log uses the same memory",
    "BA2 is restarting",
)


@dataclass(frozen=True)
class ChannelTiming:
    """Start of the frames on the bus, measured by BA2, less the wanted time, in us."""

    sent: int
    mean_us: float
    min_us: int
    max_us: int
    over_10us: int           # frames later than that, usually because the bus was busy
    over_100us: int
    request_max_us: int      # latest order to the CAN controller; the rest is the bus


@dataclass(frozen=True)
class PlaybackResult:
    complete: bool           # every frame was sent
    reason: str
    frames: int              # in the recording
    start_us: int            # time 0 of the recording on BA2's clock
    start_delay_ms: float    # from start() to the answer of BA2, on the PC's clock
    least_in_ram: int | None   # frames, while the PC refilled it. None = it all fitted
    channels: dict[str, ChannelTiming]

    @property
    def sent(self) -> int:
        return sum(c.sent for c in self.channels.values())

    def as_dict(self) -> dict:
        return asdict(self)

    def __str__(self) -> str:
        lines = [f"{'complete' if self.complete else 'NOT COMPLETE'}: {self.reason}, "
                 f"{self.sent} of {self.frames} frames"]
        for name, c in self.channels.items():
            lines.append(f"{name}: {c.sent} frames, start late by {c.min_us} to {c.max_us} us, "
                         f"mean {c.mean_us:.2f} us; {c.over_10us} over 10 us, {c.over_100us} over "
                         f"100 us; BA2's part at most {c.request_max_us} us")
        if self.least_in_ram is not None:
            lines.append(f"at least {self.least_in_ram} frames were in BA2's RAM")
        return "\n".join(lines)


@dataclass(frozen=True)
class _Status:
    id: int
    state: int
    reason: int
    channel: int
    detail: int
    total: int
    accepted: int
    limit: int
    least: int
    start_us: int
    channels: tuple[tuple, ...]

    @classmethod
    def unpack(cls, raw: bytes) -> _Status:
        if len(raw) < _STATUS.size + 2 * _CHANNEL.size or raw[:4] != MAGIC:
            raise Ba2Error("BA2 gave a playback status that can't be read")
        _, _, _, id_, state, reason, channel, _, detail, total, accepted, limit, least, _, \
            start, _ = _STATUS.unpack_from(raw)
        return cls(id_, state, reason, channel, detail, total, accepted, limit, least, start,
                   tuple(_CHANNEL.unpack_from(raw, _STATUS.size + n * _CHANNEL.size)
                         for n in range(2)))

    def text(self) -> str:
        where = f"{CHANNELS[self.channel]}: " if self.channel < 2 else ""
        what = REASONS[self.reason] if self.reason < len(REASONS) else f"reason {self.reason}"
        return where + what


def packet(play_id: int, first: int, records: bytes) -> bytes:
    """CAN_PlayPacket: up to 6 records"""
    records = records.ljust(_WORDS.size, b"\0")
    total = 0
    for word in _WORDS.unpack(records):
        total = ((total << 1 | total >> 31) & 0xFFFFFFFF) + word & 0xFFFFFFFF
    return MAGIC + struct.pack("<3I", play_id, first, total) + records


class Playback:
    """A log file in BA2, ready to start.

        with ba2.open("J4", database="car.dbc") as j4:
            with ba2.Playback("drive.blf", {1: j4}, leave_out_ecu="Engine") as playback:
                playback.start()
                j4.wait_for("EngineStatus", {"State": "Running"}, timeout=2)
                print(playback.wait())

    Making it reads the file and loads BA2, start() then only sends a short command.
    Frames that don't fit into BA2's RAM (51,600) are refilled while it plays, so keep the
    program running until wait() returns. The played frames are received like those of
    other nodes. The channels can send as usual, but not close to a played frame."""

    def __init__(self, recording: str | os.PathLike | Recording,
                 channels: Mapping[int | str, Channel], *,
                 leave_out: Iterable[str | int] | str | int = (),
                 leave_out_ecu: Iterable[str] | str = (),
                 only: Iterable[str | int] | str | int = (),
                 stamps: str = "auto", max_late: float = 0.1,
                 serial: str | None = None, load_timeout: float = 30.0):
        """channels: which channel of the file goes to which connector, {1: j4, 2: j5}.
        leave_out: messages that the real ECU sends, by name or ID; leave_out_ecu: all
        messages of this ECU in the DBC or ARXML file. only: nothing but these messages.
        max_late: seconds; a frame that waits longer for the bus ends the playback."""
        by_name = {c.name: c for c in channels.values()}
        for c in by_name.values():
            if c.listen_only:
                raise Ba2Error(f"{c.name} is open for listening only, it can't play")
        self._own = not isinstance(recording, Recording)
        self.recording = Recording(
            recording, {k: c.name for k, c in channels.items()}, leave_out=leave_out,
            leave_out_ecu=leave_out_ecu, only=only, stamps=stamps,
            databases={n: c.database for n, c in by_name.items()},
            rates={n: (c.bitrate, c.data_bitrate) for n, c in by_name.items()},
        ) if self._own else recording
        self._board: Board | None = None
        self._thread: threading.Thread | None = None
        try:
            for name in self.recording.used:
                if name not in by_name:
                    raise Ba2Error(f"the recording has frames for {name}, which is not open")
                if self.recording.fd[name] and not by_name[name].fd:
                    raise Ba2Error(f"the recording has {self.recording.fd[name]} CAN FD frames "
                                   f"for {name}, open it with data_bitrate=")
            self._board = Board(serial)
            self._id = random.randrange(1, 1 << 32) | 1
            self._changed = threading.Condition()
            self._status: _Status | None = None
            self._failure: Exception | None = None
            self._closing = False
            self._start_delay = 0.0
            self._stopped_here = False
            self._load(load_timeout, max_late)
        except BaseException:
            self.close()
            raise

    def __enter__(self) -> Playback:
        return self

    def __exit__(self, *exc) -> None:
        self.close()

    def _load(self, timeout: float, max_late: float) -> None:
        if self._read_status().state in (PLAYING, STOPPING):
            raise Ba2Error("BA2 is playing something else. Stop it first: ba2 play-stop")
        mask = sum(1 << CHANNELS.index(name) for name in self.recording.used)
        self._board.play_prepare(self._id, len(self.recording), mask, round(max_late * 1e6))
        end = time.monotonic() + 1.0
        while self._read_status().id != self._id:
            if time.monotonic() >= end:
                raise Ba2Error("BA2 did not take the playback")
            time.sleep(0.002)
        self._thread = threading.Thread(target=self._refill, name="ba2 playback", daemon=True)
        self._thread.start()
        self._wait(READY, timeout, f"BA2 was not loaded within {timeout:g} s")

    def _read_status(self) -> _Status:
        return _Status.unpack(self._board.play_status())

    def _refill(self) -> None:
        """Loads the RAM, keeps it full, and hears when it is over."""
        sent = 0
        total = len(self.recording)
        try:
            while not self._closing:
                now = self._read_status()
                with self._changed:
                    before = self._status
                    if before is None or (now.id, now.state) != (before.id, before.state):
                        self._changed.notify_all()
                    self._status = now
                if now.id != self._id or now.state in (IDLE, ENDED):
                    return
                packets = []
                while sent < now.limit and len(packets) < PACKETS_AT_ONCE:
                    packets.append(packet(self._id, sent,
                                          self.recording.records(sent, PACKET_RECORDS)))
                    sent += PACKET_RECORDS
                if packets:
                    self._board.play_write(b"".join(packets))
                elif now.state == READY or sent >= total:
                    time.sleep(0.01)
                else:
                    time.sleep(0.002)
        except Exception as e:                # for the program that waits
            with self._changed:
                self._failure = e
                self._changed.notify_all()

    def _wait(self, state: int, timeout: float | None, text: str) -> _Status:
        """Until this state or the end."""
        def there() -> bool:
            s = self._status
            return self._failure is not None or \
                s is not None and (s.state in (state, ENDED) or s.id != self._id)
        with self._changed:
            if not self._changed.wait_for(there, timeout):
                raise Ba2Error(text)
            if self._failure:
                raise Ba2Error(f"the connection for the playback broke: {self._failure}") \
                    from self._failure
            s = self._status
        if s.id != self._id:
            raise Ba2Error("another program has loaded a playback into BA2")
        if state != ENDED and s.state == ENDED:
            raise Ba2Error(f"BA2 can't play this: {s.text()}{self._where(s)}")
        return s

    def _where(self, s: _Status) -> str:
        """The frame that was refused."""
        if s.reason == 9 and s.channel >= 2 and s.detail < len(self.recording):
            return f" (frame {s.detail + 1} of the recording)"
        return ""

    def _loaded(self, s: _Status) -> str:
        """How the refill went, when it was needed."""
        if s.least == 0xFFFFFFFF:
            return ""
        return f" ({s.accepted} frames were loaded, at least {s.least} were in BA2's RAM)"

    def start(self) -> None:
        """BA2 starts the first frame less than 0.1 ms after it has got this command."""
        begin = time.perf_counter()
        try:
            self._board.play_start(self._id)
        except Ba2Error as e:
            s = self._read_status()
            if s.state == READY:
                raise Ba2Error("BA2 did not start: a channel is not open for sending, or BA2 is "
                               "too hot (ba2 status)") from e
            raise Ba2Error("BA2 did not start: the playback is "
                           + ("running" if s.state == PLAYING else f"over: {s.text()}")) from e
        self._start_delay = time.perf_counter() - begin

    def check_ready(self) -> None:
        """Raises Ba2Error when it can't be started any more."""
        self._wait(READY, 0.0, "the playback is not ready")

    @property
    def running(self) -> bool:
        s = self._read_status()
        return s.id == self._id and s.state in (PLAYING, STOPPING)

    def stop(self) -> None:
        """Frames that BA2 has already given to the CAN controller are still sent."""
        self._stopped_here = True
        self._board.play_stop()

    def result(self) -> PlaybackResult:
        """How it stands now."""
        return self._result(self._read_status())

    def _result(self, s: _Status) -> PlaybackResult:
        channels = {}
        for name, (sent, low, high, over10, over100, request, total) in zip(CHANNELS, s.channels):
            if self.recording.count[name]:
                channels[name] = ChannelTiming(sent, round(total / sent, 3) if sent else 0.0,
                                               low, high, over10, over100, request)
        over = s.state == ENDED
        return PlaybackResult(over and s.reason == DONE,
                              s.text() if over else "not over yet", s.total, s.start_us,
                              round(self._start_delay * 1000, 3),
                              None if s.least == 0xFFFFFFFF else s.least, channels)

    def over(self, timeout: float = 0.0) -> bool:
        """Is it over, or within so many seconds?"""
        with self._changed:
            return self._changed.wait_for(
                lambda: self._failure is not None or self._status is not None and
                (self._status.state in (IDLE, ENDED) or self._status.id != self._id), timeout)

    def wait(self, timeout: float | None = None) -> PlaybackResult:
        """Until the last frame is sent. Raises PlaybackEnded when it ended early,
        except after stop()."""
        if timeout is None:
            timeout = self.recording.seconds + 30
        s = self._wait(ENDED, timeout, f"the playback is not over after {timeout:g} s")
        result = self._result(s)
        if s.reason != DONE and not (s.reason == COMMAND and self._stopped_here):
            raise PlaybackEnded(f"the playback ended after {result.sent} of {result.frames} frames: "
                                f"{s.text()}{self._where(s)}{self._loaded(s)}")
        return result

    def close(self) -> None:
        """Stops it if it still runs."""
        if self._board:
            try:
                if self._thread and self._failure is None:
                    s = self._read_status()
                    if s.id == self._id and s.state in (PLAYING, STOPPING, LOADING, READY):
                        self._board.play_stop()
            except Ba2Error:
                pass                          # it is gone, and with it the playback
            self._closing = True
            if self._thread:
                self._thread.join()
            self._board.close()
            self._board = None
        if self._own:
            self.recording.close()
