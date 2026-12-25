#!/usr/bin/env python3
"""Check that BusAnalizerII sends CAN frames (stdlib only, Linux).

  can_tx_check.py --port <generator port> [--frames 2000] [--only 1M/2M]
                  [--out result.txt]

J4 and J5 are on one bus, so each checks what the other sends. For every bus
setting J4 sends to J5, then J5 to J4, then both at the same time: 11 and
29-bit IDs, all lengths, classic, CAN FD with and without rate switch, and
remote frames, as fast as Linux hands them over. It passes when

- the other channel receives every frame once, correct and in order;
- Linux gets the confirmation (echo) of every frame, which BA2 gives only after
  the frame was acknowledged on the bus;
- both channels show the frames of the bus in the same order.

The BA1 generator is on the same bus. It is set to the same bit rates and told
to stay quiet; it only acknowledges. Without it on the bus: --no-generator.

Needs firmware with BA2_ENABLE_CAN_TX=1 and permission for `ip link`
(hil/README.md). Exit 0 = pass, 1 = fail, 2 = setup problem.
"""
import argparse
import errno
import os
import random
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
from can_suite import (CHANNEL, Generator, SetupError, bus_settings, decode,  # noqa: E402
                       ip_link)
from socketcan_check import (CAN_EFF_FLAG, CAN_RAW_FD_FRAMES, CAN_RTR_FLAG,  # noqa: E402
                             CANFD_MTU, SOL_CAN_RAW, find_ifaces)

CAN_RAW_ERR_FILTER = 2
CAN_RAW_RECV_OWN_MSGS = 4
MSG_CONFIRM = 0x800
FD_LENGTHS = (0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64)
# The order in which sending is to be brought up (Bogdan, 2026-12-23).
BUSES = ("can classic 1m", "can fd 1m 2m", "can classic 500k", "can fd 1m 5m")
QUIET_SECONDS = 3.0      # no frame for this long: the run is over


def make_frames(channel, count, fd):
    """The frames one channel sends. Always the same ones.

    J4 has the even IDs and J5 the odd ones. Two nodes must never send
    different frames with the same ID: they collide after the arbitration,
    repeat together and end in bus-off.
    """
    rng = random.Random(channel)
    out = []
    for n in range(count):
        ext = rng.random() < 0.5
        can_id = rng.randrange(0x20000000 if ext else 0x800) & ~1 | channel
        kind = rng.choice(("classic", "brs", "brs", "fd") if fd else ("classic",))
        if n % 16 == 15:
            kind = "remote"
        length = rng.choice(FD_LENGTHS if kind in ("fd", "brs") else range(9))
        data = b"" if kind == "remote" else (
            struct.pack("<I", n) + rng.randbytes(60))[:length]
        out.append(Frame(can_id, ext, kind, data, False))
    return out


def encode(frame):
    """Frame as a raw CAN socket wants it."""
    can_id = frame.id | (CAN_EFF_FLAG if frame.ext else 0)
    if frame.kind == "remote":
        can_id |= CAN_RTR_FLAG
    if frame.kind in ("fd", "brs"):
        return struct.pack("=IBB2x64s", can_id, len(frame.data),
                           int(frame.kind == "brs"), frame.data)
    return struct.pack("=IB3x8s", can_id, len(frame.data), frame.data)


def compare(expected, got):
    """(missing, wrong or repeated, text about the first difference)"""
    at = missing = wrong = 0
    first = ""
    for frame in got:
        try:
            skip = expected.index(frame, at, at + 200) - at
        except ValueError:
            skip = -1
        if skip and not first:
            first = f"at frame {at}: got {show(frame)}"
            first += f", expected {show(expected[at])}" if at < len(expected) else " too much"
        if skip < 0:
            wrong += 1
            continue
        missing += skip
        at += skip + 1
    missing += len(expected) - at
    if missing and not first:
        first = f"nothing after frame {at - 1}"
    return missing, wrong, first


def show(f):
    return f"ID {f.id:X} {f.kind} {len(f.data)} bytes {f.data[:8].hex(' ')}".rstrip()


class Port:
    """One BA2 channel, opened for sending and receiving."""

    def __init__(self, ifname, channel):
        self.name, self.channel = ifname, channel
        self.to_send = []
        self.seen = []           # (own, Frame) in the order of arrival
        self.errors = 0
        self.sock = socket.socket(socket.AF_CAN, socket.SOCK_RAW, socket.CAN_RAW)
        self.sock.setsockopt(SOL_CAN_RAW, CAN_RAW_FD_FRAMES, 1)
        self.sock.setsockopt(SOL_CAN_RAW, CAN_RAW_ERR_FILTER, 0x1FFFFFFF)
        self.sock.setsockopt(SOL_CAN_RAW, CAN_RAW_RECV_OWN_MSGS, 1)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 8 << 20)
        self.sock.bind((ifname,))
        self.sock.setblocking(False)

    def fileno(self):
        return self.sock.fileno()

    def send(self):
        """As much as fits into the queue of Linux."""
        while self.to_send:
            try:
                self.sock.send(self.to_send[0])
            except BlockingIOError:
                return
            except OSError as e:
                if e.errno == errno.ENOBUFS:
                    return
                raise
            self.to_send.pop(0)

    def read(self):
        n = 0
        while True:
            try:
                buf, _, flags, _ = self.sock.recvmsg(CANFD_MTU)
            except BlockingIOError:
                return n
            frame, is_error = decode(buf)
            n += 1
            if is_error:
                self.errors += 1
            else:
                self.seen.append((bool(flags & MSG_CONFIRM), frame))


