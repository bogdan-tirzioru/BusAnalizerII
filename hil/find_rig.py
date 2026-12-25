#!/usr/bin/env python3
"""Find the rig's devices by what they are, not by which USB port they are in.

  find_rig.py cangen            (also on Windows, with the package pyserial)
      Print the serial port of the CAN generator (BA1): its own USB port,
      found by the product name, or with older firmware the only CH340
      (1a86:7523) connected. Fails when there is none or more than one.

  find_rig.py jlink --jlink-exe JLinkExe [--serial N] [--board-uid UID]
      Print the serial number of the J-Link wired to the BusAnalizerII board.
      Each connected probe (or only probe N) attaches to its target and reads
      the chip ID and the 96-bit unique ID. Nothing is written, reset or
      halted. UID is three hex words as in firmBoard735/Core/Src/board_id.c,
      e.g. 002B0007-31395113-39393533, or 'any' for any STM32H72x/H73x.

The result is the only thing on stdout; explanations go to stderr.
Exit status: 0 found, 1 not found or ambiguous.
"""
import argparse
import glob
import os
import re
import secrets
import signal
import subprocess
import sys
import time

CH340 = ("1a86", "7523")
CANGEN_PRODUCT = "BusAnalizer CAN generator"  # generator_CAN usbd_desc.c
CANGEN_USB = (0x1209, 0x0001)                 # the same, Windows shows no names
SEGGER_VID = "1366"
DEV_ID_H735 = 0x483  # STM32H72x/H73x; BA1 is an STM32H750, 0x450
DBGMCU_IDCODE = 0x5C001000
UID_BASE = 0x1FF1E800


def say(text):
    print(text, file=sys.stderr)


def read(path):
    try:
        with open(path) as f:
            return f.read().strip()
    except OSError:
        return ""


# ---- CAN generator ------------------------------------------------------
def usb_parent(tty):
    """USB device directory of a tty, or None."""
    d = os.path.realpath(f"/sys/class/tty/{tty}/device")
    while d.startswith("/sys/devices/"):
        if os.path.exists(f"{d}/idVendor"):
            return d
        d = os.path.dirname(d)
    return None


def stable_name(tty):
    """The /dev/serial/by-path name (shows the USB port) or /dev/ttyXXXx."""
    for link in sorted(glob.glob("/dev/serial/by-path/*")):
        if os.path.realpath(link) == f"/dev/{tty}" and "-usbv" not in link:
            return link
    return f"/dev/{tty}"


def serial_ports():
    """([ports of the generator's own USB], [CH340 ports])"""
    if sys.platform == "win32":
        from serial.tools import list_ports
        ids = [((p.vid, p.pid), p.device) for p in sorted(list_ports.comports())]
        ch340 = tuple(int(x, 16) for x in CH340)
        return [d for i, d in ids if i == CANGEN_USB], [d for i, d in ids if i == ch340]
    own, ch340 = [], []
    for path in sorted(glob.glob("/sys/class/tty/ttyACM*")):
        tty = os.path.basename(path)
        d = usb_parent(tty)
        if d and read(f"{d}/product") == CANGEN_PRODUCT:
            own.append(stable_name(tty))
    for path in sorted(glob.glob("/sys/class/tty/ttyUSB*")):
        tty = os.path.basename(path)
        d = usb_parent(tty)
        if d and (read(f"{d}/idVendor"), read(f"{d}/idProduct")) == CH340:
            ch340.append(stable_name(tty))
    return own, ch340


def find_cangen():
    """Port of the CAN generator, or None after saying why."""
    own, ch340 = serial_ports()
    found = own or ch340
    if len(found) == 1:
        return found[0]
    if not found:
        say("ERROR: CAN generator not found: neither its own USB port nor a "
            "CH340 (1a86:7523) serial port. "
            "Plug it in, or replug it.")
        return None
    if own:
        say(f"ERROR: {len(found)} CAN generators connected. Unplug the others "
            "or set HIL_CANGEN_PORT to one of:")
    else:
        say(f"ERROR: {len(found)} CH340 serial ports, cannot tell which one is "
            "the CAN generator. Unplug the others or set HIL_CANGEN_PORT to one of:")
    for name in found:
        say(f"  {name}")
    return None


def cmd_cangen(_args):
    port = find_cangen()
    if port:
        print(port)
    return 0 if port else 1


# ---- J-Link -------------------------------------------------------------
def probes():
    out = []
    for path in glob.glob("/sys/bus/usb/devices/*/idVendor"):
        if read(path) == SEGGER_VID:
            serial = read(os.path.join(os.path.dirname(path), "serial")).lstrip("0")
            if serial:
                out.append(serial)
    return sorted(out)


def pids_with(text):
    """PIDs whose command line contains text (own process excluded)."""
    out = []
    for path in glob.glob("/proc/[0-9]*/cmdline"):
        pid = int(path.split("/")[2])
        if pid == os.getpid():
            continue
        try:
            with open(path, "rb") as f:
                cmd = f.read().replace(b"\0", b" ").decode(errors="replace")
        except OSError:
            continue
        if text in cmd:
            out.append((pid, cmd))
    return out


