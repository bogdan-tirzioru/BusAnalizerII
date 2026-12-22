#!/usr/bin/env python3
"""Run a list of CAN scenarios against BusAnalizerII (stdlib only, Linux).

  can_suite.py <suite> --port <generator port> [--channels both|j4|j5]
               [--only NAME] [--out result.txt]
  can_suite.py <suite> --list

<suite> is a file, or the name of one in hil/suites (without .suite):

  # comment
  [quiet 20 ms]            scenario name
  can fd 1m 5m             generator commands, as typed in its console
  gap 20ms
  count 500                required: frames to send
  @channels j5             optional: only this channel

For each scenario the generator is stopped and configured, Linux brings the
BA2 channels up listen-only at the same bit rates, and only then the generator
starts at frame 0. So every frame counts, the first and the last included.
Each channel must deliver exactly the frames that were sent: ID, type, length,
payload and order. The generator checks its own frames with its second CAN
port, so a fault on the bus is told apart from a loss in BA2.

Needs generator_CAN with the 'start' and 'count' commands, and permission for
`ip link` (hil/README.md). Exit 0 = pass, 1 = fail, 2 = setup problem.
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
import termios
import time

# run_hil.sh uses python3 -I, which leaves the script folder out of the path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from can_plan import Frame, Plan  # noqa: E402
from serial_tool import open_port  # noqa: E402
from socketcan_check import (CAN_EFF_FLAG, CAN_ERR_FLAG, CAN_RAW_FD_FRAMES,  # noqa: E402
                             CAN_RTR_FLAG, CANFD_MTU, SOL_CAN_RAW, find_ifaces,
                             stat)

CHANNEL = {0: "J4", 1: "J5"}
CHANNELS = {"both": (0, 1), "j4": (0,), "j5": (1,)}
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


def load_suite(path):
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
            if not suite:
                raise ValueError(f"{where}: command before the first [scenario]")
            s = suite[-1]
            if line.startswith("@"):
                w = line[1:].split()
                if len(w) != 2 or w[0] != "channels" or w[1] not in CHANNELS:
                    raise ValueError(f"{where}: expected '@channels both|j4|j5'")
                s.channels = w[1]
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
        self.fd = open_port(port, 115200)
        self.log = open(log_path, "w", encoding="utf-8") if log_path else None
        self.pending = b""
        # Finish a half-typed line and skip output from before.
        os.write(self.fd, b"\r")
        end = time.monotonic() + 0.4
        while time.monotonic() < end:
            select.select([self.fd], [], [], 0.05)
            self.lines()

    def _log(self, text):
        if self.log:
            self.log.write(f"[{time.time():.3f}] {text}\n")
            self.log.flush()

    def lines(self):
        """Complete lines received so far."""
        try:
            data = os.read(self.fd, 4096)
        except BlockingIOError:
            data = b""
        except OSError as e:
            raise SetupError(f"generator port lost: {e}") from None
        *done, self.pending = (self.pending + data).split(b"\n")
        out = [d.decode("utf-8", errors="replace").strip() for d in done]
        for line in out:
            self._log(line)
        return out

    def command(self, text):
        self._log(f">>> {text}")
        os.write(self.fd, text.encode("ascii") + b"\r")
        termios.tcdrain(self.fd)
        end = time.monotonic() + 3.0
        while time.monotonic() < end:
            select.select([self.fd], [], [], 0.05)
            for line in self.lines():
                if REJECTED.search(line):
                    hint = ("; it needs the generator_CAN firmware with USB control "
                            "and scenarios" if "Unknown command" in line else "")
                    raise SetupError(f"generator rejected '{text}': {line}{hint}")
                if REPLY.match(line):
                    return line
        raise SetupError(f"generator did not answer '{text}'")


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
                 bytes(buf[8:8 + length])), False


class Result:
    def __init__(self, plan, raw):
        self.received = {}   # counter -> time
        self.wrong = self.repeated = self.errors = 0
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
            expected = counter + 1
        self.missing = plan.count - len(self.received)
        self.ok = not (self.missing or self.wrong or self.repeated)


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


def run_scenario(s, gen, ifaces, ip):
    """Returns (generator verdict or '', {channel: Result}, {channel: drops})."""
    plan = s.plan
    gen.command("stop")
    for ifname, _ in ifaces:
        ip_link(ip, ifname, "down")
    for c in s.commands:
        gen.command(c)
    gen.command("stop")   # a rate or gap command starts the traffic

    bus = ["type", "can", "bitrate", str(plan.bitrate), "sample-point", "0.875"]
    if plan.fd:
        bus += ["dbitrate", str(plan.dbitrate), "dsample-point", "0.8"]
    bus += ["fd", "on" if plan.fd else "off", "listen-only", "on"]
    receivers = []
    try:
        for ifname, channel in ifaces:
            ip_link(ip, ifname, *bus)
            ip_link(ip, ifname, "up")
            receivers.append(Receiver(ifname, channel))
        time.sleep(0.2)

        gen.command("start")
        by_fd = {r.sock.fileno(): r for r in receivers}
        deadline = time.monotonic() + 2 * plan.duration() + 10
        done = ""
        while time.monotonic() < deadline:
            ready, _, _ = select.select([*by_fd, gen.fd], [], [], 0.2)
            for fd in ready:
                if fd in by_fd:
                    by_fd[fd].read()
            if gen.fd in ready:
                hits = [t for t in gen.lines() if t.startswith("GENDONE")]
                if hits and not done:
                    done = hits[0]
                    deadline = time.monotonic() + 0.5   # frames still in USB
        if not done:
            gen.command("stop")
            verdict = "no GENDONE before the time limit (no acknowledge, or bus-off?)"
        else:
            v = {k: int(x) for k, x in re.findall(r"(\w+)=(\d+)", done)}
            clean = (v.get("sent") == v.get("rx") == plan.count
                     and not any(x for k, x in v.items() if k not in ("sent", "rx")))
            verdict = "" if clean else done
        drops = {r.channel: r.new_drops() for r in receivers}
        return verdict, {r.channel: Result(plan, r.raw) for r in receivers}, drops
    finally:
        for r in receivers:
            r.sock.close()


def main():
    here = os.path.dirname(os.path.abspath(__file__))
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
    ap.add_argument("--out")
    ap.add_argument("--generator-log")
    a = ap.parse_args()
    lines = []

    def log(text):
        print(text, flush=True)
        lines.append(text)

    def finish(rc):
        log("CAN SUITE RESULT: " + ("PASS" if rc == 0 else "FAIL"))
        if a.out:
            with open(a.out, "w", encoding="utf-8") as f:
                f.write("\n".join(lines) + "\n")
        return rc

    path = a.suite if os.path.isfile(a.suite) else f"{here}/suites/{a.suite}.suite"
    try:
        suite = load_suite(path)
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
            print(f"{s.name:32} ~{s.plan.duration():5.1f} s  {'; '.join(s.commands)}")
        print(f"{len(suite)} scenarios, about {sum(s.plan.duration() + 2 for s in suite):.0f} s")
        return 0

    gen = None
    failed = 0
    try:
        port = a.port
        if not port:
            r = subprocess.run([sys.executable, "-I", f"{here}/find_rig.py", "cangen"],
                               stdout=subprocess.PIPE, text=True)
            port = r.stdout.strip()
            if r.returncode != 0:
                raise SetupError("CAN generator not found")
        gen = Generator(port, a.generator_log)

        end = time.monotonic() + a.wait
        while len(found := find_ifaces()) < 2 and time.monotonic() < end:
            time.sleep(0.5)
        if len(found) < 2:
            raise SetupError(f"found {len(found)} BusAnalyzerII gs_usb interface(s), "
                             "expected 2 (sudo modprobe gs_usb)")

        for s in suite:
            allowed = set(CHANNELS[a.channels]) & set(CHANNELS[s.channels or "both"])
            ifaces = [(name, ch) for name, ch, _ in found if ch in allowed]
            if not ifaces:
                log(f"SKIP {s.name}: not for --channels {a.channels}")
                continue
            verdict, results, drops = run_scenario(s, gen, ifaces, shlex.split(a.ip))
            ok = not verdict and all(r.ok and not drops[c] for c, r in results.items())
            failed += not ok
            cells = ", ".join(f"{CHANNEL[c]} {len(r.received)}/{s.plan.count}"
                              for c, r in results.items())
            log(f"{'PASS' if ok else 'FAIL'} {s.name}: {cells}")
            if verdict:
                log(f"     generator or bus fault: {verdict}")
            for c, r in results.items():
                if r.ok and not drops[c]:
                    continue
                log(f"     {CHANNEL[c]}: missing={r.missing} "
                    f"({100 * r.missing / s.plan.count:.2f}%) wrong={r.wrong} "
                    f"repeated={r.repeated} errframes={r.errors} kernel_drops={drops[c]}")
                if r.example:
                    log(f"     {CHANNEL[c]}: first wrong frame {r.example}")
                if r.missing:
                    text = loss_spacing(s.plan, r, [o for k, o in results.items() if k != c])
                    if text:
                        log(f"     {CHANNEL[c]}: {text}")
        log(f"{len(suite)} scenarios, {failed} failed")
        rc = 1 if failed else 0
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
        for name, _, _ in find_ifaces():
            subprocess.run(shlex.split(a.ip) + ["link", "set", "dev", name, "down"],
                           capture_output=True)
    return finish(rc)


if __name__ == "__main__":
    sys.exit(main())
