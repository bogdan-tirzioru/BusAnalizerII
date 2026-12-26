"""The command `ba2`: the package without writing Python.

  ba2 devices                                   which BA2 are connected
  ba2 send J4 123 11223344                      ID and data in hex
  ba2 send J4 18FF0001 1122 --data-bitrate 2M   8 digits = 29-bit ID; CAN FD
  ba2 send J4 EngineData EngineSpeed=3000 -d network.dbc
  ba2 send J4 EngineData EngineSpeed=3000 -d network.dbc --answer EngineStatus
  ba2 receive J5 --seconds 5 -d network.arxml
  ba2 receive J5 --message EngineStatus -d network.dbc     stops at the first one
  ba2 play drive.blf -d car.dbc --leave-out-ecu Engine      BA2 sends the rest, exactly timed
  ba2 play drive.blf --wait-for-start           load it, and start it with:  ba2 play-start
  ba2 check                                     J4 and J5 on one bus: every frame
  ba2 load J4 --bitrate 500k                    how full the bus is
  ba2 version | status | errors                 firmware, state and error log of BA2
  ba2 restart                                   restart BA2 and wait until it is back
  ba2 ecu status                                a command for the emulated ECU on BA1

With --json each line of the output is one JSON object. Exit code: 0 = all right,
1 = the check failed, the message did not come or BA2 lost frames, 2 = setup problem.
"""
from __future__ import annotations

import argparse
import contextlib
import json
import sys
import time
from dataclasses import asdict

import can

from . import control, play_start
from .check import BIT_RATES, check
from .database import Database
from .devices import INTERFACES, devices, open
from .ecu import Console
from .errors import Ba2Error, FramesLost, NotAcknowledged, NotReceived, PlaybackEnded
from .frame import Frame
from .playback import Playback
from .recording import STAMPS, Recording


def rate(text: str) -> int:
    """500000, 500k or 2M"""
    factor = {"k": 1_000, "m": 1_000_000}.get(text[-1:].lower())
    return round(float(text[:-1]) * factor) if factor else int(text)


