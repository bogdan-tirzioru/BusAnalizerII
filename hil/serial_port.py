"""Serial port of the CAN generator: termios on Linux (no extra package),
pyserial on Windows."""
import os
import select
import sys
import time

WINDOWS = sys.platform == "win32"
BAUD = 115200


class Port:
    """read() never waits. All errors are OSError."""

    def __init__(self, path):
        if WINDOWS:
            import serial
            self.fd = None
            self.port = serial.Serial(path, BAUD, timeout=0, write_timeout=2)
        else:
            from serial_tool import open_port
            self.fd = open_port(path, BAUD)

    def read(self):
        if self.fd is None:
            return self.port.read(4096)
        try:
            return os.read(self.fd, 4096)
        except BlockingIOError:
            return b""

    def write(self, data):
        """Returns when the port has sent it."""
        if self.fd is None:
            self.port.write(data)
            self.port.flush()
        else:
            import termios
            os.write(self.fd, data)
            termios.tcdrain(self.fd)

    def wait(self, seconds):
        """Until something can be read, at most this long."""
        if self.fd is not None:
            select.select([self.fd], [], [], seconds)
            return
        end = time.monotonic() + seconds
        while not self.port.in_waiting and time.monotonic() < end:
            time.sleep(0.005)

    def close(self):
        if self.fd is None:
            self.port.close()
        else:
            os.close(self.fd)
