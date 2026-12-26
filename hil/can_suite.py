#!/usr/bin/env python3
"""Run a list of CAN scenarios against BusAnalizerII.

  can_suite.py <suite> --port <generator port> [--channels both|j4|j5]
               [--only NAME] [--out result.txt] [--interface socketcan|usb]
  can_suite.py <suite> --list

<suite> is a file, or the name of one in hil/suites (without .suite):

  # comment
  [quiet 20 ms]            scenario name
  can fd 1m 5m             generator commands, as typed in its console
  gap 20ms
  count 500                required: frames to send
  @channels j5             optional: only this channel
  @listen j5 can fd 1m 2m  optional: Linux opens it with other settings
  @expect j5 none          optional: it must receive nothing (wrong settings)
  @include formats         before the first scenario or between two: all
                           scenarios of another suite

For each scenario the generator is stopped and configured, Linux brings the
BA2 channels up listen-only at the same bit rates, and only then the generator
starts at frame 0. So every frame counts, the first and the last included.
Each channel must deliver exactly the frames that were sent: ID, type, length,
payload and order. The generator checks its own frames with its second CAN
port, so a fault on the bus is told apart from a loss in BA2.

Verdict of a scenario: PASS, FAIL, or KNOWN when the only thing wrong is a
fault that is already on record (KNOWN_FAULT below). --strict turns it off.

Linux reads BA2 through SocketCAN, with nothing but Python, and needs permission
for `ip link` (hil/README.md). Windows reads it over USB (--interface usb), with
the package in python/ and pyserial. Linux can do that too, to try the Windows
way.

Needs generator_CAN with the 'start' and 'count' commands. Exit 0 = pass,
1 = fail, 2 = setup problem, 3 = nothing failed except known faults.
"""
import argparse
import os
import re
import select
import shlex
import socket
import struct
import subprocess
import sys
import time

# run_hil.sh uses python3 -I, which leaves the script folder out of the path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from can_plan import Frame, Plan  # noqa: E402
from find_rig import find_cangen  # noqa: E402
from serial_port import Port  # noqa: E402
from socketcan_check import (CAN_EFF_FLAG, CAN_ERR_FLAG, CAN_RAW_FD_FRAMES,  # noqa: E402
                             CAN_RTR_FLAG, CANFD_MTU, SOL_CAN_RAW, find_ifaces,
                             stat)

CHANNEL = {0: "J4", 1: "J5"}
CHANNELS = {"both": (0, 1), "j4": (0,), "j5": (1,)}

# An open hardware fault that loses frames after a quiet bus. None = there is
# none, so every loss fails. While one is on record, for example
#   {"quiet_ms": 10.0, "text": "frames fail after a quiet bus"}
# scenarios with only such losses end as KNOWN. It was in use for Rev B #1 until
# C43 was removed on 2026-12-23 (HW-017 in docs/HW_ISSUES.md).
KNOWN_FAULT = None
# A single error at the start of a run (8 on the transmit error counter) is only
# mentioned; from here on the bus counts as faulty.
TEC_FAULT = 32

DRAIN_SECONDS = 30       # most time to read what BA2 has buffered after a run

CAN_RAW_ERR_FILTER = 2
SO_TIMESTAMPNS = 35
REJECTED = re.compile(r"Unknown command|CAN command failed|Command too long|"
                      r"TRAFFIC invalid")
REPLY = re.compile(r"^(TRAFFIC |CAN STATUS |STRESS )")


class SetupError(Exception):
    pass


class Scenario:
    def __init__(self, name, where):
        self.name, self.where = name, where
        self.commands = []
        self.channels = None
        self.plan = Plan()
        self.listen = {}         # channel -> Plan with other bus settings
        self.silent = set()      # channels that must receive nothing

    def directive(self, w):
        """Apply '@...' already split into words. Raises ValueError."""
        if len(w) < 2 or w[1] not in CHANNELS:
            raise ValueError("expected '@channels|@listen|@expect both|j4|j5 ...'")
        if w[0] == "channels" and len(w) == 2:
            self.channels = w[1]
        elif w[0] == "listen" and len(w) > 2 and w[2] == "can":
            for c in CHANNELS[w[1]]:
                self.listen[c] = Plan()
                self.listen[c].command(" ".join(w[2:]))
        elif w[0] == "expect" and w[2:] == ["none"]:
            self.silent.update(CHANNELS[w[1]])
        else:
            raise ValueError(f"unknown directive '@{' '.join(w)}'")


