"""The USB way (Windows) through python-can-gs-usb-fd, with a pretended BA2 that
checks requests like the firmware does (usbd_gs_usb.c, can_sniffer.c)."""
import array
import queue
import struct
from types import SimpleNamespace

import pytest
import usb.core
import usb.util
from python_can_gs_usb_fd import device

import ba2
from ba2 import Ba2Error, NotAcknowledged
from ba2.check import BIT_RATES, check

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
            else:
                stall(request in (4, 11) and value < 2)
                raw = struct.pack("<10I", 0x501, 80_000_000, 1, 256, 1, 128, 128, 1, 512, 1)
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
        self.to_pc.put(data)
        self.to_pc.put(struct.pack("<IIBBBB", RECEIVED, can_id, dlc, other, flags, 0) + data[12:])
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
    assert board.timing == {(0, 1): 1e6, (1, 1): 1e6, (0, 10): 5e6, (1, 10): 5e6}
    assert board.mode == {0: None, 1: None}          # closed: off the bus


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
