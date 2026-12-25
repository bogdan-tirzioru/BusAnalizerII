#!/usr/bin/env python3
"""Builds usbd_gs_winusb.c on the PC and checks the descriptors for Windows:
python3 hil/test_winusb_desc.py"""

import ctypes
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from winusb_desc import EXPECTED, parse_bos, parse_set  # noqa: E402

APP = os.path.join(HERE, "..", "firmBoard735", "USB_DEVICE", "App")

with tempfile.TemporaryDirectory() as d:
    lib = os.path.join(d, "winusb.so")
    subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                    "-shared", "-fPIC", "-o", lib, os.path.join(APP, "usbd_gs_winusb.c")],
                   check=True)
    dll = ctypes.CDLL(lib)


def read(name, interfaces):
    function = getattr(dll, name)
    function.restype = ctypes.POINTER(ctypes.c_uint8)
    length = ctypes.c_uint16()
    data = function(ctypes.c_uint8(interfaces), ctypes.byref(length))
    return bytes(data[:length.value])


for interfaces, expected in ((1, {None: EXPECTED[0]}), (2, EXPECTED)):
    raw = read("GS_WinUsb_DescriptorSet", interfaces)
    assert parse_bos(read("GS_WinUsb_Bos", interfaces)) == (len(raw), 0x20)
    assert parse_set(raw) == expected
print("PASS")
