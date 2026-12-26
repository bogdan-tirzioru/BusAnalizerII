"""Log files and their playback, with a pretended board that answers like can_play.c."""
import json
import os
import struct
import subprocess
import sys
import threading
import time
from pathlib import Path

import can
import pytest

import ba2
from ba2 import Ba2Error, control, play_start, playback, recording
from ba2.cli import main

DBC = Path(__file__).parent.parent / "examples" / "network.dbc"
T0 = 1_790_000_000.0


class FakeBoard:
    """Plays at once when it is started; `rate` frames per status request."""

    def __init__(self):
        self.id = self.state = self.reason = self.detail = self.total = self.start_us = 0
        self.got, self.ram, self.played, self.rate = [], 48 * 100, 0, 10 ** 9
        self.config = self.end = None
        self.refuse_start = False
        self.lock = threading.Lock()

    def connect(self, serial, wait):
        return self

    def close(self):
        pass

    def transfer(self, kind, request, value, data, length):
        with self.lock:
            return self._transfer(kind, request, value, data)

    def _transfer(self, kind, request, value, data):
        if request == 0x6A:
            self._step()
            counts = [sum(bool(r[4] & 32) == (c == 0) for r in self.got[:self.played])
                      for c in (0, 1)]
            limit = min(self.total, self.played + self.ram)
            return struct.pack("<4sHHI4B6IQQ", b"BA2P", 1, 120, self.id, self.state, self.reason,
                               255, 0, self.detail, self.total, len(self.got), limit,
                               0xFFFFFFFF if self.total <= self.ram else 7, 0, self.start_us, 0) \
                + b"".join(struct.pack("<IiiIIIq", n, 0, 3, 0, 0, 1, n) for n in counts)
        if request == 0x6B:
            self.id, self.total, *self.config = struct.unpack("<4I", data)
            self.state, self.got, self.played, self.reason = 1, [], 0, 0
        elif request == 0x6C:
            if self.state != 2 or value != self.id & 0xFFFF or self.refuse_start:
                raise OSError(32, "Broken pipe")
            self.state, self.start_us = 3, 5_000_000
        elif request == 0x6D:
            if self.state in (1, 2, 3):
                self.state, self.reason = 5, 1
        else:
            raise OSError(32, "Broken pipe")
        return b""

    def write(self, endpoint, data):
        assert endpoint == 2 and len(data) % 512 == 0
        with self.lock:
            for n in range(0, len(data), 512):
                magic, id_, first, total = struct.unpack_from("<4s3I", data, n)
                assert (magic, id_, first) == (b"BA2P", self.id, len(self.got))
                assert first <= self.played + self.ram and total
                for r in range(6):
                    if len(self.got) < self.total:
                        self.got.append(struct.unpack_from("<QIHBB64s", data, n + 16 + r * 80))

    def _step(self):
        if self.state == 1 and len(self.got) >= min(self.total, self.ram):
            self.state = 2
        elif self.state == 3:
            self.played = min(self.played + self.rate, len(self.got))
            if self.end:
                self.state, self.reason, self.detail = 5, *self.end
            elif self.played == self.total:
                self.state = 5


@pytest.fixture
def board(monkeypatch):
    fake = FakeBoard()
    monkeypatch.setattr(control, "_connect", fake.connect)
    return fake


def message(time_s, can_id, data=b"", channel=0, **more):
    return can.Message(T0 + time_s, can_id, can_id > 0x7FF, channel=channel, data=data, **more)


def write(path, messages):
    with can.Logger(str(path)) as log:
        for m in messages:
            log.on_message_received(m)
    return path


@pytest.fixture
def drive(tmp_path):
    """Two channels, with the messages of network.dbc: 100, 200 and 18FF0001."""
    return write(tmp_path / "drive.blf", [
        message(0.0, 0x100, bytes(8)),
        message(0.0101, 0x200, b"\1\2\3\4"),
        message(0.0102, 0x100, b"\5" * 8, channel=1),
        message(0.02, 0x18FF0001, bytes(64), is_fd=True, bitrate_switch=True),
        message(0.03, 0x123, is_remote_frame=True, dlc=3),
        message(0.04, 0x100, b"\7" * 8),
        message(0.05, 0x300, b"\1", channel=2)])