def _parser() -> argparse.ArgumentParser:
    board = argparse.ArgumentParser(add_help=False)
    board.add_argument("--interface", choices=INTERFACES,
                       help="virtual = without a board (default: BA2_INTERFACE or auto)")
    board.add_argument("--json", action="store_true", help="output for programs")
    choose = argparse.ArgumentParser(add_help=False)
    choose.add_argument("--serial", help="serial number, if several BA2 are connected")
    choose.add_argument("--wait", type=float, default=0.0, metavar="S",
                        help="seconds to wait for BA2 to appear")
    bus = argparse.ArgumentParser(add_help=False)
    bus.add_argument("channel", type=str.upper, choices=("J4", "J5"))
    bus.add_argument("--bitrate", type=rate, default=1_000_000, metavar="RATE",
                     help="such as 500k (default: 1M)")
    bus.add_argument("--data-bitrate", type=rate, metavar="RATE", help="CAN FD, such as 2M")
    bus.add_argument("-d", "--database", action="append", metavar="FILE",
                     help="DBC or ARXML file, can be repeated")

    ap = argparse.ArgumentParser(prog="ba2", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="command", required=True)
    sub.add_parser("devices", parents=[board], help="list the connected BA2")
    p = sub.add_parser("send", parents=[bus, choose, board], help="send one frame")
    p.add_argument("message", help="name from the database, or ID in hex")
    p.add_argument("data", nargs="*", help="Signal=value for a name, hex bytes for an ID")
    p.add_argument("--answer", metavar="MESSAGE", help="wait for this name or ID afterwards")
    p.add_argument("--timeout", type=float, default=1.0, metavar="S",
                   help="for the answer (default: 1)")
    p = sub.add_parser("receive", parents=[bus, choose, board], help="show the traffic")
    p.add_argument("--seconds", type=float, default=10.0, metavar="S", help="(default: 10)")
    p.add_argument("--message", help="only wait for this name or ID")
    p.add_argument("--acknowledge", action="store_true",
                   help="take part in the bus instead of only listening")
    p = sub.add_parser("load", parents=[bus, choose, board], help="show how full the bus is")
    p.add_argument("--seconds", type=float, default=1.0, metavar="S",
                   help="for one value (default: 1)")
    p.add_argument("--count", type=int, default=1, help="number of values (default: 1)")
    p = sub.add_parser("play", parents=[choose, board],
                       help="play a log file (BLF, ASC, ...) from BA2's RAM",
                       description="Guide: docs/BLF_PLAYBACK.md")
    p.add_argument("file")
    p.add_argument("--map", action="append", metavar="N=J4", default=[],
                   help="channel of the file and connector, can be repeated "
                   "(default: 1=J4 and 2=J5)")
    p.add_argument("--bitrate", type=rate, default=1_000_000, metavar="RATE",
                   help="such as 500k (default: 1M)")
    p.add_argument("--data-bitrate", type=rate, metavar="RATE", help="CAN FD, such as 2M")
    p.add_argument("-d", "--database", action="append", metavar="[J4=]FILE",
                   help="DBC or ARXML file, for one connector or for both, can be repeated")
    p.add_argument("--leave-out", action="append", metavar="MESSAGE", default=[],
                   help="name or ID in hex of a message that the real ECU sends; J4:MESSAGE for "
                   "one connector only. Can be repeated")
    p.add_argument("--leave-out-ecu", action="append", metavar="ECU", default=[],
                   help="all messages of this ECU in the database, can be repeated")
    p.add_argument("--only", action="append", metavar="MESSAGE", default=[],
                   help="play nothing but these messages, can be repeated")
    p.add_argument("--stamps", choices=STAMPS, default="auto",
                   help="what a time in the file means: start or end of the frame "
                   "(default: find out)")
    p.add_argument("--max-late", type=float, default=100.0, metavar="MS",
                   help="stop when a frame waits longer for the bus (default: 100)")
    p.add_argument("--wait-for-start", action="store_true",
                   help="load the file, then wait for ba2 play-start")
    p.add_argument("--start-timeout", type=float, default=600.0, metavar="S",
                   help="for ba2 play-start (default: 600)")
    p.add_argument("--show", action="store_true",
                   help="only say what would be played, without BA2")
    for name, text in (("play-start", "start what ba2 play --wait-for-start has loaded"),
                       ("play-stop", "stop the playback that runs on BA2")):
        p = sub.add_parser(name, help=text)
        p.add_argument("--serial", help="serial number, if several BA2 are connected")
        p.add_argument("--json", action="store_true", help="output for programs")
    for name, text in (("version", "firmware and board"), ("status", "how BA2 is"),
                       ("errors", "BA2's error log"),
                       ("restart", "restart BA2 and wait until it is back")):
        p = sub.add_parser(name, help=text)
        p.add_argument("--serial", help="serial number, if several BA2 are connected")
        p.add_argument("--json", action="store_true", help="output for programs")
    p = sub.add_parser("check", parents=[choose, board],
                       help="send between J4 and J5 and compare every frame")
    p.add_argument("--frames", type=int, default=500, help="per run and channel (default: 500)")
    p.add_argument("--only", metavar="RATE[/RATE]", help="one bus setting, such as 1M/2M")
    p = sub.add_parser("ecu", help="a command for the emulated ECU on the BA1 board",
                       description="Commands: see 'Emulated ECU' in generator_CAN/USAGE.md of the "
                       "BusAnalizer repository. Put < and > in quotes.")
    p.add_argument("words", nargs="+", metavar="command", help="such as: status, or fault 0 missing")
    p.add_argument("--port", help="serial port of BA1 (default: BA1_PORT, or find it)")
    p.add_argument("--json", action="store_true", help="output for programs")
    return ap


def _message(text: str, database) -> tuple[str | int, bool | None]:
    """(name, None) or (ID, is it a 29-bit ID)"""
    if database and text in database.names:
        return text, None
    try:
        return int(text, 16), len(text.removeprefix("0x")) == 8 or int(text, 16) > 0x7FF
    except ValueError:
        return text, None


def _value(text: str) -> float | str:
    for kind in (int, float):
        try:
            return kind(text)
        except ValueError:
            pass
    return text


def _data(name: str | int, words: list[str]) -> bytes | dict:
    if isinstance(name, int):
        try:
            return bytes.fromhex(" ".join(words))
        except ValueError:
            raise Ba2Error(f"{' '.join(words)} is not hex data") from None
    signals = {}
    for word in words:
        signal, equals, value = word.partition("=")
        if not equals:
            raise Ba2Error(f"{word}: write Signal=value")
        signals[signal] = _value(value)
    return signals


