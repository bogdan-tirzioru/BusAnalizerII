"""How long a frame is on the bus, bit by bit: with its stuff bits, the checksum and the
pause of 3 bits behind it. For the bus load."""
from __future__ import annotations

from .frame import FD_LENGTHS, Frame


def _tables():
    """After 5 equal bits comes one of the other kind, which starts a new run.
    State = last bit * 5 + length of the run - 1. For each state and byte: the stuff bits
    in it and the next state."""
    def step(state: int, bit: int) -> tuple[int, int]:
        last, run = divmod(state, 5)
        if bit != last:
            return 0, bit * 5
        if run >= 3:                              # the 5th one: a stuff bit follows
            return 1, (1 - bit) * 5
        return 0, state + 1

    one = [[step(s, b) for b in (0, 1)] for s in range(10)]
    eight = []
    for start in range(10):
        row = []
        for byte in range(256):
            count, state = 0, start
            for n in range(7, -1, -1):
                more, state = one[state][byte >> n & 1]
                count += more
            row.append((count, state))
        eight.append(row)
    return one, eight


_BIT, _BYTE = _tables()


def _crc15_table() -> list[int]:
    out = []
    for byte in range(256):
        crc = byte << 7
        for _ in range(8):
            crc = (crc << 1 ^ (0x4599 if crc & 0x4000 else 0)) & 0x7FFF
        out.append(crc)
    return out


_CRC15 = _crc15_table()


def _stuff(state: int, value: int, bits: int) -> tuple[int, int]:
    count = 0
    while bits % 8:
        bits -= 1
        more, state = _BIT[state][value >> bits & 1]
        count += more
    for byte in (value & (1 << bits) - 1).to_bytes(bits // 8, "big"):
        more, state = _BYTE[state][byte]
        count += more
    return count, state


def bits(f: Frame) -> tuple[int, int]:
    """(bits at the bit rate, bits at the data bit rate)"""
    if f.extended:
        # start, ID 28..18, SRR, IDE, ID 17..0
        head = (f.id >> 18) << 20 | 3 << 18 | f.id & 0x3FFFF
        n = 1 + 11 + 2 + 18
    else:
        head, n = f.id, 1 + 11
    if not f.fd:
        # RTR and two zeros, length code
        head, n = head << 7 | f.remote << 6 | len(f.data), n + 7
        value = head << 8 * len(f.data) | int.from_bytes(f.data, "big")
        n += 8 * len(f.data)
        crc = 0
        for byte in value.to_bytes((n + 7) // 8, "big"):      # leading zeros change nothing
            crc = (crc << 8 ^ _CRC15[(crc >> 7 ^ byte) & 0xFF]) & 0x7FFF
        value, n = value << 15 | crc, n + 15
        # The start bit is 0: a run of one zero, so begin behind it.
        stuffed, _ = _stuff(0, value, n - 1)
        # checksum delimiter, acknowledge and its delimiter, end of frame, pause
        return n + stuffed + 1 + 2 + 7 + 3, 0

    if f.extended:                                # RRS, FDF, res, BRS
        head, n = head << 4 | 0b0100 | f.brs, n + 4
    else:                                         # RRS, IDE, FDF, res, BRS
        head, n = head << 5 | 0b00100 | f.brs, n + 5
    slow, state = _stuff(0, head, n - 1)
    slow += n
    # ESI, length code, data. The bit rate changes in the middle of the BRS bit and of the
    # checksum delimiter, together that is one bit of each kind.
    value = FD_LENGTHS.index(len(f.data)) << 8 * len(f.data) | int.from_bytes(f.data, "big")
    n = 1 + 4 + 8 * len(f.data)
    # Behind the last bit comes a fixed stuff bit in any case, so none is added there.
    fast, _ = _stuff(state, value >> 1, n - 1)
    checksum = 17 if len(f.data) <= 16 else 21
    fast += n + 4 + checksum + (4 + checksum + 3) // 4
    fast += 1
    slow += 2 + 7 + 3
    return (slow, fast) if f.brs else (slow + fast, 0)


def duration(f: Frame, bitrate: int, data_bitrate: int | None = None) -> float:
    """Seconds that the frame takes on the bus, the pause behind it included."""
    slow, fast = bits(f)
    return slow / bitrate + (fast / (data_bitrate or bitrate) if fast else 0.0)
