import pytest

import ba2
from ba2 import Ba2Error, Frame


def test_dbc_and_arxml_give_the_same_frames(network):
    # 3000 rpm / 0.25 = 0x2EE0, 90 + 40 = 0x82, -10 Nm / 0.5 = 0xFFEC, little endian
    f = network.encode("EngineData", {"EngineSpeed": 3000, "CoolantTemp": 90, "Gear": "Third",
                                      "Torque": -10})
    assert f == Frame(0x100, bytes.fromhex("E02E8203ECFF0000"))
    assert f.name == "EngineData"
    assert f.signals == {"EngineSpeed": 3000, "CoolantTemp": 90, "Gear": "Third", "Torque": -10}


def test_can_fd_extended_big_endian(network):
    f = network.encode("EngineLog", {"Counter": 0x1234, "LastValue": 0xABCD})
    assert f == Frame(0x18FF0001, bytes([0x12, 0x34]) + bytes(60) + bytes([0xCD, 0xAB]),
                      extended=True, fd=True, brs=True)


def test_signals_that_are_not_given_have_their_initial_value(network):
    assert network.encode("EngineData").signals == {
        "EngineSpeed": 0, "CoolantTemp": 20, "Gear": "Neutral", "Torque": 0}


@pytest.mark.parametrize("name, signals, text", [
    ("EngineDate", {}, "Did you mean EngineData"),
    ("EngineData", {"EngineSped": 1}, "Did you mean EngineSpeed"),
    ("EngineData", {"EngineSpeed": 17000}, "16000"),
    ("EngineData", {"EngineSpeed": "fast"}, "needs a number"),
    ("EngineData", {"Gear": "Reverse"}, "Neutral, First, Second, Third"),
])
def test_wrong_names_and_values(network, name, signals, text):
    with pytest.raises(Ba2Error, match=text):
        network.encode(name, signals)


def test_differences(network):
    f = network.encode("EngineData", {"EngineSpeed": 1000.25, "Gear": "Second"})
    assert network.differences(f, {"EngineSpeed": 1000.25, "Gear": "Second"}) == []
    assert network.differences(f, {"Gear": 2}) == []
    assert network.differences(f, {"EngineSpeed": 1000.3}) == []        # the same bits
    assert network.differences(f, {"EngineSpeed": 1001}) == ["EngineSpeed = 1000.25, not 1001"]
    assert network.differences(f, {"Gear": "First"}) == ["Gear = Second, not First"]
    short = Frame(0x100, b"\1")
    assert "1 data bytes" in network.differences(short, {"Gear": 1})[0]


MULTIPLEXED = '''VERSION ""
BS_:
BU_: A
BO_ 291 Mux: 3 A
 SG_ Page M : 0|8@1+ (1,0) [0|255] "" A
 SG_ Low m0 : 8|8@1+ (1,0) [0|255] "" A
 SG_ High m1 : 8|16@1+ (1,0) [0|65535] "" A
'''


def test_multiplexed(tmp_path):
    file = tmp_path / "mux.dbc"
    file.write_text(MULTIPLEXED)
    db = ba2.Database(file)
    assert db.encode("Mux", {"Page": 1, "High": 0x1234}).data == b"\x01\x34\x12"
    f = db.encode("Mux", {"Low": 7})
    assert f.signals == {"Page": 0, "Low": 7}
    assert db.differences(f, {"High": 7}) == ["High is not in this frame (multiplexed)"]
    with pytest.raises(Ba2Error, match="High is not sent"):
        db.encode("Mux", {"Page": 0, "High": 5})
    with pytest.raises(Ba2Error, match="Mux"):
        db.encode("Mux", {"Page": 9})


def test_message_length_that_can_fd_does_not_have(tmp_path):
    file = tmp_path / "ten.dbc"
    file.write_text('VERSION ""\nBS_:\nBU_: A\nBO_ 5 Ten: 10 A\n'
                    ' SG_ Last : 72|8@1+ (1,0) [0|255] "" A\n')
    f = ba2.Database(file).encode("Ten", {"Last": 9})
    assert f.data == bytes(9) + b"\x09\0\0" and f.signals == {"Last": 9}


def test_files_that_do_not_fit(tmp_path, network):
    with pytest.raises(Ba2Error, match="can't read"):
        ba2.Database(tmp_path / "missing.dbc")
    (tmp_path / "bad.dbc").write_text("nonsense")
    with pytest.raises(Ba2Error, match="can't read"):
        ba2.Database(tmp_path / "bad.dbc")
    (tmp_path / "a.dbc").write_text(MULTIPLEXED)
    (tmp_path / "b.dbc").write_text(MULTIPLEXED.replace("Mux", "Other"))
    with pytest.raises(Ba2Error, match="same name or ID"):
        ba2.Database(tmp_path / "a.dbc", tmp_path / "b.dbc")
