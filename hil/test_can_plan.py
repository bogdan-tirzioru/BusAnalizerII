#!/usr/bin/env python3
"""PC test of can_plan.py and can_suite.py (no rig needed).

  python3 hil/test_can_plan.py [<test_traffic binary>]

With the C test program of generator_CAN (BusAnalizer repository,
generator_CAN/tests/test_traffic.c) it also checks that the firmware and
can_plan.py build the same frames.
"""
import functools
import glob
import os
import pty
import struct
import subprocess
import sys
import tempfile
import threading
import time
import tty

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import can_suite  # noqa: E402
from can_plan import Plan  # noqa: E402


def make_plan(commands):
    plan = Plan()
    for c in commands:
        plan.command(c)
    return plan


def raw(frame):
    can_id = frame.id | (0x80000000 if frame.ext else 0)
    if frame.kind == "remote":
        can_id |= 0x40000000
    size, flags = (8, 0) if frame.kind in ("classic", "remote") else (
        64, 4 | (2 if frame.esi else 0) | (frame.kind == "brs"))
    return struct.pack("=IBB2x", can_id, len(frame.data), flags) + frame.data.ljust(size, b"\0")


def firmware_row(f):
    data = f"R{len(f.data)}" if f.kind == "remote" else f.data.hex().upper()
    return (f"{f.id:X} {int(f.ext)} {int(f.kind in ('fd', 'brs'))} "
            f"{int(f.kind == 'brs')} {data}{' E' if f.esi else ''}")


def test_against_firmware(binary):
    for commands in (["can fd 1m 5m"],
                     ["can fd 1m 5m", "len all", "frame mix", "id 000 7ff"],
                     ["can fd 1m 5m", "len 5 48", "data random", "id ext 5 9"],
                     ["can fd 1m 5m", "frame remote", "id 100 1ff"],
                     ["can classic 1m", "len all", "frame mix", "id ext 0 9"],
                     ["can fd 1m 5m", "len all", "frame mix", "esi mix", "id mix 0 3 1ffffff0"],
                     ["can fd 1m 5m", "esi on", "id mix 100"],
                     ["can classic 1m", "len all", "frame mix", "id mix 7f0 7ff"],
                     ["can classic 1m", "len all", "data aa", "id 1ffffff0 1fffffff"]):
        plan = make_plan(commands)
        args = ["classic"] if not plan.fd else []
        text = subprocess.run([binary, "frames", "5000", *args, *commands[1:]],
                              check=True, capture_output=True, text=True).stdout
        rows = text.splitlines()
        assert len(rows) == 5000
        for n, row in enumerate(rows):
            want = firmware_row(plan.frame(n))
            assert row.strip() == want.strip(), (commands, n, row, want)
    print("firmware and can_plan.py build the same frames")


def test_suites_against_firmware(binary):
    """What every suite sends, first 300 frames, firmware against can_plan.py."""
    n = 0
    for path in glob.glob(f"{HERE}/suites/*.suite"):
        for s in can_suite.load_suite(path):
            args = ["classic"] if not s.plan.fd else []
            what = [c for c in s.commands[1:] if c.split()[0] in ("id", "len", "frame", "data", "esi")]
            text = subprocess.run([binary, "frames", "300", *args, *what],
                                  check=True, capture_output=True, text=True).stdout
            for i, row in enumerate(text.splitlines()):
                want = firmware_row(s.plan.frame(i))
                assert row.strip() == want.strip(), (path, s.name, i, row, want)
            n += 1
    print(f"firmware agrees on the frames of all {n} scenarios")