def seen(rec):
    return [(f.channel, f.id, round(f.timestamp * 1e6)) for f in rec.frames()]


@pytest.mark.parametrize("name", ["a.blf", "a.asc", "a.log", "a.trc"])
def test_every_format(tmp_path, name):
    rec = ba2.Recording(write(tmp_path / name, [
        message(0.0, 0x100, b"\1\2"), message(0.5, 0x18FF0001, b"\3", channel=0)]),
        {"1": "J4", "0": "J4", "can0": "J4"})
    assert seen(rec) == [("J4", 0x100, 0), ("J4", 0x18FF0001, 500_000)]
    assert [f.data for f in rec.frames()] == [b"\1\2", b"\3"]
    rec.close()


def test_what_is_played(drive):
    rec = ba2.Recording(drive)
    assert rec.count == {"J4": 5, "J5": 1} and rec.left_out == {"channel 3": 1}
    assert seen(rec)[1:3] == [("J4", 0x200, 10100), ("J5", 0x100, 10200)]
    fd, remote = list(rec.frames())[3:5]
    assert fd == ba2.Frame(0x18FF0001, bytes(64), True, True, True)
    assert remote.remote and remote.id == 0x123
    assert len(rec.records(4, 6)) == 160 and rec.records(4, 1)[:8] == struct.pack("<Q", 30000)
    assert "assumed" in str(rec)
    swapped = ba2.Recording(drive, {1: "J5", 3: "J4"})
    assert swapped.count == {"J5": 5, "J4": 1} and seen(swapped)[-1] == ("J4", 0x300, 50000)
    with pytest.raises(Ba2Error, match="1: 5, 2: 1, 3: 1"):
        ba2.Recording(drive, {7: "J4"})
    with pytest.raises(Ba2Error, match="J6 is not"):
        ba2.Recording(drive, {1: "J6"})


def test_leave_out(drive):
    db = ba2.Database(DBC)
    both = {"J4": db, "J5": db}

    def ids(**how):
        rec = ba2.Recording(drive, databases=both, **how)
        return [(c, i) for c, i, _ in seen(rec)], dict(rec.left_out)
    left, why = ids(leave_out_ecu="Engine")
    assert left == [("J4", 0x100), ("J5", 0x100), ("J4", 0x123), ("J4", 0x100)]
    assert why == {"channel 3": 1, "Engine": 2}
    # the pause in front of the first frame that is played is not kept
    assert ids(leave_out="EngineData")[0] == [("J4", 0x200), ("J4", 0x18FF0001), ("J4", 0x123)]
    assert ids(leave_out=["J4:EngineData", "123"])[0][1:] == [("J5", 0x100), ("J4", 0x18FF0001)]
    assert ids(leave_out=[0x18FF0001, "J5:100"], only=["EngineData", "18FF0001"])[0] == \
        [("J4", 0x100)] * 2
    for how, text in (({"leave_out": "EngineDat"}, "neither a message"),
                      ({"leave_out_ecu": "Engin"}, "Did you mean Engine"),
                      ({"only": "777"}, "nothing to play")):
        with pytest.raises(Ba2Error, match=text):
            ids(**how)
    with pytest.raises(Ba2Error, match="no database"):
        ba2.Recording(drive, leave_out_ecu="Engine")


def traffic(end: bool):
    """A full bus with frames of different length: start or end of each frame."""
    out, now = [], 0.0
    for n in range(3000):
        size = (0, 8, 3, 64)[n % 4]
        m = message(0, 0x100 + n % 50, bytes(range(size)), is_fd=size > 8,
                    bitrate_switch=size > 8)
        length = recording.duration_us(ba2.Frame(m.arbitration_id, bytes(m.data), False,
                                                 m.is_fd, m.is_fd), 500_000, 2_000_000) / 1e6
        m.timestamp = T0 + round(now + end * length, 5)
        out.append((now, m))
        now += length + 6e-6 + (n % 10 == 0) * 0.002
    return out