def suite_path(name):
    here = os.path.dirname(os.path.abspath(__file__))
    return name if os.path.isfile(name) else f"{here}/suites/{name}.suite"


def load_suite(path, parents=()):
    if os.path.realpath(path) in parents:
        raise ValueError(f"{path}: suites include each other")
    parents += (os.path.realpath(path),)
    suite = []
    with open(path, encoding="utf-8") as f:
        for n, raw in enumerate(f, 1):
            line = raw.split("#")[0].strip()
            where = f"{os.path.basename(path)}:{n}"
            if not line:
                continue
            if line.startswith("[") and line.endswith("]"):
                suite.append(Scenario(line[1:-1].strip(), where))
                continue
            if line.startswith("@include "):
                name = line.split(None, 1)[1]
                for s in load_suite(suite_path(name), parents):
                    s.name = f"{name}: {s.name}"
                    suite.append(s)
                continue
            if not suite or suite[-1].where.split(":")[0] != os.path.basename(path):
                raise ValueError(f"{where}: command before the first [scenario]")
            s = suite[-1]
            if line.startswith("@"):
                try:
                    s.directive(line[1:].lower().split())
                except ValueError as e:
                    raise ValueError(f"{where}: {e}") from None
                continue
            try:
                s.plan.command(line)
            except ValueError as e:
                raise ValueError(f"{where}: {e}") from None
            s.commands.append(line)
    for s in suite:
        if not s.commands or not s.commands[0].lower().startswith("can "):
            raise ValueError(f"{s.where}: [{s.name}] must begin with a 'can ...' command")
        if s.plan.count == 0:
            raise ValueError(f"{s.where}: [{s.name}] needs 'count <frames>'")
    if not suite:
        raise ValueError(f"{path}: no scenarios")
    return suite


class Generator:
    def __init__(self, port, log_path):
        self.port = Port(port)
        self.log = open(log_path, "w", encoding="utf-8") if log_path else None
        self.pending = b""
        # Finish a half-typed line and skip output from before.
        self.port.write(b"\r")
        end = time.monotonic() + 0.4
        while time.monotonic() < end:
            self.port.wait(0.05)
            self.lines()

    def _log(self, text):
        if self.log:
            self.log.write(f"[{time.time():.3f}] {text}\n")
            self.log.flush()

    def lines(self):
        """Complete lines received so far."""
        try:
            data = self.port.read()
        except OSError as e:
            raise SetupError(f"generator port lost: {e}") from None
        *done, self.pending = (self.pending + data).split(b"\n")
        out = [d.decode("utf-8", errors="replace").strip() for d in done]
        for line in out:
            self._log(line)
        return out

    def command(self, text):
        self._log(f">>> {text}")
        self.port.write(text.encode("ascii") + b"\r")
        end = time.monotonic() + 3.0
        while time.monotonic() < end:
            self.port.wait(0.05)
            for line in self.lines():
                if REJECTED.search(line):
                    hint = ("; it needs the generator_CAN firmware with USB control "
                            "and scenarios" if "Unknown command" in line else "")
                    raise SetupError(f"generator rejected '{text}': {line}{hint}")
                if REPLY.match(line):
                    return line
        raise SetupError(f"generator did not answer '{text}'")

    def close(self):
        self.port.close()
        if self.log:
            self.log.close()


