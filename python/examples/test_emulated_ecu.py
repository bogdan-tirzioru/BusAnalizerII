"""Example: BA2 at J4 tests an ECU that the BA1 board emulates. J5 stays closed,
so BA1 is the only other node on the bus.

    pytest examples/test_emulated_ecu.py

It needs both boards on one bus and BA1 with the generator_CAN firmware that has
the emulated ECU. The last tests switch faults on and check that BA2 notices.
"""
import os
from pathlib import Path

import pytest

import ba2

HERE = Path(__file__).parent

pytestmark = pytest.mark.skipif(os.environ.get("BA2_INTERFACE") == "virtual",
                                reason="needs the boards")


# The order in which sending is brought up (docs/FEATURE_LIST.md, step 1).
@pytest.fixture(params=[(1_000_000, None), (1_000_000, 2_000_000), (500_000, None),
                        (1_000_000, 5_000_000)],
                ids=["classic-1M", "FD-1M-2M", "classic-500k", "FD-1M-5M"])
def rates(request):
    return dict(zip(("bitrate", "data_bitrate"), request.param))


@pytest.fixture(params=["network.dbc", "network.arxml"])
def settings(rates, request):
    return {"database": HERE / request.param, **rates}


@pytest.fixture
def engine(settings):
    """Answers each EngineData after 20 ms."""
    with ba2.EmulatedEcu(**settings) as ecu:
        ecu.copy("EngineData", "EngineSpeed", "EngineStatus", "MeasuredSpeed")
        ecu.set_when("EngineData", "EngineSpeed", "=", 0, "EngineStatus", "State", "Off")
        ecu.set_when("EngineData", "EngineSpeed", ">", 0, "EngineStatus", "State", "Running")
        ecu.answer("EngineData", "EngineStatus", delay=0.020)
        ecu.start()
        yield ecu
        status = ecu.status()
        assert status["dropped"] == status["fifoLost"] == status["short"] == 0, status


@pytest.fixture
def tester(settings, engine):
    with ba2.open("J4", **settings) as channel:
        yield channel


def ask(tester, speed, timeout=0.1):
    return tester.request("EngineData", {"EngineSpeed": speed}, answer="EngineStatus",
                          timeout=timeout)


def test_answers(tester, engine):
    for speed in range(0, 16000, 160):
        assert ask(tester, speed).signals == {"State": "Running" if speed else "Off",
                                              "MeasuredSpeed": speed}
    status = engine.status()
    assert status["rx"] == status["answers"] == status["onBus"] == 100, status


def test_answer_time(tester, engine):
    times = []
    for _ in range(50):
        sent = tester.send("EngineData", {"EngineSpeed": 1000})
        times.append(tester.wait_for("EngineStatus").timestamp - sent.timestamp)
    times.sort()
    print(f"answer after {times[0] * 1000:.2f} to {times[-1] * 1000:.2f} ms")
    if tester.exact_times:
        assert 0.020 < times[0] and times[-1] < 0.021       # from the start of the request
    else:       # times of the PC, which may be busy for a moment. So the middle counts.
        assert 0.018 < times[25] < 0.023


def test_cyclic_message(tester, engine, settings):
    if not settings["data_bitrate"]:
        pytest.skip("EngineLog is a CAN FD message")
    engine.send_every("EngineLog", 0.010, counter="Counter")
    log = [f for f in tester.collect(2.0) if f.name == "EngineLog"]
    counters = [f.signals["Counter"] for f in log]
    assert counters == list(range(counters[0], counters[0] + len(log)))      # none lost
    assert 195 <= len(log) <= 205


def test_missing_answer(tester, engine):
    engine.missing("EngineStatus", times=1)
    with pytest.raises(ba2.NotReceived):
        ask(tester, 1000)
    ask(tester, 1000)


def test_late_answer(tester, engine):
    engine.late("EngineStatus", 0.2, times=1)
    with pytest.raises(ba2.NotReceived):
        ask(tester, 1000)
    tester.wait_for("EngineStatus", timeout=0.2)


def test_wrong_answer(tester, engine):
    engine.wrong("EngineStatus", "State", "Fault", times=1)
    assert ask(tester, 1000).signals == {"State": "Fault", "MeasuredSpeed": 1000}
    assert ask(tester, 1000).signals["State"] == "Running"


def test_sudden_restart(tester, engine):
    ask(tester, 1000)
    engine.restart(0.5)
    with pytest.raises(ba2.NotAcknowledged):
        tester.send("EngineData", {"EngineSpeed": 2000}, confirm=0.2)
    # BA2 repeats the frame until the ECU is back on the bus.
    tester.wait_for("EngineStatus", {"MeasuredSpeed": 2000}, timeout=1.0)
    assert ask(tester, 3000).signals["MeasuredSpeed"] == 3000
    assert engine.status()["restarts"] == 1
