#!/usr/bin/env python3
"""BA2 Rev B USB HS cold-start campaign (host side, Linux).

Each cycle:
  1. switches the board's USB port power off and on (uhubctl or custom commands),
     which cold-starts both the STM32 and the USB3300 because BA2 is VBUS powered;
  2. collects the firmware's "BRINGUP ..." lines from the USART1 console;
  3. waits for the CDC device (0483:5740) and checks it enumerated at 480 Mbit/s;
  4. scans new kernel messages for enumeration errors (-71, setup address, ...);
  5. runs a CDC echo check with several payload sizes;
  6. writes one CSV row per cycle and prints a one-line verdict.

Requirements: python3, pyserial (pip install pyserial), uhubctl for port power
(or --power-off-cmd/--power-on-cmd). Run as a user in the dialout group;
reading dmesg may need root or kernel.dmesg_restrict=0.

Example:
  ./revb_usb_coldstart.py --cycles 50 --hub 1-1 --port 3 \
      --uart /dev/serial/by-id/usb-1a86_USB_Serial-if00-port0 --csv runs/boardB1.csv

Disconnect the SWD debugger before running: on Rev A it disturbed enumeration.
"""
import argparse
import csv
import glob
import os
import random
import re
import select
import subprocess
import sys
import termios
import threading
import time

VID, PID = "0483", "5740"
ECHO_SIZES = (1, 64, 511, 512, 513, 4096)
MAX_PACKET = 512  # firmware echoes one packet at a time
ENUM_ERR_RE = re.compile(
    r"error -71|error -110|unable to enumerate|not accepting address|"
    r"device descriptor read|Device not responding to setup address|"
    r"reset high-speed USB device|cannot reset|over-current")
BRINGUP_RE = re.compile(r"BRINGUP (\w+) (\w+)(.*)")


# ---------------------------------------------------------------- helpers ---

def run(cmd):
    return subprocess.run(cmd, shell=True, capture_output=True, text=True)


def power(args, on):
    if on and args.power_on_cmd:
        cmd = args.power_on_cmd
    elif not on and args.power_off_cmd:
        cmd = args.power_off_cmd
    else:
        cmd = f"uhubctl -l {args.hub} -p {args.port} -a {'on' if on else 'off'}"
    r = run(cmd)
    if r.returncode != 0:
        sys.exit(f"power command failed: {cmd}\n{r.stderr.strip()}")


def find_device():
    """Return (sysfs_dir, speed_mbps, tty) for 0483:5740, or None."""
    for d in glob.glob("/sys/bus/usb/devices/*"):
        try:
            if (open(f"{d}/idVendor").read().strip() != VID or
                    open(f"{d}/idProduct").read().strip() != PID):
                continue
            speed = open(f"{d}/speed").read().strip()
        except OSError:
            continue
        ttys = glob.glob(f"{d}/*:1.0/tty/tty*")
        tty = "/dev/" + os.path.basename(ttys[0]) if ttys else None
        return d, speed, tty
    return None


def dmesg_lines():
    r = run("dmesg")
    return r.stdout.splitlines() if r.returncode == 0 else None


class UartLog(threading.Thread):
    """Reads the firmware console and keeps lines of the current cycle."""

    def __init__(self, path, baud):
        super().__init__(daemon=True)
        import serial  # pyserial
        self.ser = serial.Serial(path, baud, timeout=0.1)
        self.lines = []
        self.lock = threading.Lock()
        self.running = True

    def run(self):
        buf = b""
        while self.running:
            buf += self.ser.read(256)
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                with self.lock:
                    self.lines.append(line.decode(errors="replace").rstrip("\r"))

    def take(self):
        with self.lock:
            out, self.lines = self.lines, []
        return out

    def wait_for(self, prefix, timeout):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            with self.lock:
                if any(l.startswith(prefix) for l in self.lines):
                    return True
            time.sleep(0.05)
        return False


def open_raw(tty):
    fd = os.open(tty, os.O_RDWR | os.O_NOCTTY)
    a = termios.tcgetattr(fd)
    a[0] = a[1] = a[3] = 0
    a[2] = (a[2] & ~(termios.CSIZE | termios.PARENB | termios.CSTOPB)) | \
        termios.CS8 | termios.CLOCAL | termios.CREAD
    a[6][termios.VMIN] = 0
    a[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, a)
    termios.tcflush(fd, termios.TCIOFLUSH)
    return fd


def echo_check(tty, timeout=1.0):
    """Returns (ok, detail). Sends each size in <=512-byte chunks."""
    fd = open_raw(tty)
    try:
        for size in ECHO_SIZES:
            payload = bytes(random.getrandbits(8) for _ in range(size))
            for off in range(0, size, MAX_PACKET):
                chunk = payload[off:off + MAX_PACKET]
                os.write(fd, chunk)
                got = b""
                end = time.monotonic() + timeout
                while len(got) < len(chunk) and time.monotonic() < end:
                    r, _, _ = select.select([fd], [], [], 0.05)
                    if r:
                        got += os.read(fd, len(chunk) - len(got))
                if got != chunk:
                    return False, (f"size={size} off={off} sent={len(chunk)} "
                                   f"got={len(got)}" +
                                   (" mismatch" if len(got) == len(chunk) else " timeout"))
        return True, "sizes=" + "/".join(map(str, ECHO_SIZES))
    finally:
        os.close(fd)