class Receiver:
    """One BA2 channel: raw CAN socket that keeps (time, frame bytes)."""

    def __init__(self, ifname, channel):
        self.ifname, self.channel = ifname, channel
        self.raw = []
        self.drops = [stat(ifname, n) for n in ("rx_dropped", "rx_over_errors")]
        self.sock = socket.socket(socket.AF_CAN, socket.SOCK_RAW, socket.CAN_RAW)
        self.sock.setsockopt(SOL_CAN_RAW, CAN_RAW_FD_FRAMES, 1)
        self.sock.setsockopt(SOL_CAN_RAW, CAN_RAW_ERR_FILTER, 0x1FFFFFFF)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 8 << 20)
        self.sock.setsockopt(socket.SOL_SOCKET, SO_TIMESTAMPNS, 1)
        self.sock.bind((ifname,))
        self.sock.setblocking(False)

    def read(self):
        while True:
            try:
                buf, anc, _, _ = self.sock.recvmsg(CANFD_MTU, 64)
            except BlockingIOError:
                return
            stamp = 0.0
            for level, kind, value in anc:
                if level == socket.SOL_SOCKET and kind == SO_TIMESTAMPNS:
                    sec, ns = struct.unpack("@ll", value[:struct.calcsize("@ll")])
                    stamp = sec + ns * 1e-9
            self.raw.append((stamp, buf))

    def close(self):
        self.sock.close()

    def new_drops(self):
        now = [stat(self.ifname, n) for n in ("rx_dropped", "rx_over_errors")]
        return sum(b - a for a, b in zip(self.drops, now))


def decode(buf):
    """Raw socket frame to (Frame, is_error)."""
    can_id, length, flags = struct.unpack_from("=IBB", buf)
    if can_id & CAN_ERR_FLAG:
        return None, True
    ext = bool(can_id & CAN_EFF_FLAG)
    kind = "classic"
    if len(buf) == CANFD_MTU:
        kind = "brs" if flags & 0x01 else "fd"
    if can_id & CAN_RTR_FLAG:
        kind = "remote"
    return Frame(can_id & (0x1FFFFFFF if ext else 0x7FF), ext, kind,
                 bytes(buf[8:8 + length]),
                 kind in ("fd", "brs") and bool(flags & 0x02)), False


class Result:
    def __init__(self, plan, raw, silent=False):
        self.plan, self.silent = plan, silent
        self.received = {}   # counter -> time
        self.wrong = self.repeated = self.errors = self.passive = 0
        self.example = ""
        expected = 0
        for stamp, buf in raw:
            frame, is_error = decode(buf)
            if is_error:
                self.errors += 1
                continue
            counter = plan.locate(frame, expected)
            if counter is None or counter >= plan.count:
                # Older than expected (repeated, out of order) or damaged.
                again = plan.locate(frame, 0)
                if again is not None and again < plan.count:
                    self.repeated += 1
                else:
                    self.wrong += 1
                    if not self.example:
                        self.example = (f"near frame {expected}: ID {frame.id:X} "
                                        f"{frame.kind} {len(frame.data)} bytes "
                                        f"{frame.data[:12].hex(' ')}")
                continue
            self.received[counter] = stamp
            self.passive += frame.esi and not plan.frame(counter).esi
            expected = counter + 1
        self.missing = plan.count - len(self.received)
        if silent:
            self.ok = not (self.received or self.wrong or self.repeated)
        else:
            self.ok = not (self.missing or self.wrong or self.repeated)

    def only_quiet_losses(self, others, quiet_ms):
        """True when frames are missing and nothing else is wrong, and every
        missing frame came after at least quiet_ms without a frame, or right
        after such a frame that is missing too."""
        if self.silent or not self.missing or self.wrong or self.repeated:
            return False
        seen = {}                             # when any channel got a frame
        for r in (*others, self):
            seen.update(r.received)
        for c in range(1, self.plan.count):   # before frame 0 the bus is quiet
            if c in self.received or c - 1 not in self.received:
                continue
            if c in seen:
                pause = seen[c] - seen[c - 1]
            else:
                # Nobody got it. With random pauses only the time up to the
                # next frame is known.
                pause = self.plan.pause_before(c)
                if self.plan.longest_pause() > pause > 0 and c + 1 in seen:
                    pause = seen[c + 1] - seen[c - 1]
            if pause * 1000 < quiet_ms:
                return False
        return True


def loss_spacing(plan, bad, others):
    """Bus pause before the lost frames, timed by a channel that got them."""
    for other in others:
        lost, kept = [], []
        for c in range(1, plan.count):
            if c in other.received and c - 1 in other.received:
                gap = (other.received[c] - other.received[c - 1]) * 1000
                (kept if c in bad.received else lost).append(gap)
        if lost and kept:
            return (f"time since the previous frame: lost {min(lost):.1f}-{max(lost):.1f} ms, "
                    f"received {min(kept):.1f}-{max(kept):.1f} ms")
    return ""


