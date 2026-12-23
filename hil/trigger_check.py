#!/usr/bin/env python3
"""Check BA2's trigger recording against the CAN generator (stdlib only, Linux).

  trigger_check.py [--port <generator port>] [--out result.txt]

For each case the generator runs at full load on J4 and J5 (FD 1M/5M), the
trigger is armed, fires, and the whole recording is read over USB while the
traffic goes on. The recording must hold every frame in order on both channels,
from before the trigger to the set time after it, with rising time stamps, and
the trigger must be the right frame or bus error.

Needs the udev rule hil/udev/99-busanalizer-usb.rules. Exit 0 = pass, 1 = fail,
2 = setup problem.
"""
import argparse
import os
import shlex
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, "..", "tools")]
import ba2_capture as ba2  # noqa: E402
from can_plan import Plan  # noqa: E402
from can_suite import Generator, SetupError, bus_settings, ip_link  # noqa: E402
from socketcan_check import find_ifaces  # noqa: E402

AFTER_MS = 1000
RUN_S = 4.0


def check(raw, status, want):
    """Returns a list of faults and a one-line summary."""
    faults = []
    records = list(ba2.decode(raw))
    trigger = records[status["index"]]
    want(trigger, status, faults)
    text = []
    for ch, name in ((0, "J4"), (1, "J5")):
        frames = [r for r in records if r.kind == 0 and r.channel == ch]
        counters = [int.from_bytes(r.data[:4], "little") for r in frames]
        gaps = sum(1 for a, b in zip(counters, counters[1:]) if b != a + 1)
        back = sum(1 for a, b in zip(frames, frames[1:]) if b.time_us <= a.time_us)
        before = sum(1 for r in frames if r.time_us < trigger.time_us)
        after = [r for r in frames if r.time_us > trigger.time_us]
        after_ms = (after[-1].time_us - trigger.time_us) / 1000 if after else 0
        text.append(f"{name} {before}+{len(after)} frames, {after_ms:.0f} ms after")
        if gaps:
            faults.append(f"{name}: {gaps} gaps in the frame counter")
        if back:
            faults.append(f"{name}: {back} time stamps not rising")
        if before < 5000:
            faults.append(f"{name}: only {before} frames before the trigger")
        if not AFTER_MS - 50 <= after_ms <= AFTER_MS + 100:
            faults.append(f"{name}: recorded {after_ms:.0f} ms after the trigger")
    return faults, "; ".join(text)


def want_id(can_id):
    def f(r, status, faults):
        if status["cause"] != 2 or r.kind != 0 or r.id != can_id:
            faults.append(f"trigger is not ID {can_id:X}: {ba2.event_text(r)}")
    return f


def want_event(cause, kind):
    def f(r, status, faults):
        if status["cause"] != cause or r.kind != kind:
            faults.append(f"wrong trigger: {ba2.event_text(r)}")
    return f


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port")
    ap.add_argument("--ip", default=os.environ.get("HIL_IP_CMD", "sudo -n ip"))
    ap.add_argument("--wait", type=float, default=20.0)
    ap.add_argument("--out")
    ap.add_argument("--generator-log")
    a = ap.parse_args()
    lines = []

    def log(text):
        print(text, flush=True)
        lines.append(text)

    def finish(rc):
        log("TRIGGER RESULT: " + ("PASS" if rc == 0 else "FAIL"))
        if a.out:
            with open(a.out, "w", encoding="utf-8") as f:
                f.write("\n".join(lines) + "\n")
        return rc

    cases = [
        ("bus error", ["disturb 20000 1"], dict(sources=1), None, want_event(1, 2)),
        ("one ID of 1024", ["id 100 4ff"], dict(sources=2, can_id=0x2A7, mask=0x7FF),
         None, want_id(0x2A7)),
        ("forced by the PC", [], dict(sources=0), "force", want_event(0, 3)),
    ]
    gen = None
    failed = 0
    try:
        end = time.monotonic() + a.wait
        while len(found := find_ifaces()) < 2 and time.monotonic() < end:
            time.sleep(0.5)
        if len(found) < 2:
            raise SetupError("BusAnalyzerII gs_usb interfaces not found")
        dev = ba2.Device()
        port = a.port
        if not port:
            r = subprocess.run([sys.executable, "-I", f"{HERE}/find_rig.py", "cangen"],
                               stdout=subprocess.PIPE, text=True)
            port = r.stdout.strip()
        gen = Generator(port, a.generator_log)
        ip = shlex.split(a.ip)

        for name, commands, trigger, action, want in cases:
            all_commands = ["can fd 1m 5m", "100", *commands]
            plan = Plan()
            for c in all_commands:
                plan.command(c)
            gen.command("stop")
            for ifname, _, _ in found:
                ip_link(ip, ifname, "down")
            dev.disarm()
            for c in all_commands:
                gen.command(c)
            gen.command("stop")   # a rate command starts the traffic
            gen.command("count 1000000")
            for ifname, _, _ in found:
                ip_link(ip, ifname, *bus_settings(plan))
                ip_link(ip, ifname, "up")
            time.sleep(0.2)
            if trigger["sources"] != 2:
                dev.arm(after_ms=AFTER_MS, **trigger)
            else:
                # Only recorded for now; the ID counts when it is armed later.
                dev.arm(sources=2, can_id=0x7FF, mask=0x7FF, after_ms=AFTER_MS)
            time.sleep(0.1)
            gen.command("start")
            time.sleep(RUN_S)
            if trigger["sources"] == 2:
                dev.arm(after_ms=AFTER_MS, **trigger)
            if action == "force":
                dev.force()
            status = dev.wait_done(10)
            start = time.monotonic()
            raw = dev.read(status["records"], gen.lines)
            seconds = time.monotonic() - start
            faults, text = check(raw, status, want)
            gen.command("stop")
            failed += 1 if faults else 0
            log(f"{'FAIL' if faults else 'PASS'} {name}: {text}; "
                f"{len(raw) / 1e6:.1f} MB read in {seconds:.1f} s")
            for f in faults:
                log(f"     {f}")
    except (SetupError, ba2.Ba2Error, OSError, ValueError) as e:
        log(f"ERROR: {e}")
        return finish(2)
    finally:
        if gen:
            gen.command("stop")
    for ifname, _, _ in found:
        ip_link(ip, ifname, "down")
    return finish(1 if failed else 0)


if __name__ == "__main__":
    sys.exit(main())
