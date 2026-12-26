"""The SocketCAN way: settings with a pretended /sys and `ip`, frames on vcan0."""
import json
import os
import shutil
import socket
import stat
import struct
import subprocess
import sys
import time

import can
import pytest
from conftest import linux_only

import ba2
from ba2 import Ba2Error, Frame, linux
from ba2.channel import Channel
from ba2.check import compare, make_frames
from ba2.timing import Timing

pytestmark = linux_only

IP = '''#!{python}
import json, os, sys
state = os.environ["FAKE_IP_STATE"]
args = sys.argv[1:]
if "-json" in args:
    print(json.dumps([json.load(open(state))]))
elif os.environ.get("FAKE_IP_FAILS"):
    sys.exit("RTNETLINK answers: Operation not permitted")
else:
    open(state + ".log", "a").write(" ".join(args) + "\\n")
'''


@pytest.fixture
def pc(tmp_path, monkeypatch):
    """A PC with one BA2: can3 = J4, can2 = J5, and other interfaces."""
    net = tmp_path / "net"
    net.mkdir()

    def add(usb, name, dev_id, product="BusAnalyzerII gs_usb CAN FD", power="500mA"):
        folder = tmp_path / "usb" / usb
        (folder / f"{usb}:1.0").mkdir(parents=True, exist_ok=True)
        for file, text in (("product", product), ("serial", f"SN{usb}"), ("bMaxPower", power)):
            (folder / file).write_text(text + "\n")
        (net / name).mkdir()
        (net / name / "type").write_text("280\n")
        (net / name / "dev_id").write_text(dev_id + "\n")
        (net / name / "device").symlink_to(folder / f"{usb}:1.0")

    add("1-1", "can3", "0x0")
    add("1-1", "can2", "0x1")
    add("1-2", "can0", "0x0", product="USB Test")
    (net / "eth0").mkdir()
    (net / "eth0" / "type").write_text("1\n")
    monkeypatch.setattr(linux, "SYS_NET", str(net))
    monkeypatch.setattr(linux, "PROC_CAN", str(tmp_path))

    ip = tmp_path / "ip"
    ip.write_text(IP.format(python=sys.executable))
    ip.chmod(ip.stat().st_mode | stat.S_IXUSR)
    monkeypatch.setenv("PATH", f"{tmp_path}{os.pathsep}{os.environ['PATH']}")
    monkeypatch.setenv("BA2_IP_CMD", str(ip))
    monkeypatch.setenv("FAKE_IP_STATE", str(tmp_path / "state"))
    monkeypatch.delenv("BA2_INTERFACE", raising=False)

    class Bus:
        class socket:
            setsockopt = staticmethod(lambda *a: None)
        recv = staticmethod(lambda timeout: None)
        shutdown = staticmethod(lambda: None)
    opened = []
    monkeypatch.setattr(linux, "_count_lost_frames", lambda bus: None)
    monkeypatch.setattr(can, "Bus", lambda **k: opened.append(k) or Bus)

    class Pc:
        add_ba2 = staticmethod(add)
        buses = opened
        set_state = staticmethod(lambda **k: (tmp_path / "state").write_text(json.dumps(k)))

        @staticmethod
        def set_user(name):
            (tmp_path / "rcvlist_all").write_text(
                "\nreceive list 'rx_all':\n  device   can_id   can_mask  function  userdata\n"
                f"   {name}     000    00000000  00000000  00000000  0  raw\n")

        @staticmethod
        def commands():
            log = tmp_path / "state.log"
            return log.read_text().splitlines() if log.exists() else []
    Pc.set_state(flags=[])
    return Pc


def test_finds_ba2_only(pc):
    assert ba2.devices() == [ba2.Device("SN1-1", "socketcan", {"J4": "can3", "J5": "can2"}, True)]


def test_sets_the_bit_rate(pc):
    with ba2.open("J5", data_bitrate=5_000_000):
        assert pc.commands() == [
            "link set dev can2 down",
            "link set dev can2 type can bitrate 1000000 sample-point 0.875 sjw 10 dbitrate 5000000 "
            "dsample-point 0.813 dsjw 3 fd on listen-only off berr-reporting on",
            "link set dev can2 up"]
    assert pc.commands()[3:] == ["link set dev can2 down"]
    assert pc.buses == [{"interface": "socketcan", "channel": "can2", "fd": True,
                         "receive_own_messages": True}]


def test_leaves_the_right_settings_alone(pc):
    timing = {"bitrate": 1000000, "sample_point": "0.875", "tq": 12, "prop_seg": 34,
              "phase_seg1": 35, "phase_seg2": 10, "sjw": 10, "brp": 1}
    pc.set_state(flags=["NOARP", "UP"], linkinfo={"info_kind": "can", "info_data": {
        "ctrlmode": ["LISTEN-ONLY"], "state": "ERROR-ACTIVE", "bittiming": timing}})
    ba2.open("J4", listen_only=True).close()
    assert pc.commands() == []
    ba2.open("J4").close()              # listen-only is not what we want now
    assert len(pc.commands()) == 4


def test_other_programs_are_not_cut_off(pc):
    pc.set_user("can3")
    pc.set_state(flags=["UP"])
    with pytest.raises(Ba2Error, match="can3 is in use with other settings"):
        ba2.open("J4")
    assert pc.commands() == []
    pc.set_state(flags=[])
    ba2.open("J4").close()                  # the other program still reads
    assert pc.commands()[-1] == "link set dev can3 up"
    ba2.open("J5").close()                  # nobody else here
    assert pc.commands()[-1] == "link set dev can2 down"


