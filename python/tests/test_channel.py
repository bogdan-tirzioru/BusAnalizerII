import threading
import time

import can
import pytest

import ba2
from ba2 import Ba2Error, Frame, FramesLost, NotAcknowledged, NotReceived
from ba2.channel import Channel


def test_send_and_receive(pair):
    j4, j5 = pair
    sent = j4.send(0x123, b"\x11\x22")
    assert sent == Frame(0x123, b"\x11\x22") and sent.timestamp and sent.channel == "J4"
    got = j5.receive()
    assert got == sent and got.channel == "J5"
    assert j4.receive(0.05) is None          # its own frame is no received frame


def test_kinds_of_frames(pair):
    j4, _ = pair
    assert j4.frame(0x18FF0001).extended
    assert j4.frame(0x123, extended=True).extended
    assert j4.frame(1, bytes(12)) == Frame(1, bytes(12), fd=True, brs=True)
    assert j4.frame(1, b"\1", fd=True, brs=False) == Frame(1, b"\1", fd=True)
    assert j4.frame(1, remote=True).remote
    for wrong in ({"data": bytes(9), "fd": False}, {"data": bytes(10)}, {"extended": False,
                  "message": 0x800}, {"data": b"\1", "remote": True}):
        with pytest.raises(Ba2Error):
            j4.frame(**{"message": 1, **wrong})


def test_signals_by_name(pair):
    j4, j5 = pair
    j4.send("EngineData", {"EngineSpeed": 1000})
    j4.send("EngineData", {"EngineSpeed": 3000})
    frame = j5.wait_for("EngineData", {"EngineSpeed": 3000})
    assert frame.signals["EngineSpeed"] == 3000


def test_not_received_says_what_came(pair):
    j4, j5 = pair
    j4.send(0x700)
    j4.send("EngineData", {"EngineSpeed": 1000})
    with pytest.raises(NotReceived) as e:
        j5.wait_for("EngineData", {"EngineSpeed": 3000}, timeout=0.1)
    for text in ("EngineSpeed = 3000", "EngineSpeed = 1000.0, not 3000", "700 (1x)",
                 "EngineData (1x)"):
        assert text in str(e.value)
    assert isinstance(e.value, AssertionError)


def test_wait_ends_in_time_on_a_busy_bus(pair):
    j4, j5 = pair
    stop = threading.Event()

    def traffic():
        while not stop.is_set():
            j4.send(0x700, confirm=None)
    thread = threading.Thread(target=traffic)
    thread.start()
    start = time.monotonic()
    try:
        with pytest.raises(NotReceived):
            j5.wait_for(0x123, timeout=0.2)
        assert time.monotonic() - start < 1.5
        assert j5.collect(0.05)
    finally:
        stop.set()
        thread.join()


def test_request_ignores_older_answers(pair):
    j4, j5 = pair
    j5.send(0x200, b"\0")

    def answer():
        j5.wait_for(0x100)
        j5.send(0x200, b"\1")
    thread = threading.Thread(target=answer)
    thread.start()
    assert j4.request(0x100, b"", 0x200).data == b"\1"
    thread.join()
    with pytest.raises(NotReceived):
        j4.request(0x100, b"", 0x200, timeout=0.1)


def test_send_all_keeps_the_order(pair):
    j4, j5 = pair
    frames = [j4.frame(n % 0x800, n.to_bytes(4, "big")) for n in range(1000)]
    assert j4.send_all(frames) == frames
    assert [j5.receive() for _ in frames] == frames


def test_wrong_use(pair):
    j4, _ = pair
    with pytest.raises(Ba2Error, match="name of the message"):
        j4.send(0x100, {"EngineSpeed": 1})
    with pytest.raises(Ba2Error, match="give signal values"):
        j4.send("EngineData", b"\1")
    with pytest.raises(Ba2Error, match="Did you mean"):
        j4.wait_for("EngineDate")
    with ba2.open("J4", interface="virtual") as classic:
        with pytest.raises(Ba2Error, match="classic CAN"):
            classic.send(1, bytes(12))
        with pytest.raises(Ba2Error, match="database="):
            classic.send("EngineData")
    with pytest.raises(Ba2Error, match="closed"):
        classic.receive()
    with ba2.open("J4", interface="virtual", listen_only=True) as silent:
        with pytest.raises(Ba2Error, match="listen_only"):
            silent.send(1)
    with pytest.raises(Ba2Error, match="unknown channel"):
        ba2.open("J6", interface="virtual")
    with pytest.raises(Ba2Error, match="bit rate"):
        ba2.open("J4", interface="virtual", bitrate=1_234_567)


class FakeBus:
    """A bus whose confirmations and errors the test decides."""

    def __init__(self):
        self.queue, self.sent, self.full, self.broken = [], [], False, None

    def send(self, m, timeout=None):
        if self.full:
            raise can.CanOperationError("Transmit buffer full")
        self.sent.append(m)

    def recv(self, timeout):
        if self.broken:
            raise self.broken
        if not self.queue:
            time.sleep(0.005)
            return None
        return self.queue.pop(0)

    def confirm(self):
        m = self.sent.pop(0)
        m.is_rx = False
        self.queue.append(m)

    def shutdown(self):
        pass


@pytest.fixture
def fake():
    bus = FakeBus()
    with Channel(bus, "J4") as channel:
        yield bus, channel


def test_no_acknowledge(fake):
    bus, channel = fake
    with pytest.raises(NotAcknowledged, match="0.05 s.*no other node"):
        channel.send(1, confirm=0.05)
    bus.full = True
    with pytest.raises(NotAcknowledged, match="1 wait"):
        channel.send(2, confirm=0.05)
    # The first one gets through later. That confirms neither 2 nor 3.
    bus.full = False
    bus.confirm()
    with pytest.raises(NotAcknowledged):
        channel.send(3, confirm=0.05)
    assert channel.receive(0) is None


