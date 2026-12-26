"""Version, status, error log and restart, with a pretended board that answers like
usbd_gs_usb.c and health.c."""
import json
import struct
import time

import pytest

import ba2
from ba2 import Ba2Error, control
from ba2.cli import main


def entry(number, part=0, fault=1, action=0, a=0, b=0, count=1, utc=0):
    return struct.pack("<4I4B3I", number, 2, 1500, utc, part, fault, action, 0, a, b, count)


class FakeWay:
    """One BA2 for all connections."""

    def __init__(self):
        self.boots, self.time, self.away, self.lost = 1, None, 0, 0
        self.hyperram_faulty = self.condition = 0
        self.log = [entry(1, 0, 1, 0, 4, 2)]
        self.old_firmware = False

    def connect(self, serial, wait):
        if self.away:
            self.away -= 1
            raise Ba2Error("no BA2 found on USB")
        return self

    def close(self):
        pass

    def transfer(self, kind, request, value, data, length):
        if self.old_firmware:
            raise OSError(32, "Broken pipe")
        if (kind, request) == (0xC0, 0x65):
            return struct.pack("<4sHH16s16sBBH3I32s", b"BA2V", 1, 88, b"0.2.0", b"0123456789ab",
                               0, 1, 0, 1, 2, 3, b"Rev B #1")
        if (kind, request) == (0xC0, 0x66):
            channels = b"".join(struct.pack("<8B11I", 1, 1, 0, 1, 2, 130, 0, 0, 1_000_000, 5_000_000,
                                            10, 20, 0, 0, lost, 0, 0, 0, 0xFFFFFFFF)
                                for lost in (self.lost, 0))
            utc = self.time or 0
            resets = [0] * 11
            resets[5] = self.boots - 1
            return struct.pack(control.Status.FORMAT, b"BA2S", 1, 260, 1000, self.boots, 5, 0, 7000,
                               *resets, len(self.log), utc & 0xFFFFFFFF, utc >> 32, 60, 3300, 3290,
                               3310, 455, 300, 460, 512, 100, 250, 1, 2, 4096, 3, 4, 87808, 0, 0, 0,
                               self.hyperram_faulty, 3, 1, self.condition, 0, 0) + channels
        if (kind, request) == (0xC0, 0x67):
            assert length == 256
            return b"".join(self.log[::-1][value:value + 8])
        if (kind, request, value) == (0x40, 0x68, 0xBA20):
            self.boots, self.away = self.boots + 1, 2
            return b""
        assert (kind, request, len(data)) == (0x40, 0x69, 16)
        self.time = struct.unpack("<QiI", data)[0]
        return b""


@pytest.fixture
def board(monkeypatch):
    way = FakeWay()
    monkeypatch.setattr(control, "_connect", way.connect)
    return way


def test_condition(board):
    assert ba2.status().problems == []
    board.condition = 1
    assert ba2.status().sending_off and not ba2.status().stopped
    board.condition = 2
    s = ba2.status()
    assert s.stopped and not s.sending_off
    assert "PROBLEM: BA2 stopped after a fault" in str(s)


def test_version(board):
    v = ba2.version()
    assert (v.firmware, v.commit, v.modified, v.production) == ("0.2.0", "0123456789ab", False, True)
    assert v.board == "Rev B #1" and v.serial == "00000001-00000002-00000003"
    assert "production build" in str(v)


def test_status(board):
    s = ba2.status()
    assert s.uptime_s == 1.0 and s.reset_reason == "command over USB" and s.time is None
    assert s.supply_mv == (3300, 3290, 3310) and s.temperature == (45.5, 30.0, 46.0)
    assert s.load == 0.512 and s.queue == (1, 2, 4096) and s.buffer == (3, 4, 87808)
    j4 = s.channels["J4"]
    assert j4.state == "passive" and j4.data_bitrate == 5_000_000 and j4.silent_s is None
    assert (j4.received, j4.sent, j4.send_errors) == (10, 20, 130)
    assert s.problems == []
    board.lost, board.hyperram_faulty = 5, 1
    assert ba2.status().problems == ["the HyperRAM is faulty", "J4: 5 frames lost"]


def test_errors(board):
    now = int(time.time())
    board.log += [entry(n, 1, 5, 0, n, 2, 3, now) for n in range(2, 31)]
    board.log[5] = entry(0)                     # cut off by a reset
    log = ba2.errors()
    assert [e.number for e in log] == [n for n in range(1, 31) if n != 6]
    assert str(log[0]) == ("#1 time not set, start 2 + 1.500 s: BA2: was reset "
                           "(program hung: in USB), reported")
    assert "J4: frames lost (30, HyperRAM buffer), 3 times" in str(log[-1])


def test_restart(board):
    s = ba2.restart(timeout=5)
    assert s.boots == 2 and board.away == 0
    assert abs(board.time / 1e6 - time.time()) < 1


def test_board_that_does_not_come_back(board, monkeypatch):
    monkeypatch.setattr(board, "transfer", lambda *a, t=board.transfer:
                        t(*a) if a[1] != 0x68 else b"")
    with pytest.raises(Ba2Error, match="did not restart"):
        ba2.restart(timeout=0.6)


def test_old_firmware(board):
    board.old_firmware = True
    with pytest.raises(Ba2Error, match="flash a newer one"):
        ba2.version()


def test_commands(board, capsys):
    for command in ("version", "status", "errors", "restart"):
        assert main([command]) == 0
        assert capsys.readouterr().out
        assert main([command, "--json"]) == 0
        for line in capsys.readouterr().out.splitlines():
            json.loads(line)
    board.log = []
    assert main(["errors"]) == 0
    assert "no errors" in capsys.readouterr().out


def test_choose():
    two = {"A1": "x", "B2": "y"}
    assert control._choose(two, "b2") == "y"
    with pytest.raises(Ba2Error, match="several"):
        control._choose(two, None)
    with pytest.raises(Ba2Error, match="no BA2 found with serial number C"):
        control._choose(two, "C")