def test_result():
    plan = make_plan(["can fd 1m 5m", "len all", "frame mix", "count 2000"])
    frames = [(n * 0.001, raw(plan.frame(n))) for n in range(2000)]
    assert can_suite.Result(plan, frames).ok

    lost = {0, 700, 701, 702, 1999}
    r = can_suite.Result(plan, [f for n, f in enumerate(frames) if n not in lost])
    assert not r.ok and r.missing == len(lost) and not r.wrong and not r.repeated

    plan = make_plan(["can fd 1m 5m", "count 100"])
    frames = [(n * 0.001, raw(plan.frame(n))) for n in range(100)]
    damaged = bytearray(frames[50][1])
    damaged[40] ^= 1
    r = can_suite.Result(plan, frames[:50] + [(0.05, bytes(damaged))] + frames[51:])
    assert (r.missing, r.wrong, r.repeated) == (1, 1, 0)
    r = can_suite.Result(plan, frames[:60] + frames[59:])
    assert (r.missing, r.wrong, r.repeated) == (0, 0, 1)

    for commands in (["len all", "id 100 13f"], ["len all", "frame mix"]):
        plan = make_plan(["can classic 1m", "frame remote", *commands, "count 1000"])
        frames = [(n * 0.001, raw(plan.frame(n))) for n in range(1000)]
        assert can_suite.Result(plan, frames).ok
        lost = {0, 13, 500, 501, 999}
        r = can_suite.Result(plan, [f for n, f in enumerate(frames) if n not in lost])
        assert set(range(1000)) - set(r.received) == lost and not r.wrong
    print("lost, damaged and repeated frames are counted")


def test_errors_on_purpose():
    plan = make_plan(["can fd 1m 5m", "disturb 10 5", "count 100"])
    assert plan.disturbed() == 5
    assert make_plan(["can fd 1m 5m", "disturb 10", "count 100"]).disturbed() == 10
    assert make_plan(["can fd 1m 5m", "disturb 10", "disturb shift 200",
                      "count 100"]).disturbed() == 10

    # A mark the generator set by itself is fine, a planned one must be there.
    frames = [(0.0, raw(plan.frame(n)._replace(esi=n > 50))) for n in range(100)]
    r = can_suite.Result(plan, frames)
    assert r.ok and r.passive == 49
    plan = make_plan(["can fd 1m 5m", "esi mix", "count 100"])
    frames = [(0.0, raw(plan.frame(n))) for n in range(100)]
    r = can_suite.Result(plan, frames)
    assert r.ok and not r.passive
    frames[1] = (0.0, raw(plan.frame(1)._replace(esi=False)))
    assert not can_suite.Result(plan, frames).ok
    print("bus errors on purpose and error passive marks are judged correctly")