def test_ba2_is_gone_at_the_end(pc, monkeypatch):
    j4, j5 = ba2.open("J4"), ba2.open("J5")
    monkeypatch.setenv("FAKE_IP_FAILS", "1")
    with pytest.raises(Ba2Error, match="can't set the bit rate"):
        j5.close()                      # it is there, so this is another fault
    shutil.rmtree(os.path.join(linux.SYS_NET, "can3"))
    j4.close()


def test_says_what_to_do_without_rights(pc, monkeypatch):
    monkeypatch.setenv("FAKE_IP_FAILS", "1")
    with pytest.raises(Ba2Error, match="not permitted") as e:
        ba2.open("J4")
    assert "sudo ip link set dev can3 type can bitrate 1000000" in str(e.value)


def test_firmware_that_only_listens(pc):
    pc.add_ba2("1-3", "can5", "0x0", power="100mA")
    with pytest.raises(Ba2Error, match="serial="):
        ba2.open("J4")
    with pytest.raises(Ba2Error, match="only listen"):
        ba2.open("J4", serial="SN1-3")
    ba2.open("J4", serial="SN1-3", listen_only=True).close()
    with pytest.raises(Ba2Error, match="no BA2 with J5 and serial number SN1-3"):
        ba2.open("J5", serial="SN1-3")


def test_data_rate_settings_are_compared():
    t = Timing(1_000_000, 2_000_000)
    info = {"ctrlmode": ["FD", "TDC-AUTO"],
            "bittiming": {"bitrate": 1000000, "phase_seg2": 10, "sjw": 10, "brp": 1},
            "data_bittiming": {"bitrate": 2000000, "phase_seg2": 8, "sjw": 4, "brp": 1}}
    assert t.is_set(info, False)
    assert not t.is_set(info, True)
    assert not Timing(1_000_000, 5_000_000).is_set(info, False)
    assert not Timing(1_000_000).is_set(info, False)


def test_times_of_ba2(pc, monkeypatch):
    used = []
    monkeypatch.setattr(linux, "_use_exact_times", used.append)
    with ba2.open("J4") as j4:
        assert not j4.exact_times and used == []
    monkeypatch.setattr(linux, "has_exact_times", lambda name: name == "can3")
    with ba2.open("J4") as j4:
        assert j4.exact_times and used == [j4.bus]


def test_an_interface_without_times():
    assert linux.has_exact_times("lo") is False
    assert linux.has_exact_times("nothing") is False


def test_the_time_of_ba2_counts():
    def both(*times):
        return [(socket.SOL_SOCKET, linux.SO_TIMESTAMPING, struct.pack("@6l", *times))]

    def one(*time):
        return [(socket.SOL_SOCKET, linux.SO_TIMESTAMPNS, struct.pack("@2l", *time))]
    assert linux._exact_time(both(100, 7, 0, 0, 99, 5000)) == one(99, 5000)
    assert linux._exact_time(both(100, 7, 0, 0, 0, 0)) == one(100, 7)
    assert linux._exact_time(one(100, 7)) == one(100, 7)
    assert linux._exact_time([]) == []


@pytest.mark.skipif(not os.path.exists("/sys/class/net/vcan0"), reason="needs vcan0")
def test_frames_that_linux_drops_are_counted():
    with can.Bus(interface="socketcan", channel="vcan0") as sender, \
            can.Bus(interface="socketcan", channel="vcan0") as bus:
        linux._count_lost_frames(bus)
        bus.socket.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 20_000)
        for n in range(1000):
            sender.send(can.Message(arbitration_id=n, is_extended_id=False), timeout=1)
        got = lost = 0
        while bus.recv(0.1):
            got, lost = got + 1, lost + bus.take_lost()
        assert 0 < got < 1000 and lost == 0      # those that fitted came before the gap
        sender.send(can.Message(arbitration_id=1), timeout=1)
        assert bus.recv(1) and got + bus.take_lost() == 1000 and bus.take_lost() == 0


@pytest.mark.skipif(not os.path.exists("/sys/class/net/vcan0"), reason="needs vcan0")
@pytest.mark.parametrize("exact", [False, True])
def test_real_socketcan(exact):
    """Two channels through the CAN sockets of Linux."""
    subprocess.run(["ip", "link", "show", "vcan0"], check=True)

    def channel(name):
        bus = can.Bus(interface="socketcan", channel="vcan0", fd=True, receive_own_messages=True)
        linux._count_lost_frames(bus)
        if exact:       # vcan0 has no times of its own, so those of Linux must come
            linux._use_exact_times(bus)
        return Channel(bus, name, fd=True)
    assert not linux._in_use("vcan0")
    with channel("J4") as j4, channel("J5") as j5:
        assert linux._in_use("vcan0")
        frames = make_frames("J4", 2000, True)
        assert compare("confirmed", frames, j4.send_all(frames)) == []
        assert compare("received", frames, [j5.receive() for _ in frames]) == []
        assert j4.receive(0.05) is None
        assert abs(j5.send(0x200, b"\1").timestamp - time.time()) < 1
        assert j4.receive() == Frame(0x200, b"\1")
