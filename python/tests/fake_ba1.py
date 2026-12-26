"""BA1 without the board: answers its commands. With the firmware sources of
generator_CAN it also is the ECU, on the simulated bus of interface="virtual"."""
import ctypes
import re
import subprocess
import threading
import time
from ctypes import POINTER, byref, c_char_p, c_size_t, c_uint8, c_uint32, c_uint64

import can

INVALID, OK, STATUS, START, STOP, RESTART = range(6)      # EcuCommand in ecu.h


class CFrame(ctypes.Structure):                           # TrafficFrame in traffic.h
    _fields_ = [("id", c_uint32), *((n, c_uint8) for n in (
        "extended", "fd", "brs", "remote", "esi", "dlc", "length")), ("data", c_uint8 * 64)]


def build(repository, folder):
    source = f"{repository}/generator_CAN/Core"
    lib = f"{folder}/ecu.so"
    subprocess.run(["gcc", "-shared", "-fPIC", "-Wall", "-Werror", f"-I{source}/Inc", "-o", lib,
                    f"{source}/Src/ecu.c", f"{source}/Src/traffic.c"], check=True)
    lib = ctypes.CDLL(lib)
    lib.Ecu_Parse.argtypes = [c_char_p, c_char_p, c_uint8, c_uint64, POINTER(c_uint32),
                              POINTER(c_char_p)]
    for name in ("Ecu_Start", "Ecu_Poll", "Ecu_RestartDue"):
        getattr(lib, name).argtypes = [c_char_p, c_uint64]
    lib.Ecu_RestartDue.restype = lib.Ecu_NextFrame.restype = c_uint8
    lib.Ecu_SwitchOff.argtypes = [c_char_p, c_uint64, c_uint32]
    lib.Ecu_OnFrame.argtypes = [c_char_p, POINTER(CFrame), c_uint64]
    lib.Ecu_NextFrame.argtypes = [c_char_p, c_uint64, POINTER(CFrame)]
    lib.Ecu_Describe.argtypes = [c_char_p, c_uint32, c_char_p, c_size_t]
    return lib


class FakeBa1:
    """In place of serial.Serial. `commands` has everything that was sent."""

    def __init__(self, lib=None, refuse=None):
        self.lib, self.refuse = lib, refuse
        self.commands, self.output, self.typed = [], b"rest of a line\r\nTXQ=7\r\n", ""
        self.fd = self.closed = False
        self.lock = threading.Lock()
        if lib:
            self.ecu = ctypes.create_string_buffer(1 << 16)
            self.bus = can.Bus(interface="virtual", channel="ba2")
            self.thread = threading.Thread(target=self._run)
            self.thread.start()

    def __call__(self, port, *args, **options):
        self.port = port
        return self

    @property
    def in_waiting(self):
        return len(self.output)

    def read(self, size):
        with self.lock:
            data, self.output = self.output[:size], self.output[size:]
        if not data:
            time.sleep(0.005)
        return data

    def write(self, data):
        *lines, self.typed = (self.typed + data.decode()).split("\r")
        for line in filter(None, lines):
            self.commands.append(line)
            with self.lock:
                self.output += (self._answer(line) + "\r\n").encode()

    def close(self):
        self.closed = True
        if self.lib and self.thread.is_alive():
            self.thread.join()
            self.bus.shutdown()

    def _answer(self, line):
        if self.refuse and re.match(self.refuse[0], line):
            return self.refuse[1]
        if line.startswith("can "):
            self.fd = line.startswith("can fd")
            return "CAN STATUS mode=..."
        if not line.startswith("ecu"):
            return "TRAFFIC state=STOPPED"
        if not self.lib:
            return "ECU OK"
        off, error, now = c_uint32(), c_char_p(), time.monotonic_ns()
        kind = self.lib.Ecu_Parse(self.ecu, line.encode(), self.fd, now, byref(off), byref(error))
        text = ""
        if kind == INVALID:
            return f"ECU invalid: {error.value.decode()}"
        if kind == START:
            self.lib.Ecu_Start(self.ecu, now)
        elif kind == STOP:
            self.lib.Ecu_Stop(self.ecu)
        elif kind == RESTART:
            self.lib.Ecu_SwitchOff(self.ecu, now, off.value)
        elif kind == STATUS:
            buffer = ctypes.create_string_buffer(384)
            self.lib.Ecu_Describe(self.ecu, 0, buffer, 384)
            text = buffer.value.decode()
        return text + "ECU OK"

    def _run(self):
        """The main loop of the firmware."""
        while not self.closed:
            m = self.bus.recv(0.0005)
            frame = CFrame()
            with self.lock:
                now = time.monotonic_ns()
                if m:
                    frame.id, frame.extended, frame.fd = m.arbitration_id, m.is_extended_id, m.is_fd
                    frame.brs, frame.remote = m.bitrate_switch, m.is_remote_frame
                    frame.length = len(m.data)
                    frame.data[:len(m.data)] = m.data
                    self.lib.Ecu_OnFrame(self.ecu, byref(frame), now)
                if self.lib.Ecu_RestartDue(self.ecu, now):
                    self.lib.Ecu_Start(self.ecu, now)
                self.lib.Ecu_Poll(self.ecu, now)
                while self.lib.Ecu_NextFrame(self.ecu, now, byref(frame)):
                    self.bus.send(can.Message(
                        arbitration_id=frame.id, is_extended_id=bool(frame.extended),
                        is_fd=bool(frame.fd), bitrate_switch=bool(frame.brs),
                        data=bytes(frame.data[:frame.length])))