def test_lost_connection(fake):
    bus, channel = fake
    bus.broken = OSError("unplugged")
    for call in (channel.receive, lambda: channel.send(1), lambda: channel.wait_for(1)):
        with pytest.raises(Ba2Error, match="unplugged"):
            call()


def test_stopped_after_a_fault(fake):
    bus, channel = fake
    bus.queue += [frame(5), error(0x240, 0xBA)]
    assert channel.receive().id == 5         # what came before still counts
    for _ in range(2):
        with pytest.raises(Ba2Error, match="J4: BA2 stopped after a fault.*ba2 restart"):
            channel.receive()
        bus.broken = OSError("unplugged")    # by the restart: not the cause
        time.sleep(0.05)


def error(can_id, *data):
    return can.Message(arbitration_id=can_id, data=bytes(data).ljust(8, b"\0"),
                       is_error_frame=True)


def frame(n):
    return can.Message(arbitration_id=n, is_extended_id=False)


def test_bus_errors_and_states(fake):
    bus, channel = fake
    bus.queue += [error(0x288, 0, 0, 4), error(0x204, 0, 0x08, 0, 0, 0, 0, 96),
                  error(0x204, 0, 0x20, 0, 0, 0, 0, 128), error(0x240), error(0x300), frame(5)]
    assert channel.receive().id == 5         # no error frame among the received ones
    assert channel.bus_errors == 1 and channel.last_bus_error == "stuff error"
    assert channel.states == {"warning": 1, "passive": 1, "bus-off": 1, "active": 1}
    assert channel.state == "active" and channel.lost == 0


def test_bus_state_in_the_message(fake):
    bus, channel = fake
    bus.queue += [error(0x2A8, 0, 0, 0x80, 0x19), error(0x204, 0, 0x20)]
    with pytest.raises(NotAcknowledged, match="state is passive.*1 bus errors.*acknowledge error"):
        channel.send(1, confirm=0.3)


LOST_3 = (0x200, 0, 0, 3)
OF_THE_LINUX_DRIVER = (0x04, 0, 0x01)        # it adds its own frame for each of BA2


def test_lost_frames_are_told_at_their_place(fake):
    bus, channel = fake
    bus.queue += [frame(1), error(*LOST_3), error(*OF_THE_LINUX_DRIVER), frame(2)]
    assert channel.receive().id == 1
    with pytest.raises(FramesLost, match="J4: BA2 lost 3") as e:
        channel.receive()
    assert e.value.count == 3 == channel.lost
    assert channel.receive().id == 2         # once, then it goes on
    bus.queue += [frame(1), error(*LOST_3), frame(2)]
    with pytest.raises(FramesLost):
        channel.wait_for(2)


def test_frames_lost_in_the_pc():
    bus = FakeBus()
    waiting = [0, 7, 0]
    bus.take_lost = lambda: waiting.pop(0)
    with Channel(bus, "J4") as channel:
        bus.queue += [frame(1), frame(2), frame(3)]
        assert channel.receive().id == 1
        with pytest.raises(FramesLost, match="J4: the PC was too busy and lost 7"):
            channel.receive()
        assert [channel.receive().id for _ in range(2)] == [2, 3] and channel.lost == 7


def test_loss_can_be_allowed():
    bus = FakeBus()
    with Channel(bus, "J4", allow_loss=True) as channel:
        bus.queue += [frame(1), error(*LOST_3), frame(2)]
        assert [channel.receive().id for _ in range(2)] == [1, 2]
        assert channel.lost == 3


def test_bus_load(pair):
    j4, j5 = pair
    stop = threading.Event()

    def traffic():
        while not stop.is_set():
            j4.send(0x555, b"\x55" * 8, confirm=None)       # 112 us at 1 Mbit/s
            time.sleep(0.01)
    assert j5.load(0.1) == 0
    thread = threading.Thread(target=traffic)
    thread.start()
    try:
        assert 0.003 < j5.load(0.5) < 0.0115
        assert 0.003 < j4.load(0.5) < 0.0115                 # its own frames count too
    finally:
        stop.set()
        thread.join()


def test_bus_load_counts_the_time_on_the_bus():
    """Frames that waited in the PC come all at once, and the last ones late."""
    bus = FakeBus()
    with Channel(bus, "J4", exact_times=True) as channel:
        clock = time.monotonic() - 1000      # BA2's own clock

        def traffic(n):                      # 112 us each, every 224 us: 50 %
            return can.Message(arbitration_id=0x555, is_extended_id=False, data=b"\x55" * 8,
                               timestamp=n * 224e-6)
        n = int((time.monotonic() - clock) / 224e-6) - 2000                     # 0.45 s wait already

        def recv(timeout):
            nonlocal n
            if n * 224e-6 > time.monotonic() - clock:
                time.sleep(0.001)
                return None
            n += 1
            return traffic(n - 1)
        bus.recv = recv
        assert channel.load(0.5) == pytest.approx(0.5, abs=0.02)


def test_nobody_reads(fake, monkeypatch):
    bus, channel = fake
    monkeypatch.setattr("ba2.channel.MAX_WAITING", 3)
    bus.queue += [can.Message(arbitration_id=n, is_extended_id=False) for n in range(4)]
    time.sleep(0.2)
    assert [channel.receive().id for _ in range(3)] == [0, 1, 2]
    with pytest.raises(Ba2Error, match="nobody reads"):
        channel.receive()
