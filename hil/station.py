#!/usr/bin/env python3
"""The test of a BA2 station, the same on Windows and Linux (F14).

  station.py [--out hil-out] [--suite smoke] [--frames 500] [--interface usb]
             [--port <generator port>] [--serial <BA2>]

It tests the firmware that is on the board, without the J-Link:

  devices   BA2 is found, and which firmware it has
  send      `ba2 check`: J4 to J5, back and both at once, every frame compared
  signals   python/examples: signals by name, with a DBC and with an ARXML
  playback  playback_check.py: BLF files played from BA2's RAM, every start time
  receive   can_suite.py: the frames of the CAN generator on J4 and J5

After each part it asks BA2 for its error log. A part fails when BA2 lost frames,
restarted or noted any other error meanwhile, even if all frames were right.

J4, J5 and the CAN generator are on one bus. The generator gets the bit rates of
each check and stays quiet, except in the last part. Without it on the bus:
--no-generator, then the last part is left out.

Needs the package in python/ and, on Windows, pyserial (Jenkinsfile.station
installs both). Exit 0 = pass, 1 = fail, 2 = setup problem.
"""
import argparse
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from can_suite import Generator, SetupError  # noqa: E402
from can_plan import RATES  # noqa: E402
from find_rig import find_cangen  # noqa: E402

EXAMPLES_RATE = (1_000_000, 2_000_000)     # python/examples/test_engine.py


def run(args, log_path, env):
    """Exit code. The output goes to the screen and to a file."""
    with open(log_path, "w", encoding="utf-8") as log:
        p = subprocess.Popen([sys.executable, *args], stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, env=env, encoding="utf-8",
                             errors="replace")
        for line in p.stdout:
            print(line, end="", flush=True)
            log.write(line)
        return p.wait()


def generator_rate(bitrate, data_bitrate):
    """(1000000, 2000000) -> 'can fd 1m 2m'"""
    names = {rate: name for name, rate in RATES.items()}
    if data_bitrate is None:
        return f"can classic {names[bitrate]}"
    return f"can fd {names[bitrate]} {names[data_bitrate]}"


def quiet_generator(port, log_path, bitrate, data_bitrate):
    """With other bit rates than the bus it would destroy the frames."""
    gen = Generator(port, log_path)
    try:
        gen.command("stop")
        gen.command(generator_rate(bitrate, data_bitrate))    # starts its traffic
        gen.command("stop")
        gen.command("count 1")      # answers when its queue is empty
    finally:
        gen.close()


class Watch:
    """What BA2 says about itself. Old firmware can't, then this is left out."""

    def __init__(self):
        import ba2
        self.ba2, self.number, self.why_not = ba2, 0, ""
        try:
            print(f"BA2: {ba2.version()}", flush=True)
            self.boots = ba2.status().boots
            self.number = max((e.number for e in ba2.errors()), default=0)
        except ba2.Ba2Error as e:
            self.why_not = str(e)
            print(f"NOTE: BA2's own error log is not checked: {e}", flush=True)

    def news(self):
        """New lines of the error log, and a restart."""
        if self.why_not:
            return []
        try:
            boots = self.ba2.status().boots
            log = self.ba2.errors()
        except self.ba2.Ba2Error as e:
            return [f"BA2 does not answer any more: {e}"]
        out = [str(e) for e in log if e.number > self.number]
        if boots < self.boots:
            out.append("BA2 was without power")
        elif boots > self.boots:
            out.append(f"BA2 restarted {boots - self.boots} times")
        self.boots, self.number = boots, max((e.number for e in log), default=0)
        return out


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", default="hil-out", help="folder for the results")
    ap.add_argument("--suite", default="smoke", help="of hil/suites (default: smoke)")
    ap.add_argument("--no-generator", action="store_true", help="it is not on the bus")
    ap.add_argument("--frames", type=int, default=500, help="per run and channel")
    ap.add_argument("--interface", choices=("socketcan", "usb"),
                    default="usb" if sys.platform == "win32" else "socketcan",
                    help="the way to BA2 (default here: %(default)s)")
    ap.add_argument("--port", help="generator serial port (default: find it)")
    a = ap.parse_args()

    try:
        import pytest  # noqa: F401
        from ba2.check import BIT_RATES
    except ImportError as e:
        print(f"ERROR: {e}. Install: pip install ./python pytest pyserial")
        return 2
    os.makedirs(a.out, exist_ok=True)
    env = {**os.environ, "BA2_INTERFACE": a.interface, "PYTHONUTF8": "1"}
    results = []
    noted = []
    watch = None

    def part(name, args, log):
        print(f"----- {name} -----", flush=True)
        start = time.monotonic()
        rc = run(args, os.path.join(a.out, log), env)
        news = watch.news() if watch else []
        for line in news:
            print(f"BA2 noted: {line}", flush=True)
        noted.extend(f"{name}: {line}" for line in news)
        rc = rc or bool(news)
        results.append((name, rc, time.monotonic() - start))
        return rc

    def summary(error=""):
        lines = [f"{'PASS' if rc == 0 else 'FAIL'} {name} ({seconds:.0f} s)"
                 for name, rc, seconds in results]
        lines += [f"     BA2 noted in {line}" for line in noted]
        if watch and watch.why_not:
            lines.append("NOTE: BA2's own error log was not checked, see above")
        if error:
            lines.append(f"ERROR: {error}")
        ok = not error and all(rc == 0 for _, rc, _ in results)
        lines.append("STATION RESULT: " + ("PASS" if ok else "FAIL"))
        print("----- result -----", *lines, sep="\n", flush=True)
        with open(os.path.join(a.out, "station.txt"), "w", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n")
        return 0 if ok else 2 if error else 1

    try:
        port = None if a.no_generator else a.port or find_cangen()
        if not port and not a.no_generator:
            return summary("CAN generator not found")
        if part("BA2 is found", ["-m", "ba2", "devices"], "devices.txt"):
            return summary("without BA2 there is nothing to test")
        watch = Watch()
        for bitrate, data_bitrate in BIT_RATES:
            only = str(bitrate) + (f"/{data_bitrate}" if data_bitrate else "")
            log = f"send-{only.replace('/', '-')}"
            if port:
                quiet_generator(port, os.path.join(a.out, f"{log}-generator.log"),
                                bitrate, data_bitrate)
            part(f"send at {only}", ["-m", "ba2", "check", "--only", only, "--frames",
                                     str(a.frames)], f"{log}.txt")
            part(f"playback at {only}", [os.path.join(HERE, "playback_check.py"), "--only", only],
                 f"playback-{only.replace('/', '-')}.txt")
        if port:
            quiet_generator(port, os.path.join(a.out, "signals-generator.log"),
                            *EXAMPLES_RATE)
        part("signals by name",
             ["-m", "pytest", "-v", "-p", "no:cacheprovider", os.path.join(HERE, "..", "python",
                                                                           "examples"),
              f"--junitxml={os.path.join(a.out, 'signals.xml')}"], "signals.txt")
        if port:
            part(f"receive, suite {a.suite}",
                 [os.path.join(HERE, "can_suite.py"), a.suite, "--interface", a.interface,
                  "--port", port, "--out", os.path.join(a.out, "can-suite.txt"),
                  "--generator-log", os.path.join(a.out, "can-suite-generator.log")],
                 "receive.txt")
    except (SetupError, OSError) as e:
        return summary(e)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
