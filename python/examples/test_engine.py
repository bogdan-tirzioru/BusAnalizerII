"""Example: a test with signal names. The same test runs with a DBC and with an
ARXML file, on Windows and Linux:

    pytest examples                             J4 and J5 connected to one bus
    BA2_INTERFACE=virtual pytest examples       without a board

J5 plays the engine ECU here. With a real ECU, remove the fixture `engine`.
"""
import threading
from pathlib import Path

import pytest

import ba2

HERE = Path(__file__).parent


@pytest.fixture(params=["network.dbc", "network.arxml"])
def settings(request):
    return {"bitrate": 1_000_000, "data_bitrate": 2_000_000, "database": HERE / request.param}


@pytest.fixture
def tester(settings):
    with ba2.open("J4", **settings) as channel:
        yield channel


@pytest.fixture
def engine(settings):
    """Answers each EngineData with the speed that it was given."""
    stop = threading.Event()
    with ba2.open("J5", **settings) as channel:
        def run():
            while not stop.is_set():
                frame = channel.receive(0.05)
                if frame and frame.name == "EngineData":
                    speed = frame.signals["EngineSpeed"]
                    channel.send("EngineStatus", {"State": "Running" if speed else "Off",
                                                  "MeasuredSpeed": speed})

        thread = threading.Thread(target=run)
        thread.start()
        yield channel
        stop.set()
        thread.join()


def test_engine_reaches_the_speed(tester, engine):
    answer = tester.request("EngineData", {"EngineSpeed": 3000, "Gear": "First"},
                            answer="EngineStatus", timeout=0.5)
    assert answer.signals == {"State": "Running", "MeasuredSpeed": 3000}


def test_engine_stops(tester, engine):
    tester.send("EngineData", {"EngineSpeed": 0})
    tester.wait_for("EngineStatus", {"State": "Off"}, timeout=0.5)


def test_can_fd_log(tester, engine):
    engine.send("EngineLog", {"Counter": 1, "LastValue": 0xABCD})
    frame = tester.wait_for("EngineLog", {"LastValue": 0xABCD})
    assert frame.fd and len(frame.data) == 64