def parse_bringup(lines):
    """Map stage -> (verdict, rest) using the last line per stage."""
    res = {}
    for l in lines:
        m = BRINGUP_RE.search(l)
        if m and m.group(2) in ("PASS", "FAIL", "INCONCLUSIVE", "INFO", "SKIP"):
            if m.group(2) != "INFO" or m.group(1) not in res:
                res[m.group(1)] = (m.group(2), m.group(3).strip())
    return res


# ------------------------------------------------------------------- main ---

def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--cycles", type=int, default=50)
    ap.add_argument("--hub", help="uhubctl hub location, e.g. 1-1")
    ap.add_argument("--port", help="uhubctl port number on that hub")
    ap.add_argument("--power-off-cmd", help="custom shell command to cut power")
    ap.add_argument("--power-on-cmd", help="custom shell command to restore power")
    ap.add_argument("--off-s", type=float, default=3.0,
                    help="power-off time; long enough for VBUS and 3V3 to discharge")
    ap.add_argument("--enum-timeout", type=float, default=5.0,
                    help="seconds from power-on to the ttyACM node")
    ap.add_argument("--uart", help="firmware console (USART1) serial port")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--csv", default="revb_usb_coldstart.csv")
    ap.add_argument("--stop-on-fail", action="store_true")
    args = ap.parse_args()

    if not ((args.hub and args.port) or (args.power_off_cmd and args.power_on_cmd)):
        ap.error("give --hub and --port, or both --power-off-cmd and --power-on-cmd")

    uart = UartLog(args.uart, args.baud) if args.uart else None
    if uart:
        uart.start()

    new_file = not os.path.exists(args.csv)
    f = open(args.csv, "a", newline="")
    w = csv.writer(f)
    if new_file:
        w.writerow(["time", "cycle", "verdict", "enum_s", "speed_mbps", "tty",
                    "echo", "kernel_errors", "fw_clk", "fw_rst", "fw_ulpi",
                    "fw_enum", "fw_summary", "fw_clk_detail", "fw_rst_detail",
                    "fw_enum_detail", "note"])

    passes = 0
    for cycle in range(1, args.cycles + 1):
        power(args, False)
        time.sleep(args.off_s)
        if find_device():
            note = "device still present after power-off (back-powered? debugger?)"
        else:
            note = ""
        before = dmesg_lines()
        if uart:
            uart.take()
        t_on = time.monotonic()
        power(args, True)

        dev, enum_s = None, None
        while time.monotonic() - t_on < args.enum_timeout:
            d = find_device()
            if d and d[2] and os.path.exists(d[2]):
                dev, enum_s = d, time.monotonic() - t_on
                break
            time.sleep(0.02)

        echo_ok, echo_detail = False, "no device"
        if dev:
            time.sleep(0.2)  # let udev settle permissions
            try:
                echo_ok, echo_detail = echo_check(dev[2])
            except OSError as e:
                echo_detail = f"open/io error: {e}"

        fw = {}
        if uart:
            uart.wait_for("BRINGUP SUMMARY", 2.0)
            fw = parse_bringup(uart.take())

        after = dmesg_lines()
        if before is None or after is None:
            kerr = "dmesg unavailable"
        else:
            new = after[len(before):] if len(after) >= len(before) else after
            kerr = " | ".join(l.split("] ", 1)[-1] for l in new if ENUM_ERR_RE.search(l))

        speed = dev[1] if dev else ""
        ok = bool(dev) and speed == "480" and echo_ok and not (kerr and kerr != "dmesg unavailable")
        if uart:
            ok = ok and fw.get("SUMMARY", ("",))[0] == "PASS"
        passes += ok

        g = lambda k, i=0: fw.get(k, ("", ""))[i]
        w.writerow([time.strftime("%Y-%m-%dT%H:%M:%S"), cycle, "PASS" if ok else "FAIL",
                    f"{enum_s:.3f}" if enum_s else "", speed, dev[2] if dev else "",
                    echo_detail if not echo_ok else "ok", kerr,
                    g("CLK"), g("RST"), g("ULPI"), g("ENUM"), g("SUMMARY"),
                    g("CLK", 1), g("RST", 1), g("ENUM", 1), note])
        f.flush()
        print(f"[{cycle:3d}/{args.cycles}] {'PASS' if ok else 'FAIL'} "
              f"enum={enum_s and f'{enum_s:.2f}s'} speed={speed or '-'} "
              f"echo={'ok' if echo_ok else echo_detail} "
              f"fw={g('SUMMARY') or '-'} {('kernel: ' + kerr) if kerr else ''} {note}")
        if not ok and args.stop_on_fail:
            break

    print(f"\n{passes}/{cycle} cycles passed; results in {args.csv}")
    if uart:
        uart.running = False
    return 0 if passes == args.cycles else 1


if __name__ == "__main__":
    sys.exit(main())
