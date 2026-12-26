import json
import os
from types import SimpleNamespace

import pytest
from conftest import EXAMPLES
from fake_ba1 import FakeBa1, build

import ba2
from ba2 import Ba2Error, NotReceived
from ba2.cli import main

SETUP = ["stop", "can fd 1m 2m", "ecu clear"]


def use(monkeypatch, board):
    monkeypatch.setenv("BA1_PORT", "fake")
    monkeypatch.setattr("ba2.ecu.serial.Serial", board)
    return board


@pytest.fixture
def ba1(monkeypatch):
    return use(monkeypatch, FakeBa1())


@pytest.fixture(params=["network.dbc", "network.arxml"])
def ecu(ba1, request):
    with ba2.EmulatedEcu(EXAMPLES / request.param, data_bitrate=2_000_000) as ecu:
        yield ecu


def engine(ecu):
    ecu.copy("EngineData", "EngineSpeed", "EngineStatus", "MeasuredSpeed")
    ecu.set_when("EngineData", "EngineSpeed", ">", 0, "EngineStatus", "State", "Running")
    ecu.set_when("EngineData", "EngineSpeed", "=", 0, "EngineStatus", "State", "Off")
    ecu.answer("EngineData", "EngineStatus", delay=0.005)
    ecu.send_every("EngineLog", 0.02, counter="Counter")


def test_commands(ecu, ba1):
    engine(ecu)
    ecu.message("EngineStatus", {"State": "Starting", "MeasuredSpeed": 1000})
    ecu.answer("EngineData", "EngineLog", when=("Torque", "<=", -10))
    ecu.start()
    ecu.missing("EngineStatus", 2)
    ecu.late("EngineStatus", 0.25)
    ecu.wrong("EngineStatus", "MeasuredSpeed", 100, times=1)
    ecu.no_fault("EngineStatus")
    ecu.send_every("EngineLog", None)
    ecu.restart(1.5)
    ecu.close()
    assert ba1.commands == SETUP + [
        "ecu msg 0 200 classic 00000000",
        "ecu copy 100 0|16@1+ 0 8|16@1+",
        "ecu set 100 0|16@1+ > 0 0 0|2@1+ 2",
        "ecu set 100 0|16@1+ = 0 0 0|2@1+ 0",
        "ecu answer 100 0 5000us",
        "ecu msg 1 18ff0001x brs " + "00" * 64,
        "ecu counter 1 7|16@0+",
        "ecu cycle 1 20000us",
        "ecu msg 0 200 classic 01a00f00",
        "ecu answer 100 1 0us 32|16@1- <= -20",
        "ecu start",
        "ecu fault 0 missing 2",
        "ecu fault 0 late 250000us",
        "ecu fault 0 wrong 8|16@1+ 400 1",
        "ecu fault 0 off",
        "ecu cycle 1 off",
        "ecu restart 1500000us",
        "ecu stop",
    ]
    assert ba1.closed


@pytest.mark.parametrize("call, text", [
    (lambda e: e.answer("EngineDate", "EngineStatus"), "Did you mean EngineData"),
    (lambda e: e.answer("EngineData", "EngineStatus", 61), "0 to 60 s"),
    (lambda e: e.answer("EngineData", "EngineStatus", when=("Gear", "==", 1)), "comparison =="),
    (lambda e: e.answer("EngineData", "EngineStatus", when=("EngineSpeed", ">", 0.1)), "steps of 0.25"),
    (lambda e: e.copy("EngineData", "CoolantTemp", "EngineStatus", "MeasuredSpeed"), "scaling"),
    (lambda e: e.wrong("EngineStatus", "State", "Broken"), "Off, Starting, Running, Fault"),
])
def test_wrong_use(ecu, ba1, call, text):
    with pytest.raises(Ba2Error, match=text):
        call(ecu)


def test_negative_factor_turns_the_comparison_round(tmp_path, ba1):
    file = tmp_path / "x.dbc"
    file.write_text('VERSION ""\nBS_:\nBU_: A\n'
                    'BO_ 1 In: 1 A\n SG_ S : 0|8@1+ (-2,100) [-410|100] "" A\n'
                    'BO_ 2 Out: 1 A\n SG_ T : 0|8@1+ (1,0) [0|255] "" A\n')
    with ba2.EmulatedEcu(file) as ecu:
        ecu.answer("In", "Out", when=("S", ">", 80))
    assert ba1.commands == ["stop", "can classic 1m", "ecu clear", "ecu msg 0 2 classic 00",
                            "ecu answer 1 0 0us 0|8@1+ < 10", "ecu stop"]


