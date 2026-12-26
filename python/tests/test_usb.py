"""The USB way (Windows) through python-can-gs-usb-fd, with a pretended BA2 that
checks requests like the firmware does (usbd_gs_usb.c, can_sniffer.c)."""
import array
import queue
import struct
import time
from types import SimpleNamespace

import pytest
import usb.core
import usb.util
from python_can_gs_usb_fd import device

import ba2
from ba2 import Ba2Error, NotAcknowledged
from ba2.check import BIT_RATES, check
from ba2.usb import _Clock, _now

RECEIVED = 0xFFFFFFFF


class FakeBoard:
    """Two channels on one bus."""

    idVendor, idProduct, product = 0x1209, 0x2323, "BusAnalyzerII gs_usb CAN FD"
    serial_number, bus, address = "SN1", 1, 2

    def __init__(self):
        self.to_pc = queue.Queue()
        self.timing = {}
        self.mode = {0: None, 1: None}       # flags of a running channel
        self.can_send = True
        self.has_times = True
        self.start = time.time() - 4294.8        # its 32 bits run over soon

    def time_us(self):
        return round((time.time() - self.start) * 1e6) & 0xFFFFFFFF

    def is_kernel_driver_active(self, interface):
        return False

    def get_active_configuration(self):
        bulk = usb.util.ENDPOINT_TYPE_BULK
        ends = [SimpleNamespace(bEndpointAddress=a, bmAttributes=bulk) for a in (0x01, 0x81)]

        class Interface(list):
            bInterfaceNumber, bInterfaceClass = 0, 0xFF
            bInterfaceSubClass = bInterfaceProtocol = 0

        class Configuration(dict):
            def __iter__(self):
                return iter(self.values())
        return Configuration({(0, 0): Interface(ends)})

    def ctrl_transfer(self, kind, request, value, index, data, timeout):
        def stall(ok):
            if not ok:
                raise usb.core.USBError("pipe error")
        stall(index == 0)
        if kind == 0xC1:
            if request == 5:
                stall(value == 1)
                raw = struct.pack("<3xBII", 1, 2, 2)
            elif request == 6:
                stall(self.has_times)
                raw = struct.pack("<I", self.time_us())
            else:
                stall(request in (4, 11) and value < 2)
                raw = struct.pack("<10I", 0x511 if self.has_times else 0x501, 80_000_000, 1, 256, 1, 128, 128, 1, 512, 1)
                if request == 11:
                    raw += struct.pack("<8I", 1, 32, 1, 16, 16, 1, 32, 1)
            return array.array("B", raw[:data])
        stall(kind == 0x41 and value < 2)
        if request == 0:
            stall(value == 1 and data == struct.pack("<I", 0xBEEF))
        elif request in (1, 10):
            prop, seg1, seg2, sjw, brp = struct.unpack("<5I", data)
            limit = (256, 128, 512) if request == 1 else (32, 16, 32)
            assert prop + seg1 <= limit[0] and sjw <= seg2 <= limit[1] and brp <= limit[2]
            self.timing[value, request] = 80_000_000 / brp / (1 + prop + seg1 + seg2)
        else:
            stall(request == 2)
            start, flags = struct.unpack("<II", data)
            # A refused start looks fine to the PC.
            allowed = not flags & 0xE and (self.can_send or flags & 1)
            self.mode[value] = flags if start and allowed else None
        return len(data)

    def write(self, endpoint, data, timeout):
        assert endpoint == 0x01
        echo, can_id, dlc, channel, flags, _ = struct.unpack_from("<IIBBBB", data)
        mode = self.mode[channel]
        assert len(data) == (76 if flags & 2 else 20)
        if mode is None or mode & 1:
            return len(data)
        assert mode & 0x100 or not flags & 2
        other = 1 - channel
        if self.mode[other] is None or self.mode[other] & 1:
            return len(data)                 # nobody acknowledges
        now = struct.pack("<I", self.time_us())
        self.to_pc.put(data + (now if mode & 0x10 else b""))
        self.to_pc.put(struct.pack("<IIBBBB", RECEIVED, can_id, dlc, other, flags, 0) + data[12:]
                       + (now if self.mode[other] & 0x10 else b""))
        return len(data)

    def read(self, endpoint, size, timeout):
        assert endpoint == 0x81
        try:
            return array.array("B", self.to_pc.get(timeout=timeout / 1000))
        except queue.Empty:
            raise usb.core.USBTimeoutError("timeout") from None


@pytest.fixture
def board(monkeypatch):
    board = FakeBoard()
    other = SimpleNamespace(idVendor=0x1D50, idProduct=0x606F, product="candleLight")
    ports = [device.PortRef("SN1", 0, board), device.PortRef("SN0", 0, other)]
    monkeypatch.setattr(device, "find_ports", lambda: ports)
    monkeypatch.setattr(usb.util, "claim_interface", lambda *a: None)
    monkeypatch.setattr(usb.util, "release_interface", lambda *a: None)
    monkeypatch.setattr(usb.util, "dispose_resources", lambda *a: None)
    return board


