#!/usr/bin/env python3
"""Check that BA2 plays a log file exactly (docs/BLF_PLAYBACK.md), on Windows and Linux.

  playback_check.py [--only 1M/2M] [--out hil-out] [--seconds 4]

J4 and J5 are on one bus. For each bus setting it writes two BLF files and plays them, so
that each channel receives what the other one plays:

  timing   frames of J4 and J5 in turn, with pauses, so none has to wait for the bus.
           Each must start at its microsecond, measured by the channel that receives it.
  full     as many frames as the bus can take, more than fit into BA2's RAM at the high bit
           rates, while J5 also sends frames of its own. Every frame must arrive once.
           In the middle of the refill the PC pauses for 0.3 s and has to catch up.

Both compare every frame. A CAN generator on the bus must have the same bit rates and be
quiet; station.py does that. Needs the package in python/. Exit 0 = pass, 1 = fail,
2 = setup problem.
"""
import argparse
import itertools
import os
import random
import statistics
import sys
import tempfile
import time

BUSES = ((1_000_000, None), (1_000_000, 2_000_000), (500_000, None), (1_000_000, 5_000_000))
CHANNELS = ("J4", "J5")
RAM = 51_600


def text(bus):
    return f"{bus[0] // 1000}k" + (f"/{bus[1] // 1000}k" if bus[1] else "")


def make(ba2, bus, seconds, full, seed):
    """[(start in us, channel, frame)]. J4 has the even IDs, J5 the odd ones."""
    from ba2.length import duration
    rng = random.Random(seed)
    out, now = [], 0
    for n in itertools.count():
        if now > seconds * 1e6:
            return out
        side = rng.randrange(2)
        extended = rng.random() < 0.5
        can_id = rng.randrange(0x200, 0x1FFFFFFF if extended else 0x7FF) & ~1 | side
        fd = bus[1] is not None and rng.random() < 0.8
        size = rng.choice(ba2.frame.FD_LENGTHS if fd else range(9))
        if full and fd:
            size = min(size, 16)            # many short ones
        remote = not fd and n % 32 == 31
        data = b"" if remote else (n.to_bytes(4, "little") + rng.randbytes(60))[:size]
        frame = ba2.Frame(can_id, data, extended, fd, fd and rng.random() < 0.9, remote)
        out.append((now, CHANNELS[side], frame))
        length = duration(frame, *bus) * 1e6
        now += round(length + (3 if full else rng.randrange(20, 400)) + 1e6 / bus[0])


def write(path, plan):
    import can
    begin = time.time()
    with can.Logger(path) as log:
        for start, channel, frame in plan:
            m = frame.to_message()
            m.timestamp, m.channel = begin + start / 1e6, CHANNELS.index(channel)
            log.on_message_received(m)


def received(channel, count, seconds):
    out = []
    while len(out) < count and (frame := channel.receive(seconds)):
        out.append(frame)
    return out


def pause_refill(playback, after=100, seconds=0.3):
    """The program on the PC gets no time for a moment, as on any busy PC."""
    write_, count = playback._board.play_write, itertools.count()

    def slow(data):
        if next(count) == after:
            time.sleep(seconds)
        write_(data)

    playback._board.play_write = slow


