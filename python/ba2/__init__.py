"""Tests with BusAnalyzer II (BA2): send and receive CAN and CAN FD.

    import ba2

    with ba2.open("J4", database="network.dbc") as j4:
        j4.send("EngineData", {"EngineSpeed": 3000})
        j4.wait_for("EngineStatus", {"State": "Running"}, timeout=0.5)

The same script runs on Windows and Linux, see README.md.
"""
from .channel import Channel
from .control import LogEntry, Status, Version, errors, restart, status, version
from .database import Database
from .devices import Device, devices, open
from .ecu import EmulatedEcu
from .errors import Ba2Error, FramesLost, NotAcknowledged, NotReceived, PlaybackEnded
from .frame import Frame
from .playback import Playback, PlaybackResult
from .recording import Recording

__all__ = ["Ba2Error", "Channel", "Database", "Device", "EmulatedEcu", "Frame",
           "FramesLost", "LogEntry", "NotAcknowledged", "NotReceived", "Playback", "PlaybackEnded",
           "PlaybackResult", "Recording", "Status", "Version",
           "devices", "errors", "open", "restart", "status", "version"]