def test_can_fd_message_on_a_classic_bus(ba1):
    with ba2.EmulatedEcu(EXAMPLES / "network.dbc", bitrate=500_000) as ecu:
        with pytest.raises(Ba2Error, match="data_bitrate="):
            ecu.send_every("EngineLog", 0.1)
    with pytest.raises(Ba2Error, match="125k"):
        ba2.EmulatedEcu(EXAMPLES / "network.dbc", bitrate=800_000)


@pytest.mark.parametrize("command, reply, text", [
    ("ecu clear", "Unknown command. Type ? for help.", "firmware with the emulated ECU"),
    ("ecu clear", "ECU invalid: because", "refused 'ecu clear': ECU invalid: because"),
    ("can", "CAN command failed", "CAN command failed"),
])
def test_ba1_refuses(monkeypatch, command, reply, text):
    board = use(monkeypatch, FakeBa1(refuse=(command, reply)))
    with pytest.raises(Ba2Error, match=text):
        ba2.EmulatedEcu(EXAMPLES / "network.dbc")
    assert board.closed


def test_finding_ba1(monkeypatch):
    ports = []
    monkeypatch.delenv("BA1_PORT", raising=False)
    monkeypatch.setattr("ba2.ecu.list_ports.comports", lambda: ports)

    def port(device, pid, product):
        ports.append(SimpleNamespace(device=device, vid=0x1209, pid=pid, product=product))

    port("COM1", 0x2323, None)
    port("COM2", 1, "Something else")
    with pytest.raises(Ba2Error, match="no BA1 found"):
        ba2.ecu.find_ba1()
    port("COM3", 1, None)                       # Windows
    assert ba2.ecu.find_ba1() == "COM3"
    port("COM4", 1, "BusAnalizer CAN generator")
    with pytest.raises(Ba2Error, match="COM3, COM4"):
        ba2.ecu.find_ba1()


def test_command_line(ba1, capsys):
    assert main(["ecu", "fault", "0", "missing", "--json"]) == 0
    assert ba1.commands == ["ecu fault 0 missing"]
    assert json.loads(capsys.readouterr().out) == {"reply": "ECU OK"}


# ---- with the C code of the firmware

@pytest.fixture
def firmware(monkeypatch, tmp_path):
    repository = os.environ.get("BA1_REPO")
    if not repository:
        pytest.skip("BA1_REPO is not set (folder of the BusAnalizer repository)")
    return use(monkeypatch, FakeBa1(build(repository, tmp_path)))


@pytest.mark.parametrize("file", ["network.dbc", "network.arxml"])
def test_with_the_firmware_code(firmware, file):
    settings = {"database": EXAMPLES / file, "data_bitrate": 2_000_000}
    with ba2.EmulatedEcu(**settings) as ecu, \
            ba2.open("J4", interface="virtual", **settings) as j4:
        engine(ecu)
        ecu.start()
        answer = j4.request("EngineData", {"EngineSpeed": 3000}, "EngineStatus")
        assert answer.signals == {"State": "Running", "MeasuredSpeed": 3000}

        log = [f.signals["Counter"] for f in j4.collect(0.3) if f.name == "EngineLog"]
        assert len(log) > 5 and log == list(range(log[0], log[0] + len(log)))

        ecu.wrong("EngineStatus", "State", "Fault", times=1)
        j4.request("EngineData", {"EngineSpeed": 1}, "EngineStatus", {"State": "Fault"})
        ecu.missing("EngineStatus", times=1)
        with pytest.raises(NotReceived):
            j4.request("EngineData", {"EngineSpeed": 1}, "EngineStatus", timeout=0.1)
        ecu.late("EngineStatus", 0.2)
        with pytest.raises(NotReceived):
            j4.request("EngineData", {"EngineSpeed": 1}, "EngineStatus", timeout=0.1)
        j4.wait_for("EngineStatus", {"State": "Running"})
        ecu.no_fault("EngineStatus")

        ecu.restart(0.2)
        assert j4.collect(0.1) == []
        assert j4.wait_for("EngineLog").signals["Counter"] == 0
        status = ecu.status()
        assert (status["state"], status["restarts"], status["faults"]) == ("RUNNING", 1, 3)