def held_by_gdb_server(serial):
    # jlink-remote.sh passes "-USB N", CubeIDE "-select usb=N".
    # Only the program name counts, not a shell that mentions the server.
    return any("JLinkGDBServer" in cmd.split(" ", 1)[0]
               for _, cmd in pids_with(serial))


def kill_leftovers(script):
    """JLinkExe leaves a copy of itself behind that ignores SIGTERM (README)."""
    for sig in (signal.SIGTERM, signal.SIGKILL):
        left = pids_with(script)
        for pid, _ in left:
            try:
                os.kill(pid, sig)
            except OSError:
                pass
        if not left:
            return
        time.sleep(0.3)


def identify(exe, serial, speed):
    """(device id, 'UID0-UID1-UID2') of the probe's target, or an error text."""
    # Named like flash_jlink.sh's mktemp files, so its cleanup of old
    # leftovers also covers this one.
    script = f"/tmp/tmp.{secrets.token_hex(5)}.jlink"
    fd = os.open(script, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(fd, "w") as f:
        # Plain Cortex-M7 as device: no STM32-specific connect sequence, so it
        # is safe on whatever board the probe turns out to be wired to.
        f.write("exec DisableAutoUpdateFW\nconnect\n"
                f"mem32 0x{DBGMCU_IDCODE:08X} 1\nmem32 0x{UID_BASE:08X} 3\nqc\n")
    try:
        r = subprocess.run(
            [exe, "-USB", serial, "-device", "Cortex-M7", "-if", "SWD",
             "-speed", str(speed), "-autoconnect", "0", "-NoGui", "1",
             "-ExitOnError", "1", "-CommandFile", script],
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, timeout=30)
        text = r.stdout.decode(errors="replace")
    except subprocess.TimeoutExpired:
        return "J-Link did not answer within 30 s"
    except OSError as e:
        return f"cannot run {exe}: {e}"
    finally:
        kill_leftovers(script)
        os.unlink(script)
    word = r"([0-9A-Fa-f]{8})"
    dev = re.search(rf"^{DBGMCU_IDCODE:08X} = {word}", text, re.M)
    uid = re.search(rf"^{UID_BASE:08X} = {word} {word} {word}", text, re.M)
    if dev and uid:
        return int(dev[1], 16) & 0xFFF, "-".join(uid.groups()).upper()
    volts = re.search(r"VTref=([\d.]+)V", text)
    if volts and float(volts[1]) < 1.0:
        return f"target has no power (VTref={volts[1]} V)"
    return "no Cortex-M7 target answers on SWD"


def cmd_jlink(args):
    want = args.board_uid.upper()
    if want != "ANY" and not re.fullmatch(r"[0-9A-F]{8}(-[0-9A-F]{8}){2}", want):
        say(f"ERROR: bad board UID '{args.board_uid}' (want XXXXXXXX-XXXXXXXX-XXXXXXXX or any)")
        return 1
    connected = probes()
    if not connected:
        say("ERROR: no J-Link connected")
        return 1
    check = connected
    if args.serial:
        if args.serial.lstrip("0") not in connected:
            say(f"ERROR: J-Link {args.serial} is not connected "
                f"(connected: {', '.join(connected)})")
            return 1
        check = [args.serial.lstrip("0")]

    match = []
    for serial in check:
        if held_by_gdb_server(serial):
            say(f"J-Link {serial}: skipped, a J-Link GDB server is using it "
                "(scripts/jlink-remote.sh stop, or STOP_GDB_SERVER=1)")
            continue
        target = identify(args.jlink_exe, serial, args.speed)
        if isinstance(target, str):
            say(f"J-Link {serial}: {target}")
            continue
        dev, uid = target
        ok = dev == DEV_ID_H735 and want in ("ANY", uid)
        say(f"J-Link {serial}: chip 0x{dev:03X}, UID {uid}"
            f"{' -> BusAnalizerII board' if ok else ' (not the wanted board)'}")
        if ok:
            match.append(serial)
    if len(match) == 1:
        print(match[0])
        return 0
    if match:
        say("ERROR: more than one J-Link fits: " + ", ".join(match)
            + "; set JLINK_SERIAL or HIL_BOARD_UID")
    else:
        say(f"ERROR: no J-Link is wired to the BusAnalizerII board (UID {want})")
    return 1


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    sub.add_parser("cangen").set_defaults(func=cmd_cangen)
    j = sub.add_parser("jlink")
    j.add_argument("--jlink-exe", required=True)
    j.add_argument("--serial", default="", help="only check this probe")
    j.add_argument("--board-uid", default="any")
    j.add_argument("--speed", type=int, default=4000, help="SWD speed in kHz")
    j.set_defaults(func=cmd_jlink)
    args = p.parse_args()
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
