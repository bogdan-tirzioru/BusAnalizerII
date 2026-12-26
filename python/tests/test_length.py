"""The length of frames on the bus, against a simple version that goes bit by bit."""
import random

import pytest

from ba2 import Frame
from ba2.frame import FD_LENGTHS
from ba2.length import bits, duration


def number(value, count):
    return [value >> n & 1 for n in range(count - 1, -1, -1)]


def bit_by_bit(f):
    line = [0] + (number(f.id >> 18, 11) + [1, 1] + number(f.id & 0x3FFFF, 18) if f.extended
                  else number(f.id, 11))
    data = [b for byte in f.data for b in number(byte, 8)]
    if f.fd:
        line += ([0, 1, 0] if f.extended else [0, 0, 1, 0]) + [int(f.brs)]
        fast_from = len(line)
        line += [0, *number(FD_LENGTHS.index(len(f.data)), 4), *data]
    else:
        line += [int(f.remote), 0, 0, *number(len(f.data), 4), *data]
        fast_from = None
        crc = 0
        for bit in line:
            crc = (crc << 1 ^ (0x4599 if bit ^ crc >> 14 else 0)) & 0x7FFF
        line += number(crc, 15)
    count, last, run = [0, 0], None, 0
    for n, bit in enumerate(line):
        fast = fast_from is not None and n >= fast_from
        count[fast] += 1
        last, run = bit, run + 1 if bit == last else 1
        if run == 5 and not (f.fd and n == len(line) - 1):
            count[fast] += 1
            last, run = 1 - bit, 1
    if not f.fd:
        return count[0] + 13, 0
    checksum = 4 + (17 if len(f.data) <= 16 else 21)        # with the stuff bit counter
    count[0] += 12
    count[1] += checksum + -(-checksum // 4) + 1
    return tuple(count) if f.brs else (sum(count), 0)


def test_random_frames():
    rng = random.Random(1)
    for _ in range(4000):
        extended, fd = rng.random() < 0.5, rng.random() < 0.6
        remote = not fd and rng.random() < 0.2
        length = 0 if remote else rng.choice(FD_LENGTHS if fd else FD_LENGTHS[:9])
        data = rng.choice([bytes(length), b"\xff" * length, b"\x0f" * length,
                           rng.randbytes(length)])
        f = Frame(rng.choice([0, rng.randrange(2 ** (29 if extended else 11))]), data, extended,
                  fd, fd and rng.random() < 0.7, remote)
        assert bits(f) == bit_by_bit(f), f


def test_known_lengths():
    # 111 bits without stuff bits is the well-known number for 8 bytes; here is one more.
    assert bits(Frame(0x555, b"\x55" * 8)) == (112, 0)
    assert duration(Frame(0x555, b"\x55" * 8), 500_000) == pytest.approx(224e-6)