def ip_link(ip, ifname, *args):
    cmd = ip + ["link", "set", "dev", ifname, *args]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise SetupError(f"{' '.join(cmd)}: {(r.stderr or r.stdout).strip()}")


# Linux never samples later than asked. At 5 Mbit/s a bit has 16 clocks, so 0.8
# gives 12/16 = 75 %, 0.813 the generator's 13/16. The other rates hit 80 %.
DATA_SAMPLE_POINT = {5000000: "0.813"}


def ranges(numbers):
    """[1, 2, 3, 7] -> '1-3, 7', at most 8 parts."""
    parts = []
    for n in numbers:
        if parts and n == parts[-1][1] + 1:
            parts[-1][1] = n
        else:
            parts.append([n, n])
    text = ", ".join(str(a) if a == b else f"{a}-{b}" for a, b in parts[:8])
    return text + (", ..." if len(parts) > 8 else "")


def bus_settings(plan):
    # The jump width is as long as the last part of the bit, as in the generator.
    # Linux takes half of it. One clock is 12.5 ns at 1 Mbit/s and 500 kbit/s.
    bus = ["type", "can", "bitrate", str(plan.bitrate), "sample-point", "0.875",
           "sjw", "10" if plan.bitrate == 1000000 else "20"]
    if plan.fd:
        bus += ["dsjw", "3" if plan.dbitrate == 5000000 else "4",
                "dbitrate", str(plan.dbitrate), "dsample-point",
                DATA_SAMPLE_POINT.get(plan.dbitrate, "0.8")]
    return bus + ["fd", "on" if plan.fd else "off", "listen-only", "on",
                  "berr-reporting", "off"]        # python/ba2 switches it on


class BusErrors:
    """Bus errors the generator reports during a run that asked for none."""

    def __init__(self):
        self.tec = self.busoff = 0

    def add(self, line):
        self.busoff += line.startswith("BUSOFF ")
        m = re.search(r"C1 TEC=(\d+)", line)
        if m:
            self.tec = max(self.tec, int(m.group(1)))

    def fault(self):
        return self.busoff > 0 or self.tec >= TEC_FAULT

    def __str__(self):
        return f"transmit error counter up to {self.tec}, bus-off {self.busoff} times"


def judge(verdict, results, drops, known=KNOWN_FAULT, bus=None):
    """PASS, FAIL or KNOWN for one scenario."""
    bus_fault = bus is not None and bus.fault()
    bad = [c for c, r in results.items() if not r.ok or drops[c]]
    if not verdict and not bad and not bus_fault:
        return "PASS"
    if verdict or not known or any(drops.values()):
        return "FAIL"
    if any(not results[c].received for c in bad):
        return "FAIL"   # nothing at all: unplugged or dead, not the pause fault
    if bus_fault:
        plan = next(iter(results.values())).plan
        if plan.longest_pause() * 1000 < known["quiet_ms"]:
            return "FAIL"
    for c in bad:
        others = [r for k, r in results.items() if k != c and not r.silent]
        if not results[c].only_quiet_losses(others, known["quiet_ms"]):
            return "FAIL"
    return "KNOWN"


def collect(receivers, gen, ip):
    """Read what BA2 delivered, wait a moment if there is nothing. Returns the new
    lines of the generator."""
    if ip is None:
        gen.port.wait(0.02)       # the USB receivers read by themselves
        return gen.lines()
    by_fd = {r.sock.fileno(): r for r in receivers}
    ready, _, _ = select.select([*by_fd, gen.port.fd], [], [], 0.2)
    for fd in ready:
        if fd in by_fd:
            by_fd[fd].read()
    return gen.lines() if gen.port.fd in ready else []


def open_receiver(ifname, channel, plan, ip):
    if ip is None:
        return usb_can().Receiver(ifname, plan)
    ip_link(ip, ifname, *bus_settings(plan))
    ip_link(ip, ifname, "up")
    return Receiver(ifname, channel)