@pytest.mark.parametrize("end", [False, True])
def test_what_the_times_mean(tmp_path, end):
    frames = traffic(end)
    path = write(tmp_path / "a.blf", [m for _, m in frames])
    rates = {"J4": (500_000, 2_000_000)}
    rec = ba2.Recording(path, {1: "J4"}, rates=rates)
    assert (rec.stamps, rec.stamps_certain) == ("end" if end else "start", True)
    first = next(iter(rec.frames()))
    for (start, m), f in zip(frames, rec.frames()):
        assert f.id == m.arbitration_id and abs(f.timestamp - start) < 12e-6
    assert first.timestamp == 0
    rec = ba2.Recording(path, {1: "J4"}, rates=rates, stamps="start")
    assert rec.stamps == "start"


def test_order_and_error_frames(tmp_path):
    late = [message(0, 9), message(0.2, 1), message(0.1, 2), message(0.3, 3)]
    late.insert(2, can.Message(T0 + 0.15, is_error_frame=True, channel=0))
    rec = ba2.Recording(write(tmp_path / "a.blf", late), stamps="start")
    assert [(i, t) for _, i, t in seen(rec)] == [(9, 0), (2, 100_000), (1, 200_000),
                                                (3, 300_000)]
    assert rec.records(2, 1)[8:12] == struct.pack("<I", 1)
    assert rec.left_out == {"error frames": 1}


def test_files_that_can_not_be_read(tmp_path, drive):
    for name, content, text in (("no.blf", None, "can't read"), ("a.xyz", b"x", "can't read"),
                                ("bad.blf", b"no blf" * 50, "damaged|can't read")):
        path = tmp_path / name
        if content:
            path.write_bytes(content)
        with pytest.raises(Ba2Error, match=text):
            ba2.Recording(path)
    write(tmp_path / "empty.blf", [])
    with pytest.raises(Ba2Error, match="no CAN frames"):
        ba2.Recording(tmp_path / "empty.blf")


def test_packet():
    raw = playback.packet(7, 12, b"\1\0\0\0")
    assert len(raw) == 512 and raw[:12] == b"BA2P" + struct.pack("<2I", 7, 12)
    assert struct.unpack_from("<I", raw, 12)[0] == pow(2, 123, 2 ** 32 - 1)


def test_playback(board, pair, drive):
    j4, j5 = pair
    with ba2.Playback(drive, {1: j4, 2: j5}, leave_out_ecu="Engine", max_late=0.05) as p:
        assert board.state == 2 and board.config == [3, 50_000]
        assert [(r[0], r[1], r[3], r[4]) for r in board.got] == [
            (0, 0x100, 8, 32), (10200, 0x100, 8, 0), (30000, 0x123, 3, 34), (40000, 0x100, 8, 32)]
        assert not p.over() and not p.running
        p.start()
        result = p.wait()
    assert result.complete and result.sent == 4 and result.start_us == 5_000_000
    assert result.channels["J4"].sent == 3 and result.channels["J4"].mean_us == 1
    assert "complete: every frame was sent, 4 of 4" in str(result)
    json.dumps(result.as_dict())


def test_longer_than_the_ram(board, pair, tmp_path):
    path = write(tmp_path / "a.blf", [message(n * 1e-3, n % 100, bytes([n % 256]))
                                      for n in range(9999)])
    board.rate = 700
    with ba2.Playback(path, {1: pair[0]}) as p:
        assert len(board.got) == board.ram
        p.start()
        result = p.wait(20)
    assert result.complete and result.least_in_ram == 7 and len(board.got) == 9999
    assert [r[0] for r in board.got] == [n * 1000 for n in range(9999)]


def test_early_ends(board, pair, drive):
    j4, j5 = pair
    channels = {1: j4, 2: j5}
    with ba2.Playback(drive, channels) as p:
        board.end = 3, 0
        p.start()
        with pytest.raises(Ba2Error, match="after 6 of 6 frames: no other node acknowledges"):
            p.wait()
    board.end = None
    board.rate = 0
    with ba2.Playback(drive, channels) as p:
        with pytest.raises(Ba2Error, match="not over after"):
            p.wait(0.05)
        p.start()
        assert p.running
        with pytest.raises(Ba2Error, match="playing something else"):
            ba2.Playback(drive, channels)
        with pytest.raises(Ba2Error, match="did not start: the playback is running"):
            p.start()
        p.stop()
        result = p.wait()
        assert not result.complete and result.reason == "stopped by command"
        with pytest.raises(Ba2Error, match="over: stopped by command"):
            p.start()
    with ba2.Playback(drive, channels) as p:
        board.refuse_start = True
        with pytest.raises(Ba2Error, match="not open for sending"):
            p.start()
        board.refuse_start = False
        board.id += 1
        with pytest.raises(Ba2Error, match="another program"):
            p.wait(5)
    with ba2.Playback(drive, channels) as p:
        p.start()
    assert board.state == 5 and board.reason == 1          # closed while it was playing