def test_known_fault():
    """Only losses after a quiet bus count as the known fault."""
    judge = functools.partial(can_suite.judge, known={
        "quiet_ms": 10.0, "text": "frames fail after a quiet bus"})

    def verdict(commands, lost, step, channel=0, other=True, damage=None):
        plan = make_plan(commands)
        n = plan.count
        good = [(i * step, raw(plan.frame(i))) for i in range(n)]
        bad = [f for i, f in enumerate(good) if i not in lost]
        if damage is not None:
            b = bytearray(bad[damage][1])
            b[30] ^= 1
            bad[damage] = (bad[damage][0], bytes(b))
        results = {channel: can_suite.Result(plan, bad)}
        if other:
            results[1 - channel] = can_suite.Result(plan, good)
        return judge("", results, {0: 0, 1: 0})

    quiet = ["can fd 1m 5m", "gap 20ms", "count 100"]
    busy = ["can fd 1m 5m", "rate 1000", "count 100"]
    assert verdict(quiet, set(), 0.02) == "PASS"
    assert verdict(quiet, {0, 7, 8, 99}, 0.02) == "KNOWN"
    assert verdict(quiet, {7}, 0.02, other=False) == "KNOWN"   # planned pause
    assert verdict(quiet, {7}, 0.02, channel=1) == "KNOWN"     # J5 has it too
    assert verdict(quiet, {7}, 0.02, damage=50) == "FAIL"
    assert verdict(busy, {0}, 0.001) == "KNOWN"                # quiet before the start
    assert verdict(busy, {7}, 0.001) == "FAIL"
    assert verdict(busy, {7}, 0.001, other=False) == "FAIL"
    burst = ["can fd 1m 5m", "burst 5 30ms", "count 100"]
    assert verdict(burst, {5, 10}, 0.03, other=False) == "KNOWN"
    assert verdict(burst, {5, 6, 7}, 0.03, other=False) == "KNOWN"
    assert verdict(burst, {5, 12}, 0.03, other=False) == "FAIL"

    # A channel that gets nothing is unplugged or dead.
    assert verdict(quiet, set(range(100)), 0.02) == "FAIL"

    plan = make_plan(quiet)
    results = {0: can_suite.Result(plan, []), 1: can_suite.Result(plan, [])}
    assert judge("", results, {0: 5, 1: 0}) == "FAIL"
    assert judge("", {0: results[0]}, {0: 5}) == "FAIL"  # Linux dropped
    assert judge("GENDONE", {0: results[0]}, {0: 0}) == "FAIL"

    # No fault on record, as it is now.
    lost = {c: can_suite.Result(plan, [(i * 0.02, raw(plan.frame(i)))
                                       for i in range(plan.count) if i != 7]) for c in (0, 1)}
    assert judge("", lost, {0: 0, 1: 0}) == "KNOWN"
    assert can_suite.judge("", lost, {0: 0, 1: 0}) == "FAIL"

    # Random pauses: frame 7 was lost on both channels, frame 20 on one.
    for step, want in ((0.02, "KNOWN"), (0.002, "FAIL")):
        plan = make_plan(["can fd 1m 5m", "gap 1ms 40ms", "count 50"])
        frames = [(i * step, raw(plan.frame(i))) for i in range(50)]
        results = {c: can_suite.Result(plan, [f for i, f in enumerate(frames) if i not in lost])
                   for c, lost in ((0, {7, 20}), (1, {7, 19}))}
        assert judge("", results, {0: 0, 1: 0}) == want

    # Bus errors seen by the generator, although every frame arrived.
    def bus_verdict(commands, *lines, lost=()):
        plan = make_plan(commands)
        frames = [(i * 0.05, raw(plan.frame(i))) for i in range(plan.count)]
        results = {0: can_suite.Result(plan, frames),
                   1: can_suite.Result(plan, [f for i, f in enumerate(frames) if i not in lost])}
        bus = can_suite.BusErrors()
        for text in lines:
            bus.add(text)
        return judge("", results, {0: 0, 1: 0}, bus=bus)

    start = "TXQ=9 RX=9 ADDERR=0 free=0 rxFill=0 | C1 TEC=8 REC=0 EP=0 BO=0 LEC=7 | C2 TEC=99"
    much = start.replace("TEC=8", "TEC=141")
    off = "BUSOFF count=5 FDCAN1=1 FDCAN2=0, restarting"
    slow = ["can fd 1m 5m", "gap 50ms", "count 50"]
    assert bus_verdict(slow, start) == "PASS"
    assert bus_verdict(slow, start, much) == "KNOWN"
    assert bus_verdict(slow, off, lost={7}) == "KNOWN"
    assert bus_verdict(busy, much) == "FAIL"
    assert bus_verdict(busy, off) == "FAIL"
    print("the known fault after a quiet bus is told apart from other failures")


def test_directives():
    with tempfile.TemporaryDirectory() as folder:
        path = f"{folder}/a.suite"

        def load(text):
            with open(path, "w", encoding="utf-8") as f:
                f.write(text)
            return can_suite.load_suite(path)

        s, = load("[x]\ncan fd 1m 5m\ncount 5\n@listen j5 can classic 500k\n@expect j5 none\n")
        assert s.silent == {1} and list(s.listen) == [1]
        assert can_suite.bus_settings(s.listen[1])[3] == "500000"
        assert can_suite.ranges([0, 5, 6, 7, 9]) == "0, 5-7, 9"
        got = [(0.0, raw(s.plan.frame(0)))]
        assert can_suite.Result(s.plan, [], True).ok
        assert not can_suite.Result(s.plan, got, True).ok
        assert len(load("@include smoke\n@include limits\n")) > 10
        for wrong in ("[x]\ncan fd 1m 5m\ncount 5\n@expect j6 none\n",
                      "[x]\ncan fd 1m 5m\ncount 5\n@listen both gap 5ms\n",
                      f"@include {path}\n", "@include smoke\ncount 5\n"):
            try:
                load(wrong)
            except ValueError:
                continue
            raise AssertionError(wrong)
    print("suite directives work and mistakes are refused")


