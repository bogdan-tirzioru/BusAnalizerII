"""Sends between J4 and J5 of one BA2 and compares every frame."""
from __future__ import annotations

import random
import time
from collections import Counter
from collections.abc import Iterator
from concurrent.futures import ThreadPoolExecutor
from dataclasses import asdict, dataclass, field

from .channel import Channel
from .devices import open
from .errors import FramesLost, NotAcknowledged
from .frame import FD_LENGTHS, Frame

# The order in which sending is brought up (docs/FEATURE_LIST.md, step 1).
BIT_RATES = ((1_000_000, None), (1_000_000, 2_000_000), (500_000, None), (1_000_000, 5_000_000))

TOO_MANY = 100      # frames from another node, enough to see that there is one
# J4 and J5 see the same frame at the same moment and BA2 has one clock, which
# counts whole microseconds.
MAX_TIME_ERROR_US = 5


@dataclass
class Result:
    bitrate: int
    data_bitrate: int | None
    direction: str
    frames: int
    seconds: float
    problems: list[str] = field(default_factory=list)
    notes: list[str] = field(default_factory=list)      # not a failure
    # Largest difference between the times of J4 and J5, None = not measured by BA2
    time_error_us: float | None = None

    @property
    def ok(self) -> bool:
        return not self.problems

    def as_dict(self) -> dict:
        return {"ok": self.ok, **asdict(self)}

    def __str__(self) -> str:
        rate = f"classic {self.bitrate // 1000}k" if self.data_bitrate is None else \
            f"FD {self.bitrate // 1000}k/{self.data_bitrate // 1000}k"
        text = f"{'PASS' if self.ok else 'FAIL'} {rate}, {self.direction}: {self.frames} frames " \
               f"in {self.seconds:.1f} s"
        if self.time_error_us is not None:
            text += f", times of J4 and J5 within {self.time_error_us:.1f} us"
        return "\n".join([text, *(f"     {p}" for p in self.problems),
                          *(f"     note: {n}" for n in self.notes)])


def make_frames(sender: str, count: int, fd: bool) -> list[Frame]:
    """All kinds of frames, always the same ones for a sender. J4 has even IDs and
    J5 odd ones: two nodes that send the same ID at once destroy each other's frames."""
    rng = random.Random(sender)
    out = []
    for n in range(count):
        extended = rng.random() < 0.5
        can_id = rng.randrange(0x20000000 if extended else 0x800) & ~1 | (sender == "J5")
        if n % 16 == 15:
            out.append(Frame(can_id, extended=extended, remote=True))
            continue
        is_fd = fd and rng.random() < 0.75
        length = rng.choice(FD_LENGTHS if is_fd else FD_LENGTHS[:9])
        data = (n.to_bytes(4, "little") + rng.randbytes(60))[:length]
        out.append(Frame(can_id, data, extended, is_fd, is_fd and rng.random() < 0.7))
    return out


def compare(what: str, sent: list[Frame], received: list[Frame]) -> list[str]:
    """What is wrong with the received frames, none = every one came once and in order."""
    if sent == received:
        return []
    missing = Counter(sent) - Counter(received)
    extra = Counter(received) - Counter(sent)
    out = []
    if missing:
        out.append(f"{what}: {missing.total()} of {len(sent)} frames missing, first "
                   f"{next(f for f in sent if f in missing)}")
    if extra:
        out.append(f"{what}: {extra.total()} frames wrong, doubled or from another node, first "
                   f"{next(f for f in received if f in extra)}")
    return out or [f"{what}: wrong order"]


def _receive(channel: Channel, count: int) -> list[Frame]:
    out = []
    # The last one ends the wait early. Anything after it is too much; a node that
    # never stops sending must not keep the check waiting.
    while len(out) < count + TOO_MANY:
        try:
            frame = channel.receive(1.0 if len(out) < count else 0.1)
        except FramesLost:           # _run() tells it
            continue
        if frame is None:
            break
        out.append(frame)
    return out


def _run(channels: dict[str, Channel], senders: tuple[str, ...], count: int, fd: bool
         ) -> tuple[float, list[str], list[str], float | None]:
    frames = {name: make_frames(name, count, fd) for name in senders}
    problems = []
    notes = []
    lost = {name: c.lost for name, c in channels.items()}
    bus_errors = {name: c.bus_errors for name, c in channels.items()}
    states = {name: c.states.copy() for name, c in channels.items()}
    sent: dict[str, list[Frame]] = {}
    errors = []
    for c in channels.values():
        c.clear()
    start = time.monotonic()
    with ThreadPoolExecutor(len(senders)) as pool:
        jobs = {s: pool.submit(channels[s].send_all, frames[s]) for s in senders}
        for name, job in jobs.items():
            try:
                sent[name] = job.result()
            except NotAcknowledged as e:
                problems.append(str(e))
    seconds = time.monotonic() - start
    for name, channel in channels.items():
        other = next(n for n in channels if n != name)
        expected = frames.get(other, [])
        received = _receive(channel, len(expected))
        wrong = compare(f"{name} from {other}", expected, received)
        problems += wrong
        if other in sent and not wrong and all(c.exact_times for c in channels.values()):
            errors += [abs(a.timestamp - b.timestamp) * 1e6
                       for a, b in zip(sent[other], received, strict=True)]
        if channel.lost > lost[name]:
            problems.append(f"{name}: BA2 lost {channel.lost - lost[name]} frames")
        for state in ("passive", "bus-off"):
            if channel.states[state] > states[name][state]:
                problems.append(f"{name}: got into the bus state {state}, last bus error: "
                                f"{channel.last_bus_error or 'unknown'}")
        if channel.bus_errors > bus_errors[name]:       # the frames were repeated
            notes.append(f"{name}: {channel.bus_errors - bus_errors[name]} bus errors, the last "
                         f"a {channel.last_bus_error}")
    error = round(max(errors), 1) if errors else None
    if error is not None and error > MAX_TIME_ERROR_US:
        problems.append(f"J4 and J5 give the same frame times that differ by {error} us")
    return seconds, problems, notes, error


def check(frames: int = 500, bit_rates=BIT_RATES, **options) -> Iterator[Result]:
    """J4 to J5, J5 to J4 and both at once, at each pair of bit rates. J4 and J5
    must be on one bus and no other node may send. options: see ba2.open()."""
    for bitrate, data_bitrate in bit_rates:
        settings = {"bitrate": bitrate, "data_bitrate": data_bitrate, **options}
        with open("J4", **settings) as j4, open("J5", **settings) as j5:
            for direction, senders in (("J4 to J5", ("J4",)), ("J5 to J4", ("J5",)),
                                       ("both at once", ("J4", "J5"))):
                seconds, problems, notes, time_error = _run({"J4": j4, "J5": j5}, senders, frames,
                                                     data_bitrate is not None)
                yield Result(bitrate, data_bitrate, direction, frames * len(senders),
                             round(seconds, 3), problems, notes, time_error)
