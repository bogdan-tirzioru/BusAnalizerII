"""One CAN connector of BA2, open for a test."""
from __future__ import annotations

import collections
import threading
import time
from collections.abc import Callable, Iterable, Mapping

import can

from .buserror import BusError
from .control import STOPPED
from .database import Database
from .errors import Ba2Error, FramesLost, NotAcknowledged, NotReceived
from .frame import Frame
from .length import duration

# Frames that wait for receive(). About 1 minute of a full bus.
MAX_WAITING = 1_000_000
# Frames on their way at the same time. Linux takes 10 per channel, BA2 16.
WINDOW = 8
# Seconds that a frame can wait in the PC while a bus load is measured.
LATE = 0.2


class _Sent:
    """A frame on its way: Linux or Windows has it, the confirmation is open."""

    def __init__(self, frame: Frame):
        self.frame = frame
        self.time: float | None = None   # when it was on the bus
        self.position = 0                # frames received before it


class Channel:
    """Made by ba2.open(). A thread reads all the time, so nothing is lost while
    the test does something else; receive() and wait_for() then take the frames
    in the order of the bus."""

    def __init__(self, bus: can.BusABC, name: str, fd: bool = False, listen_only: bool = False,
                 database: Database | None = None, on_close: Callable[[], None] | None = None,
                 exact_times: bool = False, bitrate: int = 1_000_000,
                 data_bitrate: int | None = None, allow_loss: bool = False):
        self.bus = bus               # the python-can bus, for what is missing here
        self.name = name
        self.fd = fd
        self.listen_only = listen_only
        self.database = database
        self.exact_times = exact_times   # measured by BA2, else by the PC
        self.bitrate, self.data_bitrate = bitrate, data_bitrate
        self.allow_loss = allow_loss
        self.lost = 0                    # frames that BA2 or the PC lost
        self.bus_errors = 0              # reports of BA2, at most 1000 a second
        self.last_bus_error = ""
        self.state = "active"            # or warning, passive, bus-off
        self.states: collections.Counter[str] = collections.Counter()   # how often it got there
        self._on_close = on_close
        self._changed = threading.Condition()
        self._send_lock = threading.Lock()
        self._received: collections.deque[tuple[float, Frame | FramesLost]] =\
            collections.deque()
        self._count = 0              # frames received since the channel was opened
        self._on_the_way: collections.deque[_Sent] = collections.deque()
        self._failure: str | None = None
        self._closing = False
        self._measured: list[tuple[float, Frame]] | None = None
        self._reader = threading.Thread(target=self._read, name=f"ba2 {name}", daemon=True)
        self._reader.start()

    def __enter__(self) -> Channel:
        return self

    def __exit__(self, *exc) -> None:
        self.close()

    def close(self) -> None:
        """Frames that nobody acknowledged so far are dropped."""
        if self._closing:
            return
        self._closing = True
        self._reader.join()
        try:
            self.bus.shutdown()
        finally:
            if self._on_close:
                self._on_close()

    # ---- sending

    def frame(self, message: str | int | Frame, data: bytes | Mapping | None = None, *,
              extended: bool | None = None, fd: bool | None = None, brs: bool | None = None,
              remote: bool = False) -> Frame:
        """What send() would send, without sending it."""
        if isinstance(message, Frame):
            return message
        if isinstance(message, str):
            if isinstance(data, (bytes, bytearray)):
                raise Ba2Error(f"{message}: give signal values, or an ID with data bytes")
            return self._database(message).encode(message, data, fd, brs is not False)
        if isinstance(data, Mapping):
            raise Ba2Error(f"ID 0x{message:X}: signal values need the name of the message")
        data = bytes(data or b"")
        if extended is None:
            extended = message > 0x7FF
        if fd is None:
            fd = len(data) > 8 or bool(brs)
        return Frame(message, data, extended, fd, fd and brs is not False, remote)

    def send(self, message: str | int | Frame, data: bytes | Mapping | None = None, *,
             confirm: float | None = 1.0, **options) -> Frame:
        """Send one frame and wait until it was on the bus.

        send("EngineData", {"EngineSpeed": 3000})    with a database
        send(0x123, b"\\x11\\x22")                     options: extended, fd, brs, remote

        confirm: seconds to wait until another node has acknowledged it, else
        NotAcknowledged. None = don't wait. Returns the frame with the time at
        which it was sent.
        """
        frame = self.frame(message, data, **options)
        sent = self._hand_over(frame, confirm)
        return frame if confirm is None else self._confirmed(sent, confirm)

    def send_all(self, frames: Iterable[Frame], confirm: float = 1.0) -> list[Frame]:
        """Send frames made with frame(), as fast as possible and in this order."""
        out: list[Frame] = []
        open_: collections.deque[_Sent] = collections.deque()
        for frame in frames:
            if len(open_) == WINDOW:
                out.append(self._confirmed(open_.popleft(), confirm))
            open_.append(self._hand_over(frame, confirm))
        out += [self._confirmed(s, confirm) for s in open_]
        return out

    def request(self, message: str | int | Frame, data: bytes | Mapping | None,
                answer: str | int, signals: Mapping[str, float | str] | None = None,
                timeout: float = 1.0) -> Frame:
        """Send a frame and return the answer. Only a frame that came after the
        request on the bus counts. The time runs from there. Frames received
        before are dropped."""
        self._check_spec(answer, signals)
        frame = self.frame(message, data)
        sent = self._hand_over(frame, 1.0)
        self._confirmed(sent, 1.0)
        with self._changed:
            older = sent.position - (self._count - len(self._received))
            for _ in range(older):
                self._received.popleft()
        return self.wait_for(answer, signals, timeout)

    def _hand_over(self, frame: Frame, timeout: float | None) -> _Sent:
        if self.listen_only:
            raise Ba2Error(f"{self.name} was opened with listen_only=True, so it can't send")
        if frame.fd and not self.fd:
            raise Ba2Error(f"{self.name} was opened for classic CAN. Open it with data_bitrate= "
                           "to send CAN FD")
        sent = _Sent(frame)
        with self._send_lock:
            with self._changed:
                self._check()
                self._on_the_way.append(sent)
            try:
                self.bus.send(frame.to_message(), timeout=1.0 if timeout is None else timeout)
            except can.CanError as e:
                with self._changed:
                    if sent in self._on_the_way:
                        self._on_the_way.remove(sent)
                    waiting = len(self._on_the_way)
                if waiting:
                    raise NotAcknowledged(self._no_answer(
                        f"takes no more frames, {waiting} wait for an acknowledge")) from e
                raise Ba2Error(f"{self.name}: {frame} could not be sent: {e}") from e
        return sent

    def _confirmed(self, sent: _Sent, timeout: float) -> Frame:
        with self._changed:
            self._changed.wait_for(lambda: sent.time is not None or self._failure, timeout)
            if sent.time is None:
                self._check()
                raise NotAcknowledged(self._no_answer(
                    f"did not confirm {sent.frame} within {timeout:g} s"))
        f = sent.frame
        return Frame(f.id, f.data, f.extended, f.fd, f.brs, f.remote, sent.time, self.name,
                     f.database or self.database)

    def _no_answer(self, what: str) -> str:
        if self.state != "active":
            what += f" (the bus state is {self.state})"
        if self.last_bus_error:
            what += f", {self.bus_errors} bus errors, the last a {self.last_bus_error}"
        return (f"{self.name} {what}. Possible causes: no other node is on the bus or it has "
                "other bit rates, the wiring, or a BA2 firmware that can't send (before 2026-12-25). "
                "BA2 keeps trying until the channel is closed")

    # ---- receiving

    def receive(self, timeout: float = 1.0) -> Frame | None:
        """The next frame, or None if none comes in time. FramesLost if BA2 could not
        bring the frames before it; see open(allow_loss=)."""
        return self._next(time.monotonic() + timeout)

    def _next(self, end: float) -> Frame | None:
        """The next frame that came before this time."""
        with self._changed:
            self._changed.wait_for(lambda: self._received or self._failure,
                                   max(0.0, end - time.monotonic()))
            if self._received:
                if self._received[0][0] > end:
                    return None
                item = self._received.popleft()[1]
                if isinstance(item, FramesLost):
                    raise item
                return item
            self._check()
            return None

    def collect(self, seconds: float) -> list[Frame]:
        """All frames from now on, for this long. Older ones are dropped."""
        self.clear()
        end = time.monotonic() + seconds
        out = []
        while (frame := self._next(end)) is not None:
            out.append(frame)
        return out

    def clear(self) -> None:
        """Drop the frames received so far."""
        with self._changed:
            self._received.clear()

    def wait_for(self, message: str | int, signals: Mapping[str, float | str] | None = None,
                 timeout: float = 1.0) -> Frame:
        """The next frame with this name or ID and these signal values, else
        NotReceived with what came instead. It starts with the frames that wait
        already; clear() drops them. Other frames on the way are dropped."""
        matches = self._check_spec(message, signals)
        signals = signals or {}
        end = time.monotonic() + timeout
        seen: collections.Counter[str] = collections.Counter()
        near = ""
        while (frame := self._next(end)) is not None:
            if matches(frame):
                wrong = self.database.differences(frame, signals) if signals else []
                if not wrong:
                    return frame
                near = f"the last {message if isinstance(message, str) else f'0x{message:X}'} " \
                       f"had {'; '.join(wrong)}"
            seen[frame.name or f"{frame.id:X}"] += 1
        what = message if isinstance(message, str) else f"0x{message:X}"
        if signals:
            what += " with " + ", ".join(f"{k} = {v}" for k, v in signals.items())
        others = ", ".join(f"{n} ({c}x)" for n, c in seen.most_common(8)) or "nothing"
        raise NotReceived(f"{self.name}: no {what} within {timeout:g} s"
                          + (f"; {near}" if near else "") + f"; received: {others}")

    def load(self, seconds: float = 1.0) -> float:
        """Measures the bus load for this long: 0.0 = quiet, 1.0 = no pause between the
        frames. From the exact length of each frame on the bus, those of BA2 included.
        Frames that were destroyed by a bus error do not count."""
        with self._changed:
            self._check()
            self._measured = measured = []
            start = time.monotonic()
            # With exact times it also waits for the last frames, which come late.
            self._changed.wait_for(lambda: self._failure or self._closing,
                                   seconds + (LATE if self.exact_times else 0))
            elapsed = time.monotonic() - start
            self._measured = None
            self._check()
        if self.exact_times and measured:
            # When they were on the bus counts, not when the PC got them. The fastest
            # frame tells how BA2's clock and the one of the PC belong together.
            start -= min(came - f.timestamp for came, f in measured)
            measured = [(came, f) for came, f in measured if 0 <= f.timestamp - start < seconds]
            elapsed = seconds
        return sum(duration(f, self.bitrate, self.data_bitrate) for _, f in measured) / elapsed

    def _check_spec(self, message: str | int, signals) -> Callable[[Frame], bool]:
        if isinstance(message, str):
            db = self._database(message)
            db.check_names(message, signals or ())
            m = db.message(message)
            return lambda f: f.id == m.frame_id and f.extended == m.is_extended_frame
        if signals:
            raise Ba2Error(f"ID 0x{message:X}: signal values need the name of the message")
        return lambda f: f.id == message

    def _database(self, name: str) -> Database:
        if self.database is None:
            raise Ba2Error(f"{name}: names need a DBC or ARXML file, open the channel with "
                           "database=")
        return self.database

    def _check(self) -> None:
        if self._closing:
            raise Ba2Error(f"{self.name} is closed")
        if self._failure:
            raise Ba2Error(self._failure)

    # ---- reader thread

    def _read(self) -> None:
        take_lost = getattr(self.bus, "take_lost", lambda: 0)      # only linux.py has it
        while not self._closing:
            try:
                m = self.bus.recv(0.1)
                now = time.monotonic()
                if m is None:
                    continue
                if (lost := take_lost()):
                    with self._changed:
                        self._lose(lost, f"the PC was too busy and lost {lost} frames here. A "
                                   "larger buffer helps: sudo sysctl net.core.rmem_max=8388608", now)
                if m.is_error_frame:
                    self._bus_error(BusError.decode(m.arbitration_id, m.data, m.timestamp), now)
                    continue
                frame = Frame.from_message(m, self.name, self.database)
            except Exception as e:       # whatever it is, the test must hear of it
                self._fail(f"lost the connection to {self.name}: {e}")
                return
            with self._changed:
                if self._measured is not None:
                    self._measured.append((now, frame))
                if not m.is_rx and self._on_the_way and self._on_the_way[0].frame == frame:
                    sent = self._on_the_way.popleft()
                    sent.time, sent.position = m.timestamp, self._count
                else:
                    self._received.append((now, frame))
                    self._count += 1
                full = len(self._received) >= MAX_WAITING
                self._changed.notify_all()
            if full:
                self._fail(f"{self.name}: {MAX_WAITING} frames wait and nobody reads them. Call "
                           "receive() or clear() more often")
                return

    def _bus_error(self, error: BusError, now: float) -> None:
        with self._changed:
            if error.state and error.state != self.state:
                self.state = error.state
                self.states[error.state] += 1
            if error.text:
                self.bus_errors += 1
                self.last_bus_error = error.text
            if error.lost:
                self._lose(error.lost, f"BA2 lost {error.lost} or more frames here. The error "
                           "log tells where (ba2 errors)", now)
            self._changed.notify_all()
        if error.stopped:
            self._fail(f"{self.name}: {STOPPED}")

    def _lose(self, count: int, text: str, now: float) -> None:
        self.lost += count
        if not self.allow_loss:
            self._received.append((now, FramesLost(f"{self.name}: {text}", count)))
            self._count += 1

    def _fail(self, text: str) -> None:
        with self._changed:
            self._failure = self._failure or text      # the first one is the cause
            self._changed.notify_all()