def test_suites():
    files = sorted(glob.glob(f"{HERE}/suites/*.suite"))
    assert files
    for path in files:
        suite = can_suite.load_suite(path)
        names = [s.name for s in suite]
        assert len(names) == len(set(names)), path
        assert all(len(c) < 48 for s in suite for c in s.commands), path
    print(f"{len(files)} suites load")


class FakeRig:
    """Generator console on a pty and BA2 channels that receive its frames.
    J4 loses every frame that follows a pause of more than 12 ms."""

    def __init__(self):
        self.master, slave = pty.openpty()
        tty.setraw(slave)
        self.port = os.ttyname(slave)
        self.plan = Plan()
        self.disturbed = 0
        self.receivers = []
        threading.Thread(target=self.console, daemon=True).start()

    def say(self, text):
        os.write(self.master, text.encode() + b"\r\n")

    def console(self):
        pending = b""
        while True:
            pending += os.read(self.master, 256)
            *done, pending = pending.split(b"\r")
            for line in (d.decode() for d in done if d):
                if line == "start":
                    self.say("TRAFFIC state=RUNNING")
                    self.run()
                elif line == "stop":
                    self.say("TRAFFIC state=STOPPED")
                else:
                    self.plan.command(line)
                    self.say("GENCHK first=0")   # periodic output in between
                    self.say("CAN STATUS mode" if line.startswith("can") else "TRAFFIC state=RUNNING")

    def run(self):
        n = self.plan.count
        gap = self.plan.pace[2] if self.plan.pace[0] == "burst" else 0.0
        for r in self.receivers:
            for i in range(n):
                if r.channel == 0 and gap > 0.012 and i:
                    continue
                r.raw.append((i * gap, raw(self.plan.frame(i))))
        time.sleep(0.05)
        self.say(f"GENDONE sent={n} rx={n} seqErr=0 idErr=0 disturbed={self.disturbed}")


def test_run():
    rig = FakeRig()

    class FakeReceiver:
        def __init__(self, ifname, channel):
            self.ifname, self.channel, self.raw = ifname, channel, []
            self.pipe = os.pipe()
            self.sock = self
            rig.receivers = [r for r in rig.receivers if r.channel != channel] + [self]

        def fileno(self):
            return self.pipe[0]

        def read(self):
            pass

        def new_drops(self):
            return 0

        def close(self):
            os.close(self.pipe[0])
            os.close(self.pipe[1])

    can_suite.Receiver = FakeReceiver
    can_suite.ip_link = lambda *a: None
    gen = can_suite.Generator(rig.port, None)
    ifaces = [("can0", 0), ("can1", 1)]
    for gap, j4_ok in (("5ms", True), ("20ms", False)):
        s = can_suite.Scenario("t", "t")
        s.commands = ["can fd 1m 5m", f"gap {gap}", "count 50"]
        s.plan = make_plan(s.commands)
        verdict, results, _, _ = can_suite.run_scenario(s, gen, ifaces, [])
        assert verdict == "", verdict
        assert results[0].ok == j4_ok and results[1].ok
        assert j4_ok or results[0].missing == 49
    s = can_suite.Scenario("t", "t")
    s.commands = ["can fd 1m 5m", "disturb 10", "count 50"]
    s.plan = make_plan(s.commands)
    for rig.disturbed, good in ((5, True), (4, False)):
        verdict, _, _, _ = can_suite.run_scenario(s, gen, ifaces, [])
        assert (verdict == "") == good
    print("a scenario runs end to end against a simulated rig")


if __name__ == "__main__":
    test_result()
    test_errors_on_purpose()
    test_known_fault()
    test_directives()
    test_suites()
    test_run()
    if len(sys.argv) > 1:
        test_against_firmware(sys.argv[1])
        test_suites_against_firmware(sys.argv[1])
    print("all tests passed")