def play(ba2, bus, seconds, full, seed, folder):
    """(problems, text)"""
    plan = make(ba2, bus, seconds * (1.5 if full else 1), full, seed)
    path = os.path.join(folder, "playback.blf")
    write(path, plan)
    problems, notes = [], []
    settings = {"bitrate": bus[0], "data_bitrate": bus[1]}
    with ba2.open("J4", **settings) as j4, ba2.open("J5", **settings) as j5:
        open_ = {"J4": j4, "J5": j5}
        begin = time.perf_counter()
        with ba2.Playback(path, {1: j4, 2: j5}, stamps="start") as playback:
            load = time.perf_counter() - begin
            for c in open_.values():
                c.clear()
            if full:
                pause_refill(playback)
            playback.start()
            own = []
            if full:                    # the test program sends as well
                for n in range(50):
                    own.append(ba2.Frame(0x101, n.to_bytes(2, "little")))
                    j5.send(own[-1], confirm=5.0)
                    time.sleep(0.002)
            result = playback.wait()
        # Each channel gets the played frames of both.
        got = {name: received(c, len(plan) + (len(own) if name == "J4" else 0), 0.5)
               for name, c in open_.items()}
        errors = sum(c.bus_errors for c in open_.values())

    # The bus starts a frame with the next bit, and BA2's clock counts microseconds.
    exact = 2 + round(1e6 / bus[0])
    times = []
    want = {name: [(s, f) for s, c, f in plan if c == name] for name in CHANNELS}
    for name, other in (("J4", "J5"), ("J5", "J4")):
        mine = [f for f in got[other] if f.id & 1 == CHANNELS.index(name) and f.id != 0x101]
        if len(mine) != len(want[name]):
            problems.append(f"{name}: {len(want[name])} frames played, {other} got {len(mine)}")
        for n, ((start, frame), f) in enumerate(zip(want[name], mine)):
            if f != frame:
                problems.append(f"{name}: frame {n} is {f}, not {frame}")
                break
            if not f.timestamp or not open_[other].exact_times or full:
                continue
            times.append((start, name, f.timestamp * 1e6 - start))
    if own and [f for f in got["J4"] if f.id == 0x101] != own:
        problems.append("frames of the program are missing or in the wrong order")
    worst = 0.0
    if times:
        middle = statistics.median(t for *_, t in times)
        late = [(start, name, t - middle) for start, name, t in times if abs(t - middle) > exact]
        worst = max(abs(t - middle) for *_, t in times)
        lines = [f"{name}: the frame at {start} us came {t:+.1f} us off" for start, name, t in
                 sorted(late)[:5]]
        # The first frame after silence can have a bus error on J4 (HW-019). It is repeated,
        # and the ones behind it wait. Nothing else is excused.
        if errors and late and max(start for start, *_ in late) < 1000:
            notes += [f"{x}, there were {errors} bus errors" for x in lines]
        elif late:
            problems += [f"{len(late)} frames not within {exact} us", *lines]
    if not full:
        for name, c in result.channels.items():
            if c.min_us < 0 or (c.max_us > exact and not errors):
                problems.append(f"{name}: started {c.min_us} to {c.max_us} us late")
            if c.request_max_us > 1:
                problems.append(f"{name}: BA2 requested a frame {c.request_max_us} us late")
    if full and len(plan) > RAM and not result.least_in_ram:
        problems.append("BA2's RAM ran empty")
    about = (f"{len(plan)} frames in {plan[-1][0] / 1e6:.2f} s, read and loaded in {load:.2f} s, "
             f"start command {result.start_delay_ms:.2f} ms")
    if not full:
        about += f", received within {worst:.1f} us"
    if errors:                      # the controller repeated the frames
        notes.append(f"{errors} bus errors")
    return problems, "\n".join([about, str(result), *(f"note: {n}" for n in notes)])


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--only", help="one bus setting, such as 1M/2M")
    ap.add_argument("--seconds", type=float, default=4.0, help="length of a file (default: 4)")
    ap.add_argument("--out", help="folder for the last BLF file (default: a temporary one)")
    a = ap.parse_args()
    try:
        import ba2
        from ba2.cli import rate
    except ImportError as e:
        print(f"ERROR: {e}. Install: pip install ./python")
        return 2
    buses = BUSES
    if a.only:
        nominal, _, data = a.only.partition("/")
        buses = ((rate(nominal), rate(data) if data else None),)
    failed = 0
    with tempfile.TemporaryDirectory() as folder:
        for bus in buses:
            for full in (False, True):
                name = f"{text(bus)} {'full bus' if full else 'timing'}"
                try:
                    problems, about = play(ba2, bus, a.seconds, full, 1, a.out or folder)
                except (ba2.NotAcknowledged, ba2.FramesLost, ba2.PlaybackEnded) as e:
                    problems, about = [str(e)], ""
                except ba2.Ba2Error as e:
                    print(f"FAIL {name}: {e}", flush=True)
                    failed += 1
                    continue
                print(f"{'FAIL' if problems else 'PASS'} {name}: {about}", flush=True)
                for p in problems:
                    print(f"  {p}", flush=True)
                failed += bool(problems)
    print(f"PLAYBACK RESULT: {f'FAIL, {failed} runs' if failed else 'PASS'}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
