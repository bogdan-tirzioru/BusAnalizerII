"""Reads the descriptors that make Windows load WinUSB for BA2.

Follows Microsoft's "Microsoft OS 2.0 Descriptors Specification" and complains
about everything Windows would refuse, because Windows itself only shows an
unknown device. Used on the source (test_winusb_desc.py) and on a connected
board under Linux:

  python3 hil/winusb_desc.py        needs pyusb and rights to the USB device
"""
import struct
import sys
import uuid

MS_OS_20 = uuid.UUID("d8dd60df-4589-4cc7-9cd2-659d9e648a9f")
WINDOWS_8_1 = 0x06030000
CAN_GUID = "{c15b4308-04d3-11e6-b3ea-6057189e6443}"
RECORDS_GUID = "{cd7bba7e-63aa-4d2e-8c57-df1222a6e727}"
EXPECTED = {0: ("WINUSB", CAN_GUID), 1: ("WINUSB", RECORDS_GUID)}


def check(ok, text):
    if not ok:
        raise ValueError(text)


def parse_bos(bos):
    """(length of the descriptor set, vendor request to read it)"""
    size, kind, total, count = struct.unpack_from("<BBHB", bos)
    check((size, kind, total) == (5, 15, len(bos)), "BOS header")
    at, found = 5, None
    for _ in range(count):
        size, kind, capability = struct.unpack_from("<BBB", bos, at)
        check(size >= 3 and kind == 16 and at + size <= total, "device capability")
        if capability == 5 and uuid.UUID(bytes_le=bytes(bos[at + 4:at + 20])) == MS_OS_20:
            version, length, request, alternate = struct.unpack_from("<IHBB", bos, at + 20)
            check(size == 28 and version == WINDOWS_8_1 and alternate == 0, "MS OS 2.0 capability")
            found = length, request
        at += size
    check(at == total and found, "no MS OS 2.0 capability")
    return found


def parse_set(raw):
    """{interface: (compatible ID, GUID)}. The interface is None if the set is for
    the whole device."""
    raw = bytes(raw)
    size, kind, version, total = struct.unpack_from("<HHIH", raw)
    check((size, kind, version, total) == (10, 0, WINDOWS_8_1, len(raw)), "set header")
    if struct.unpack_from("<H", raw, 12)[0] != 1:
        return {None: _features(raw, 10, total)}
    size, _, index, _, length = struct.unpack_from("<HHBBH", raw, 10)
    check((size, index, 10 + length) == (8, 0, total), "configuration subset")
    at, out = 18, {}
    while at < total:
        size, kind, interface, _, length = struct.unpack_from("<HHBBH", raw, at)
        check((size, kind) == (8, 2) and interface not in out and at + length <= total,
              "function subset")
        out[interface] = _features(raw, at + 8, at + length)
        at += length
    return out


def _features(raw, at, end):
    compatible = guid = None
    while at < end:
        size, kind = struct.unpack_from("<HH", raw, at)
        check(size > 4 and at + size <= end, "feature length")
        if kind == 3:
            check(size == 20 and not any(raw[at + 12:at + 20]), "compatible ID")
            compatible = raw[at + 4:at + 12].rstrip(b"\0").decode("ascii")
        elif kind == 4:
            data_type, name_size = struct.unpack_from("<HH", raw, at + 4)
            name = raw[at + 8:at + 8 + name_size].decode("utf-16-le")
            data_size, = struct.unpack_from("<H", raw, at + 8 + name_size)
            data = raw[at + 10 + name_size:at + size].decode("utf-16-le")
            check(size == 10 + name_size + data_size, "property length")
            check((data_type, name) == (7, "DeviceInterfaceGUIDs\0"), "property name")
            check(data.endswith("}\0\0") and data.count("\0") == 2, "property data")
            guid = data[:-2]
            check("{%s}" % uuid.UUID(guid) == guid, "GUID")
        else:
            check(False, f"feature type {kind}")
        at += size
    check(at == end, "length")
    return compatible, guid


def main():
    import usb.core
    boards = [d for d in usb.core.find(find_all=True, idVendor=0x1209, idProduct=0x2323)
              if "BusAnalyzerII" in (d.product or "")]
    check(boards, "no BA2 with gs_usb firmware found")
    for d in boards:
        check(d.bcdUSB >= 0x0201, f"{d.serial_number}: firmware without the Windows descriptors")
        head = d.ctrl_transfer(0x80, 6, 15 << 8, 0, 5)     # first the length, like Windows
        bos = d.ctrl_transfer(0x80, 6, 15 << 8, 0, head[2] | head[3] << 8)
        length, request = parse_bos(bos)
        raw = d.ctrl_transfer(0xC0, request, 0, 7, length)
        check(len(raw) == length, f"set has {len(raw)} bytes, {length} promised")
        found = parse_set(raw)
        interfaces = [i.bInterfaceNumber for i in d.get_active_configuration()]
        check(found == ({n: EXPECTED[n] for n in interfaces} if len(interfaces) > 1
                        else {None: EXPECTED[0]}), f"wrong set: {found}")
        print(f"PASS {d.serial_number}: USB interfaces {interfaces}, {length} bytes")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (ValueError, OSError) as e:
        print(f"FAIL {e}")
        sys.exit(1)