def test_setup_mistakes(board, drive):
    with ba2.open("J4", interface="virtual") as j4:
        with pytest.raises(Ba2Error, match="1 CAN FD frames for J4"):
            ba2.Playback(drive, {1: j4})
        rec = ba2.Recording(drive, leave_out="18FF0001")
        with pytest.raises(Ba2Error, match="for J5, which is not open"):
            ba2.Playback(rec, {1: j4})
    with ba2.open("J4", interface="virtual", listen_only=True) as j4, \
            pytest.raises(Ba2Error, match="listening only"):
        ba2.Playback(drive, {1: j4})


def test_old_firmware(monkeypatch, pair, drive):
    fake = FakeBoard()
    monkeypatch.setattr(control, "_connect", fake.connect)
    monkeypatch.setattr(fake, "_transfer", lambda *a: (_ for _ in ()).throw(OSError(32, "pipe")))
    with pytest.raises(Ba2Error, match="flash a newer one"):
        ba2.Playback(drive, {1: pair[0], 2: pair[1]})


ARGS = ["--interface", "virtual", "--data-bitrate", "2M", "--json"]


def test_command(board, drive, capsys):
    assert main(["play", str(drive), "-d", str(DBC), "--leave-out-ecu", "Engine", *ARGS]) == 0
    about, result = map(json.loads, capsys.readouterr().out.splitlines())
    assert about["left_out"] == {"channel 3": 1, "Engine": 2}
    assert result["complete"] and result["channels"]["J5"]["sent"] == 1
    assert main(["play", str(drive), "--map", "2=J4", "-d", f"J4={DBC}", "--show"]) == 0
    assert "1 frames in 0.000 s (J4: 1)" in capsys.readouterr().out
    board.end = 5, 0
    assert main(["play", str(drive), *ARGS]) == 2
    assert "bus-off" in capsys.readouterr().out
    assert main(["play", str(drive), "--map", "J4", *ARGS]) == 2
    assert main(["play-stop"]) == 0


def test_start_from_another_program(board, drive, tmp_path, monkeypatch, capsys):
    monkeypatch.setenv("BA2_PLAY_DIR", str(tmp_path))
    done = []
    waiting = threading.Thread(target=lambda: done.append(
        main(["play", str(drive), "--wait-for-start", *ARGS])))
    waiting.start()
    try:
        script = Path(play_start.__file__)
        r = subprocess.run([sys.executable, str(script)], capture_output=True, text=True,
                           env={**os.environ, "BA2_PLAY_DIR": str(tmp_path)}, timeout=30)
        answer = json.loads(r.stdout)
        assert r.returncode == 0 and answer["started"] and answer["frames"] == 6
    finally:
        waiting.join(20)
    assert done == [0] and not list(tmp_path.glob("ba2-play-*"))
    capsys.readouterr()
    monkeypatch.setattr(play_start.start, "__defaults__", (None, 0.1))
    assert main(["play-start"]) == 2
    assert "no playback waits" in capsys.readouterr().err


def test_nobody_starts_it(board, drive, tmp_path, monkeypatch, capsys):
    monkeypatch.setenv("BA2_PLAY_DIR", str(tmp_path))
    args = ["play", str(drive), "--wait-for-start", *ARGS]
    assert main([*args, "--start-timeout", "0.3"]) == 2
    assert "nobody started" in capsys.readouterr().out
    # BA2 was reset, or another program has loaded something
    threading.Timer(0.5, lambda: setattr(board, "state", 0)).start()
    begin = time.monotonic()
    assert main(args) == 2 and time.monotonic() - begin < 5
    assert not list(tmp_path.glob("ba2-play-*")) and board.state in (0, 5)
