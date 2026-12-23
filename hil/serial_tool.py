#!/usr/bin/env python3
"""Small serial helper for the BusAnalizerII hardware-in-the-loop rig.

Standard library only (termios), so the Jenkins host needs no pyserial.

  serial_tool.py capture --port /dev/hil-ba2-console --seconds 30 \
      --out console.log [--ready-file f] [--stop-regex RE [--stop-after RE]]
  serial_tool.py send --port /dev/hil-cangen --line "can fd 1m 5m" \
      [--line 100] [--reply-seconds 1] [--out cangen.log]

capture: opens the port, touches --ready-file once it is listening, then
records everything for --seconds (or until --stop-regex matches a line).
--stop-regex counts only after a line that matches --stop-after, so a line of
the old firmware, printed before the board is flashed, does not end the run.
Each line is written with a time offset from the start of the capture.

send: types each --line slowly (the CAN generator polls its UART RX one
byte per main-loop pass, so a burst could overrun it), ends it with CR,
and records the reply.
"""

import argparse
import os
import re
import select
import sys
import termios
import time

BAUDS = {
    9600: termios.B9600,
    19200: termios.B19200,
    38400: termios.B38400,
    57600: termios.B57600,
    115200: termios.B115200,
    230400: termios.B230400,
    460800: getattr(termios, "B460800", termios.B230400),
    921600: getattr(termios, "B921600", termios.B230400),
}


def open_port(path, baud):
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    attrs = termios.tcgetattr(fd)
    iflag, oflag, cflag, lflag, _, _, cc = attrs
    iflag = 0
    oflag = 0
    lflag = 0
    cflag = termios.CS8 | termios.CREAD | termios.CLOCAL
    if os.path.basename(os.path.realpath(path)).startswith("ttyACM"):
        # Drop DTR on close: the CAN generator then stops queueing output
        # that the next program would read as stale lines.
        cflag |= termios.HUPCL
    speed = BAUDS[baud]
    cc[termios.VMIN] = 0
    cc[termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW,
                      [iflag, oflag, cflag, lflag, speed, speed, cc])
    termios.tcflush(fd, termios.TCIOFLUSH)
    return fd


class LineLog:
    """Splits the byte stream into lines and writes them with timestamps."""

    def __init__(self, out_path, echo):
        self.out = open(out_path, "w", encoding="utf-8", newline="\n")
        self.raw = open(out_path + ".raw", "wb")
        self.echo = echo
        self.t0 = time.monotonic()
        self.pending = b""

    def feed(self, data):
        self.raw.write(data)
        self.pending += data
        lines = []
        while True:
            cut = re.search(rb"\r\n|\n|\r", self.pending)
            if not cut:
                break
            line = self.pending[:cut.start()]
            self.pending = self.pending[cut.end():]
            if line == b"" and cut.group() == b"\n":
                # second half of a CR LF pair split across reads
                continue
            lines.append(self._emit(line))
        return lines

    def _emit(self, raw_line):
        text = raw_line.decode("utf-8", errors="replace")
        stamp = time.monotonic() - self.t0
        self.out.write(f"[{stamp:9.3f}] {text}\n")
        self.out.flush()
        if self.echo:
            print(f"[{stamp:9.3f}] {text}", flush=True)
        return text

    def close(self):
        if self.pending:
            self._emit(self.pending)
        self.out.close()
        self.raw.close()


def read_for(fd, log, seconds, stop_re=None, after_re=None):
    deadline = time.monotonic() + seconds
    while True:
        left = deadline - time.monotonic()
        if left <= 0:
            return False
        ready, _, _ = select.select([fd], [], [], min(left, 0.2))
        if not ready:
            continue
        try:
            data = os.read(fd, 4096)
        except BlockingIOError:
            continue
        if not data:
            continue
        for line in log.feed(data):
            if after_re:
                if after_re.search(line):
                    after_re = None
                continue
            if stop_re and stop_re.search(line):
                return True


def cmd_capture(args):
    fd = open_port(args.port, args.baud)
    log = LineLog(args.out, args.echo)
    stop_re = re.compile(args.stop_regex) if args.stop_regex else None
    after_re = re.compile(args.stop_after) if args.stop_after else None
    if args.ready_file:
        with open(args.ready_file, "w") as f:
            f.write(str(os.getpid()))
    try:
        stopped = read_for(fd, log, args.seconds, stop_re, after_re)
        if stopped:
            # keep a little of what follows the stop line
            read_for(fd, log, 0.5)
    finally:
        log.close()
        os.close(fd)
    return 0


def cmd_send(args):
    fd = open_port(args.port, args.baud)
    log = LineLog(args.out, args.echo) if args.out else None
    try:
        for line in args.line:
            payload = line.encode("ascii") + b"\r"
            for b in payload:
                os.write(fd, bytes([b]))
                time.sleep(args.char_delay)
            if log:
                log._emit(f">>> {line}".encode())
                read_for(fd, log, args.reply_seconds)
            else:
                time.sleep(args.reply_seconds)
    finally:
        if log:
            log.close()
        os.close(fd)
    return 0


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)

    c = sub.add_parser("capture")
    c.add_argument("--port", required=True)
    c.add_argument("--baud", type=int, default=115200, choices=sorted(BAUDS))
    c.add_argument("--seconds", type=float, required=True)
    c.add_argument("--out", required=True)
    c.add_argument("--ready-file")
    c.add_argument("--stop-regex")
    c.add_argument("--stop-after")
    c.add_argument("--echo", action="store_true")
    c.set_defaults(func=cmd_capture)

    s = sub.add_parser("send")
    s.add_argument("--port", required=True)
    s.add_argument("--baud", type=int, default=115200, choices=sorted(BAUDS))
    s.add_argument("--line", action="append", required=True)
    s.add_argument("--char-delay", type=float, default=0.005)
    s.add_argument("--reply-seconds", type=float, default=1.0)
    s.add_argument("--out")
    s.add_argument("--echo", action="store_true")
    s.set_defaults(func=cmd_send)

    args = p.parse_args()
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