def _signals(frame: Frame) -> dict | None:
    """None if it has none that can be read."""
    try:
        return frame.signals if frame.name else None
    except Ba2Error:
        return None


def show(frame: Frame, as_json: bool, sent: bool = False) -> None:
    signals = _signals(frame)
    if as_json:
        print(json.dumps({
            "time": frame.timestamp, "channel": frame.channel, "sent": sent, "id": frame.id,
            "extended": frame.extended, "fd": frame.fd, "brs": frame.brs, "remote": frame.remote,
            "data": frame.data.hex(), "name": frame.name, "signals": signals}), flush=True)
        return
    text = f"{frame.timestamp:.6f} {frame.channel} {'sent' if sent else 'got '} {frame}"
    if signals:
        text += "  " + " ".join(f"{k}={v}" for k, v in signals.items())
    print(text, flush=True)


def _databases(files: list[str] | None) -> dict[str, Database]:
    of = {"J4": [], "J5": []}
    for item in files or ():
        name, equals, path = item.partition("=")
        if equals and name.upper() in of:
            of[name.upper()].append(path)
        else:
            for some in of.values():
                some.append(item)
    return {c: Database(*paths) for c, paths in of.items() if paths}


def _play(a: argparse.Namespace) -> int:
    def say(what, text=None) -> None:
        print(json.dumps(what) if a.json else text or what, flush=True)

    channels = {}
    for item in a.map or ["1=J4", "2=J5"]:
        number, equals, name = item.rpartition("=")
        if not equals:
            raise Ba2Error(f"{item}: write it like 1=J4")
        channels[number] = name.upper()
    databases = _databases(a.database)
    recording = Recording(
        a.file, channels, leave_out=a.leave_out, leave_out_ecu=a.leave_out_ecu, only=a.only,
        databases=databases, stamps=a.stamps,
        rates={c: (a.bitrate, a.data_bitrate) for c in ("J4", "J5")})
    with contextlib.closing(recording), contextlib.ExitStack() as stack:
        say(recording.as_dict(), str(recording))
        if a.show:
            return 0
        opened = [stack.enter_context(open(
            name, bitrate=a.bitrate, data_bitrate=a.data_bitrate, serial=a.serial,
            interface=a.interface, wait=a.wait, allow_loss=True)) for name in recording.used]
        playback = stack.enter_context(Playback(recording, dict(enumerate(opened)),
                                                max_late=a.max_late / 1000, serial=a.serial))
        if a.wait_for_start:
            gate = stack.enter_context(contextlib.closing(play_start.Gate(a.serial)))
            say({"ready": True}, "ready, waiting for: ba2 play-start")
            try:
                other = gate.wait(a.start_timeout, playback.check_ready)
            except TimeoutError:
                raise Ba2Error(f"nobody started the playback within {a.start_timeout:g} s"
                               ) from None
            with other:
                try:
                    playback.start()
                    answer = {"started": True, "frames": len(recording),
                              "seconds": recording.seconds,
                              "start_us": playback.result().start_us}
                except Ba2Error as e:
                    answer = {"error": str(e)}
                with contextlib.suppress(OSError):
                    other.sendall(json.dumps(answer).encode() + b"\n")
            if "error" in answer:
                raise Ba2Error(answer["error"])
        else:
            playback.start()
        while not playback.over(0.2):
            for c in opened:
                c.clear()            # nobody reads them here
        result = playback.wait(0.0)
        say(result.as_dict(), str(result))
        for c in opened:             # nobody wanted them here, so it is no failure
            if c.lost:
                say({"channel": c.name, "lost": c.lost},
                    f"note: {c.name}: the PC did not take {c.lost} received frames in time")
        return 0


