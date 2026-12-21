#!/usr/bin/env python3
"""Host-side check of the BA2 USB CDC echo (stdlib only, Linux).

Finds the ttyACM device of the given VID:PID in /sys, reports the link
speed the kernel negotiated, sends patterned blocks and checks that the
firmware echoes them back byte for byte.

  usb_cdc_check.py [--vid 0483] [--pid 5740] [--wait 15] [--blocks 200]
                   [--seconds 600]
                   [--block-size 512] [--out result.txt]
Exit 0 = pass, 1 = echo mismatch/timeout, 2 = device not found.
"""
import argparse, glob, os, select, termios, time, tty


def find_acm(vid, pid):
    for tty_dir in glob.glob("/sys/class/tty/ttyACM*"):
        dev = os.path.realpath(os.path.join(tty_dir, "device"))
        usb = os.path.dirname(dev)  # interface -> device
        try:
            v = open(os.path.join(usb, "idVendor")).read().strip()
            p = open(os.path.join(usb, "idProduct")).read().strip()
        except OSError:
            continue
        if v.lower() == vid and p.lower() == pid:
            speed = open(os.path.join(usb, "speed")).read().strip()
            return "/dev/" + os.path.basename(tty_dir), speed, usb
    return None, None, None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--vid", default="0483")
    ap.add_argument("--pid", default="5740")
    ap.add_argument("--wait", type=float, default=15.0)
    ap.add_argument("--blocks", type=int, default=200)
    ap.add_argument("--block-size", type=int, default=512)
    ap.add_argument("--seconds", type=float, default=0.0,
                    help="run for this long instead of --blocks (stress test)")
    ap.add_argument("--out")
    a = ap.parse_args()
    lines = []

    def log(msg):
        print(msg, flush=True)
        lines.append(msg)

    def done(rc):
        log("USB CDC RESULT: " + ("PASS" if rc == 0 else "FAIL"))
        if a.out:
            open(a.out, "w").write("\n".join(lines) + "\n")
        return rc

    end = time.time() + a.wait
    port = None
    while time.time() < end:
        port, speed, usb = find_acm(a.vid, a.pid)
        if port:
            break
        time.sleep(0.5)
    if not port:
        log(f"No ttyACM with {a.vid}:{a.pid} after {a.wait:.0f} s")
        return done(2)
    log(f"Device {a.vid}:{a.pid} at {port}, sysfs {usb}, speed {speed} Mbit/s")
    if speed != "480":
        log("WARNING: not enumerated at high speed (480)")

    fd = os.open(port, os.O_RDWR | os.O_NOCTTY)
    try:
        tty.setraw(fd)
        termios.tcflush(fd, termios.TCIOFLUSH)
        total = 0
        t0 = time.time()
        i = 0
        stop_at = t0 + a.seconds if a.seconds > 0 else None
        next_report = t0 + 60.0
        while (i < a.blocks) if stop_at is None else (time.time() < stop_at):
            block = bytes(((i * 7 + k) & 0xFF) for k in range(a.block_size))
            os.write(fd, block)
            got = b""
            deadline = time.time() + 2.0
            while len(got) < len(block) and time.time() < deadline:
                r, _, _ = select.select([fd], [], [], 0.2)
                if r:
                    got += os.read(fd, 65536)
            if got != block:
                bad = next((k for k in range(min(len(got), len(block)))
                            if got[k] != block[k]), min(len(got), len(block)))
                log(f"Block {i}: sent {len(block)} got {len(got)} bytes, "
                    f"first difference at byte {bad}")
                return done(1)
            total += len(block)
            i += 1
            if stop_at is not None and time.time() >= next_report:
                next_report += 60.0
                log(f"  {time.time() - t0:5.0f} s: {i} blocks, {total} B echoed OK")
        dt = time.time() - t0
        log(f"Echo OK: {i} blocks x {a.block_size} B = {total} B "
            f"in {dt:.2f} s ({total / dt / 1024:.0f} KiB/s round trip, "
            f"one block in flight)")
    finally:
        os.close(fd)
    return done(0)


if __name__ == "__main__":
    raise SystemExit(main())