def transfer(ports, plan):
    """Send plan[channel] on each port. Returns the seconds it took."""
    for p in ports:
        p.seen, p.errors = [], 0
        p.to_send = [encode(f) for f in plan[p.channel]]
    total = sum(len(f) for f in plan.values())
    start = last = time.monotonic()
    while time.monotonic() - last < QUIET_SECONDS:
        for p in ports:
            p.send()
        ready, _, _ = select.select(ports, [], [], 0.001)
        if sum(p.read() for p in ready):
            last = time.monotonic()
        if all(len(p.seen) >= total for p in ports):
            time.sleep(0.05)     # anything that is too much
            for p in ports:
                p.read()
            break
    return max(last - start, 1e-6)


def judge(ports, plan):
    """Lines about what went wrong, none = pass."""
    text = []
    for p in ports:
        own = [f for mine, f in p.seen if mine]
        others = [f for mine, f in p.seen if not mine]
        peer = 1 - p.channel
        for what, want, got in (
                ("not confirmed", plan[p.channel], own),
                (f"from {CHANNEL[peer]} not received", plan[peer], others)):
            missing, wrong, first = compare(want, got)
            if missing or wrong:
                text.append(f"{CHANNEL[p.channel]}: {missing} of {len(want)} frames {what}, "
                            f"{wrong} wrong or repeated; {first}")
        if p.to_send:
            text.append(f"{CHANNEL[p.channel]}: {len(p.to_send)} frames did not leave Linux")
        if p.errors:
            text.append(f"{CHANNEL[p.channel]}: {p.errors} error frames")
    if not text and [f for _, f in ports[0].seen] != [f for _, f in ports[1].seen]:
        text.append("J4 and J5 show the frames in a different order")
    return text


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", help="generator serial port (default: find it)")
    ap.add_argument("--no-generator", action="store_true",
                    help="the generator is not on the bus")
    ap.add_argument("--frames", type=int, default=2000, help="per run and channel")
    ap.add_argument("--only", help="only bus settings that contain this, e.g. 'fd 1m 2m'")
    ap.add_argument("--wait", type=float, default=20.0,
                    help="seconds to wait for the BA2 USB interfaces")
    ap.add_argument("--ip", default=os.environ.get("HIL_IP_CMD", "sudo -n ip"))
    ap.add_argument("--out")
    ap.add_argument("--generator-log")
    a = ap.parse_args()
    ip = shlex.split(a.ip)
    lines, failed = [], 0

    def log(text):
        print(text, flush=True)
        lines.append(text)

    ports = []
    try:
        gen = None
        if not a.no_generator:
            port = a.port
            if not port:
                r = subprocess.run([sys.executable, "-I",
                                    f"{os.path.dirname(os.path.abspath(__file__))}/find_rig.py",
                                    "cangen"], stdout=subprocess.PIPE, text=True)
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
        ifaces = [(name, ch) for name, ch, _ in found[:2]]
        buses = [b for b in BUSES if not a.only or a.only.lower() in b]
        if not buses:
            raise SetupError(f"no bus setting contains '{a.only}': {', '.join(BUSES)}")

        for bus in buses:
            plan = Plan()
            plan.command(bus)
            for name, _ in ifaces:
                ip_link(ip, name, "down")
            if gen:
                gen.command("stop")
                gen.command(bus)         # starts its traffic
                gen.command("stop")
                gen.command("count 1")   # answers when its queue is empty
            settings = bus_settings(plan)
            settings[settings.index("listen-only") + 1] = "off"
            for name, _ in ifaces:
                ip_link(ip, name, *settings)
                ip_link(ip, name, "up")
            ports = [Port(*i) for i in ifaces]
            time.sleep(0.2)
            for label, senders in (("J4 to J5", (0,)), ("J5 to J4", (1,)),
                                   ("both at once", (0, 1))):
                frames = {c: make_frames(c, a.frames if c in senders else 0, plan.fd)
                          for c in (0, 1)}
                seconds = transfer(ports, frames)
                problems = judge(ports, frames)
                failed += bool(problems)
                total = a.frames * len(senders)
                log(f"{'FAIL' if problems else 'PASS'} {bus[4:]}, {label}: {total} frames, "
                    f"{total / seconds:.0f}/s")
                for p in problems:
                    log(f"     {p}")
                if not any(p.seen for p in ports):
                    raise SetupError("nothing was sent at all: firmware without "
                                     "BA2_ENABLE_CAN_TX=1, or no connection to the bus")
            for p in ports:
                p.sock.close()
            ports = []
        rc = 1 if failed else 0
    except (SetupError, OSError) as e:
        log(f"ERROR: {e}")
        rc = 2
    finally:
        for p in ports:
            p.sock.close()
        for name, _, _ in find_ifaces():
            subprocess.run(ip + ["link", "set", "dev", name, "down"], capture_output=True)
    log("CAN TX RESULT: " + ("PASS" if rc == 0 else "FAIL"))
    if a.out:
        with open(a.out, "w", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n")
    return rc


if __name__ == "__main__":
    sys.exit(main())