def _run(a: argparse.Namespace) -> int:
    if a.command == "play":
        return _play(a)
    if a.command == "play-start":
        try:
            answer = play_start.start(a.serial)
        except RuntimeError as e:
            raise Ba2Error(str(e)) from e
        print(json.dumps(answer) if a.json else
              f"started: {answer['frames']} frames, {answer['seconds']:.3f} s")
        return 0
    if a.command == "play-stop":
        with control.Board(a.serial) as board:
            board.play_stop()
        return 0
    if a.command == "devices":
        found = devices(a.interface)
        for d in found:
            if a.json:
                print(json.dumps({"serial": d.serial, "interface": d.interface,
                                  "channels": d.channels, "can_send": d.can_send}))
            else:
                names = ", ".join(f"{c} = {n}" for c, n in d.channels.items())
                sends = {True: "can send", False: "can only listen", None: ""}[d.can_send]
                print("  ".join(x for x in (d.serial, names, sends) if x))
        if not found:
            raise Ba2Error("no BA2 found")
        return 0

    if a.command == "ecu":
        console = Console(a.port)
        try:
            lines = console.command(" ".join(["ecu", *a.words]))
        finally:
            console.close()
        for line in lines:
            if line.startswith("ECU"):
                print(json.dumps({"reply": line}) if a.json else line)
        return 0

    if a.command in ("version", "status", "errors", "restart"):
        answer = getattr(control, a.command)(a.serial)
        for item in answer if isinstance(answer, list) else [answer]:
            if a.json:
                print(json.dumps(item.as_dict() if isinstance(item, control.Status)
                                 else asdict(item)))
            else:
                print(item)
        if answer == [] and not a.json:
            print("no errors since power-up")
        return 0

    options = {"serial": a.serial, "interface": a.interface, "wait": a.wait}
    if a.command == "check":
        rates = BIT_RATES
        if a.only:
            nominal, _, data = a.only.partition("/")
            rates = ((rate(nominal), rate(data) if data else None),)
        ok = True
        for result in check(a.frames, rates, **options):
            print(json.dumps(result.as_dict()) if a.json else result, flush=True)
            ok = ok and result.ok
        return 0 if ok else 1

    listen_only = a.command == "load" or a.command == "receive" and not a.acknowledge
    with open(a.channel, bitrate=a.bitrate, data_bitrate=a.data_bitrate, database=a.database,
              listen_only=listen_only, **options) as channel:
        if a.command == "load":
            for _ in range(a.count):
                load = channel.load(a.seconds)
                channel.clear()
                print(json.dumps({"channel": a.channel, "load": round(load, 4), "lost": channel.lost,
                                  "bus_errors": channel.bus_errors}) if a.json else
                      f"{a.channel} {load:.1%}"
                      + (f", {channel.bus_errors} bus errors" if channel.bus_errors else "")
                      + (f", {channel.lost} frames lost" if channel.lost else ""), flush=True)
            return 1 if channel.lost else 0
        if a.command == "send":
            name, extended = _message(a.message, channel.database)
            data = _data(name, a.data)
            if isinstance(name, int):
                frame = channel.frame(name, data, extended=extended, fd=channel.fd)
            else:
                frame = channel.frame(name, data)
            if a.answer:
                answer, _ = _message(a.answer, channel.database)
                show(channel.request(frame, None, answer, timeout=a.timeout), a.json)
            else:
                show(channel.send(frame), a.json, sent=True)
        elif a.message:
            show(channel.wait_for(_message(a.message, channel.database)[0], timeout=a.seconds),
                 a.json)
        else:
            end = time.monotonic() + a.seconds
            while (left := end - time.monotonic()) > 0:
                try:
                    frame = channel.receive(left)
                except FramesLost as e:
                    print(json.dumps({"lost": e.count}) if a.json else f"LOST: {e}", flush=True)
                    continue
                if frame:
                    show(frame, a.json)
            if channel.bus_errors:
                text = f"{channel.bus_errors} bus errors, the last a {channel.last_bus_error}"
                print(json.dumps({"bus_errors": channel.bus_errors}) if a.json else text)
            return 1 if channel.lost else 0
    return 0


def main(argv: list[str] | None = None) -> int:
    a = _parser().parse_args(argv)
    try:
        return _run(a)
    except (NotReceived, NotAcknowledged, FramesLost, PlaybackEnded) as e:
        error, code = e, 1
    except (Ba2Error, can.CanError, ValueError) as e:
        error, code = e, 2
    except KeyboardInterrupt:
        return 130
    print(json.dumps({"error": str(error)}) if a.json else f"ba2: {error}",
          file=sys.stdout if a.json else sys.stderr, flush=True)
    return code


if __name__ == "__main__":
    sys.exit(main())