def test_finds_ba2_only(board):
    assert ba2.devices("usb") == [ba2.Device("SN1", "usb", {"J4": "SN1@0", "J5": "SN1@1"})]


def test_check_at_all_bit_rates(board):
    results = list(check(200, interface="usb"))
    assert [str(r) for r in results if not r.ok] == []
    assert len(results) == 3 * len(BIT_RATES)
    assert all(r.time_error_us == 0 for r in results)
    assert board.timing == {(0, 1): 1e6, (1, 1): 1e6, (0, 10): 5e6, (1, 10): 5e6}
    assert board.mode == {0: None, 1: None}          # closed: off the bus


def test_times_of_ba2(board):
    with ba2.open("J4", interface="usb") as j4, ba2.open("J5", interface="usb") as j5:
        assert j4.exact_times and j5.exact_times
        sent = j4.send(1)
        assert j5.receive().timestamp == sent.timestamp
        assert abs(sent.timestamp - time.time()) < 0.5
        assert j4.bus._dev._clock is j5.bus._dev._clock


@pytest.mark.parametrize("name", ["J4", "J5"])
def test_in_use_by_another_program(board, monkeypatch, name):
    refused = []

    def claim(*a):
        if len(refused) < limit:
            refused.append(a)
            raise usb.core.USBError("access denied")
    monkeypatch.setattr(usb.util, "claim_interface", claim)
    limit = 3
    with ba2.open(name, interface="usb"):        # it is ending, so trying again helps
        assert len(refused) == 3
    limit = 10 ** 6
    monkeypatch.setattr(ba2.usb, "BUSY_S", 0.1)
    with pytest.raises(Ba2Error, match="in use by another program"):
        ba2.open(name, interface="usb")


def test_starts_clean(board):
    """A program was killed: its channel is still on, and a frame waits."""
    board.mode[1] = 0x10
    board.to_pc.put(struct.pack("<IIBBBB", RECEIVED, 0x77, 1, 0, 0, 0) + bytes(12))
    with ba2.open("J4", interface="usb") as j4:
        assert board.mode[1] is None
        assert j4.receive(0.2) is None


def test_firmware_without_times(board):
    board.has_times = False
    results = list(check(50, [(1_000_000, 2_000_000)], interface="usb"))
    assert all(r.ok and r.time_error_us is None for r in results)
    with ba2.open("J4", interface="usb") as j4:
        assert not j4.exact_times


def test_check_notices_wrong_times(board):
    put = board.to_pc.put

    def late(data):                      # J5 gives a time 20 us too late
        if data[9] == 1:
            data = data[:-4] + struct.pack("<I", struct.unpack("<I", data[-4:])[0] + 20)
        put(data)
    board.to_pc.put = late
    result = next(check(20, [(1_000_000, None)], interface="usb"))
    assert not result.ok and "differ by 20.0 us" in result.problems[0]


def test_clock_runs_over():
    class Board:
        us = 2 ** 32 - 100

        def ctrl_in(self, request, length):
            assert (request, length) == (6, 4)
            return struct.pack("<I", self.us)
    now = time.time()
    clock = _Clock(Board())
    start = clock(2 ** 32 - 100, now)
    assert abs(start - now) < 0.1
    # J4 and J5 are not in order, and then nothing comes for a week.
    for us, expected in ((50, 150), (2 ** 32 - 10, 90), (60, 160)):
        assert clock(us, now) - start == pytest.approx(expected / 1e6, abs=1e-6)
    week = 7 * 86400
    us = (2 ** 32 - 100 + week * 1_000_000) % 2 ** 32
    assert clock(us, now + week + 20) - start == pytest.approx(week, abs=1e-5)


def test_nobody_acknowledges(board):
    with ba2.open("J4", interface="usb") as j4:
        with pytest.raises(NotAcknowledged):
            j4.send(1, confirm=0.1)


def test_firmware_that_only_listens(board):
    board.can_send = False
    with ba2.open("J4", interface="usb") as j4, ba2.open("J5", interface="usb"):
        with pytest.raises(NotAcknowledged, match="firmware that can't send"):
            j4.send(1, confirm=0.1)


def test_unplugged(board):
    with ba2.open("J4", interface="usb") as j4:
        def read(*a):
            raise usb.core.USBError("no such device")
        board.read = read
        with pytest.raises(Ba2Error, match="lost the connection"):
            for _ in range(20):
                j4.receive(0.1)


def test_channel_is_in_use(board):
    with ba2.open("J4", interface="usb"):
        with pytest.raises(Ba2Error, match="already open"):
            ba2.open("J4", interface="usb")


def test_time_of_the_pc_has_no_steps():
    assert abs(_now() - time.time()) < 0.1
    start, seen = time.perf_counter(), set()
    while time.perf_counter() - start < 0.05:
        seen.add(_now())
    assert len(seen) > 100          # steps of 16 ms would give 4
