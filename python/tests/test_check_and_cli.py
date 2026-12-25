import json

import pytest
from conftest import EXAMPLES

import ba2
from ba2 import Frame
from ba2.check import TOO_MANY, _receive, compare, make_frames
from ba2.cli import main

DBC = ["-d", str(EXAMPLES / "network.dbc")]


@pytest.fixture(autouse=True)
def without_board(monkeypatch):
    monkeypatch.setenv("BA2_INTERFACE", "virtual")


def run(capsys, *args):
    code = main([*args, "--json"])
    return code, [json.loads(line) for line in capsys.readouterr().out.splitlines()]


def test_compare_finds_every_kind_of_fault():
    frames = make_frames("J4", 50, True)
    assert compare("x", frames, list(frames)) == []
    assert "1 of 50 frames missing" in compare("x", frames, frames[:7] + frames[8:])[0]
    assert "1 frames wrong, doubled" in compare("x", frames, frames[:7] + frames[6:])[0]
    assert compare("x", frames, [frames[1], frames[0], *frames[2:]]) == ["x: wrong order"]
    assert len(compare("x", frames, [Frame(1, b"\1"), *frames[1:]])) == 2


def test_check_ends_while_another_node_keeps_sending():
    class Busy:
        def receive(self, timeout):
            return Frame(1)

    assert len(_receive(Busy(), 10)) == 10 + TOO_MANY


def test_two_senders_never_use_the_same_id():
    j4, j5 = ({f.id for f in make_frames(name, 2000, True)} for name in ("J4", "J5"))
    assert not j4 & j5


def test_devices(capsys):
    assert run(capsys, "devices") == (0, [{
        "serial": "virtual", "interface": "virtual", "channels": {"J4": "J4", "J5": "J5"},
        "can_send": True}])


def test_check(capsys):
    code, lines = run(capsys, "check", "--frames", "40", "--only", "1M/2M")
    assert code == 0 and len(lines) == 3 and all(r["ok"] for r in lines)
    assert lines[0]["data_bitrate"] == 2_000_000


def test_check_fails_when_another_node_sends(capsys):
    with ba2.open("J4", interface="virtual") as other:
        original = ba2.Channel.clear

        def clear(channel):
            original(channel)
            other.send(0x7FF, confirm=None)
        ba2.Channel.clear = clear
        try:
            code, lines = run(capsys, "check", "--frames", "10", "--only", "1M")
        finally:
            ba2.Channel.clear = original
    assert code == 1
    assert "from another node" in lines[0]["problems"][0]


def test_send(capsys):
    code, (line,) = run(capsys, "send", "J4", "EngineData", "EngineSpeed=3000", "Gear=First", *DBC)
    assert code == 0 and line["sent"] and line["signals"]["EngineSpeed"] == 3000
    code, (line,) = run(capsys, "send", "J4", "00000123", "1122", "33", "--data-bitrate", "2M")
    assert (line["id"], line["extended"], line["fd"], line["data"]) == (0x123, True, True, "112233")


def test_answer_and_receive(capsys):
    with ba2.open("J5", interface="virtual") as j5:
        j5.send(0x200, b"\2", confirm=None)
        code, (line,) = run(capsys, "send", "J4", "EngineData", "--answer", "EngineStatus",
                            "--timeout", "0.1", *DBC)
        assert code == 1 and "no EngineStatus" in line["error"]
    code, lines = run(capsys, "receive", "J4", "--seconds", "0.1")
    assert (code, lines) == (0, [])


@pytest.mark.parametrize("args, text", [
    (["send", "J4", "123", "xyz"], "not hex"),
    (["send", "J4", "EngineData", "EngineSpeed", *DBC], "Signal=value"),
    (["send", "J4", "Nothing", *DBC], "not in the database"),
    (["send", "J4", "EngineData"], "database="),
    (["receive", "J4", "--bitrate", "1234567"], "bit rate"),
])
def test_wrong_input(capsys, args, text):
    code, (line,) = run(capsys, *args)
    assert code == 2 and text in line["error"]