def usb_can():
    try:
        import usb_can as module
    except ImportError as e:
        raise SetupError(f"--interface usb needs the package ba2: pip install ./python ({e})") \
            from None
    return module


def run_scenario(s, gen, ifaces, ip):
    """ip: how to run `ip`, or None to read BA2 over USB.
    Returns (generator verdict or '', {channel: Result}, {channel: drops},
    BusErrors)."""
    plan = s.plan
    gen.command("stop")
    if ip is not None:
        for ifname, _ in ifaces:
            ip_link(ip, ifname, "down")
    for c in s.commands:
        gen.command(c)
    gen.command("stop")   # a rate or gap command starts the traffic
    # Up to 32 frames are still queued in the generator, or stuck in it after a
    # bus-off. 'count' answers only when they are sent or dropped.
    gen.command(f"count {plan.count}")
    time.sleep(0.05)

    receivers = {}
    try:
        for ifname, channel in ifaces:
            receivers[channel] = open_receiver(ifname, channel, s.listen.get(channel, plan), ip)
        time.sleep(0.2)

        gen.command("start")
        deadline = time.monotonic() + 2 * plan.duration() + 10
        done, count = "", 0
        bus = BusErrors()
        while time.monotonic() < deadline:
            lines = collect(receivers.values(), gen, ip)
            if not plan.disturbed():
                for t in lines:
                    bus.add(t)
            hits = [t for t in lines if t.startswith("GENDONE")]
            if hits and not done:
                done = hits[0]
                deadline = time.monotonic() + 0.5   # frames still in USB
                last = time.monotonic() + DRAIN_SECONDS
            now = sum(len(r.raw) for r in receivers.values())
            if done and now != count:
                # A slow PC still empties BA2's buffer.
                deadline = min(time.monotonic() + 0.5, last)
            count = now
        if not done:
            gen.command("stop")
            verdict = "no GENDONE before the time limit (no acknowledge, or bus-off?)"
        else:
            v = {k: int(x) for k, x in re.findall(r"(\w+)=(\d+)", done)}
            clean = (v.get("sent") == v.get("rx") == plan.count
                     and v.get("disturbed", 0) == plan.disturbed()
                     and not any(x for k, x in v.items()
                                 if k not in ("sent", "rx", "disturbed")))
            verdict = "" if clean else done
        drops = {c: r.new_drops() for c, r in receivers.items()}
        return verdict, {c: Result(plan, r.raw, c in s.silent)
                         for c, r in receivers.items()}, drops, bus
    finally:
        for r in receivers.values():
            r.close()


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("suite")
    ap.add_argument("--port", help="generator serial port (default: find it)")
    ap.add_argument("--channels", default="both", choices=sorted(CHANNELS))
    ap.add_argument("--only", help="run only scenarios whose name contains this")
    ap.add_argument("--list", action="store_true", help="check and list the suite")
    ap.add_argument("--wait", type=float, default=20.0,
                    help="seconds to wait for the BA2 USB interfaces")
    ap.add_argument("--ip", default=os.environ.get("HIL_IP_CMD", "sudo -n ip"))
    ap.add_argument("--interface", choices=("socketcan", "usb"),
                    default="usb" if sys.platform == "win32" else "socketcan",
                    help="the way to BA2 (default here: %(default)s)")
    ap.add_argument("--serial", help="BA2 serial number, with --interface usb")
    ap.add_argument("--strict", action="store_true",
                    help="count known faults as failures")
    ap.add_argument("--out")
    ap.add_argument("--generator-log")
    a = ap.parse_args()
    lines = []

    def log(text):
        print(text, flush=True)
        lines.append(text)

    def finish(rc):
        log("CAN SUITE RESULT: " + ({0: "PASS", 3: "KNOWN FAULTS ONLY"}.get(rc, "FAIL")))
        if a.out:
            with open(a.out, "w", encoding="utf-8") as f:
                f.write("\n".join(lines) + "\n")
        return rc

    try:
        suite = load_suite(suite_path(a.suite))
    except (OSError, ValueError) as e:
        log(f"ERROR: {e}")
        return finish(2)
    if a.only:
        suite = [s for s in suite if a.only.lower() in s.name.lower()]
        if not suite:
            log(f"ERROR: no scenario matches '{a.only}'")
            return finish(2)
    if a.list:
        for s in suite:
            print(f"{s.name:44} ~{s.plan.duration():5.1f} s  {'; '.join(s.commands)}")
        print(f"{len(suite)} scenarios, about {sum(s.plan.duration() + 2 for s in suite):.0f} s")
        return 0

    gen = None
    count = {"PASS": 0, "KNOWN": 0, "FAIL": 0}
    try:
        port = a.port or find_cangen()
        if not port:
            raise SetupError("CAN generator not found")
        gen = Generator(port, a.generator_log)

        ip = shlex.split(a.ip) if a.interface == "socketcan" else None
        find = find_ifaces if ip is not None else lambda: usb_can().find(a.serial)
        end = time.monotonic() + a.wait
        while len(found := find()) < 2 and time.monotonic() < end:
            time.sleep(0.5)
        if len(found) < 2:
            raise SetupError(f"found {len(found)} channels of BusAnalyzerII, expected 2"
                             + ("" if ip is None else " (sudo modprobe gs_usb)"))

        for s in suite:
            allowed = set(CHANNELS[a.channels]) & set(CHANNELS[s.channels or "both"])
            ifaces = [(name, ch) for name, ch, _ in found if ch in allowed]
            if not ifaces:
                log(f"SKIP {s.name}: not for --channels {a.channels}")
                continue
            verdict, results, drops, bus = run_scenario(s, gen, ifaces, ip)
            status = judge(verdict, results, drops,
                           None if a.strict else KNOWN_FAULT, bus)
            count[status] += 1
            cells = ", ".join(f"{CHANNEL[c]} {len(r.received)}/"
                              f"{'0 (wrong settings)' if r.silent else s.plan.count}"
                              for c, r in results.items())
            log(f"{status} {s.name}: {cells}")
            if status == "KNOWN":
                log(f"     known fault: {KNOWN_FAULT['text']}")
            if verdict:
                log(f"     generator or bus fault: {verdict}")
            if bus.tec or bus.busoff:
                log(f"     generator saw bus errors nobody asked for: {bus}")
            if s.plan.disturbed():
                log(f"     {s.plan.disturbed()} frames destroyed on purpose and sent again")
            for c, r in results.items():
                if r.passive:
                    log(f"     {CHANNEL[c]}: {r.passive} frames while the generator "
                        "was error passive")
                if r.ok and not drops[c]:
                    continue
                log(f"     {CHANNEL[c]}: missing={r.missing} "
                    f"({100 * r.missing / s.plan.count:.2f}%) wrong={r.wrong} "
                    f"repeated={r.repeated} errframes={r.errors} kernel_drops={drops[c]}")
                if r.silent:
                    log(f"     {CHANNEL[c]}: should have received nothing")
                    continue
                if r.example:
                    log(f"     {CHANNEL[c]}: first wrong frame {r.example}")
                if r.missing:
                    log(f"     {CHANNEL[c]}: lost frames " + ranges(
                        n for n in range(s.plan.count) if n not in r.received))
                    text = loss_spacing(s.plan, r, [o for k, o in results.items()
                                                   if k != c and not o.silent])
                    if text:
                        log(f"     {CHANNEL[c]}: {text}")
        log(f"{sum(count.values())} scenarios: {count['PASS']} passed, {count['FAIL']} failed, "
            f"{count['KNOWN']} with the known fault only")
        rc = 1 if count["FAIL"] else 3 if count["KNOWN"] else 0
    except (SetupError, OSError) as e:
        log(f"ERROR: {e}")
        rc = 2
    finally:
        if gen:
            try:
                # Leave default frames behind for the other rig tests.
                gen.command("can fd 1m 5m")
                gen.command("stop")
            except (SetupError, OSError) as e:
                log(f"generator not reset: {e}")
        for name, _, _ in find_ifaces() if a.interface == "socketcan" else ():
            subprocess.run(shlex.split(a.ip) + ["link", "set", "dev", name, "down"],
                           capture_output=True)
    return finish(rc)


if __name__ == "__main__":
    sys.exit(main())
