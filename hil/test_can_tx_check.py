#!/usr/bin/env python3
"""PC test of can_tx_check.py with a simulated bus (no rig needed)."""
import os
import socket
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import can_tx_check as tx  # noqa: E402

tx.QUIET_SECONDS = 0.2


class FakePort:
    """Stands in for the raw socket; one bus connects the two."""
    bus = []

    def __init__(self, channel):
        self.channel, self.seen, self.to_send, self.errors = channel, [], [], 0
        self.pipe = os.pipe()
        os.write(self.pipe[1], b"x")     # always readable
        self.at = 0

    def fileno(self):
        return self.pipe[0]

    def send(self):
        for raw in self.to_send[:7]:
            FakePort.bus.append((self.channel, raw))
        del self.to_send[:7]

    def read(self):
        new = FakePort.bus[self.at:]
        self.at = len(FakePort.bus)
        for sender, raw in new:
            self.seen.append((sender == self.channel, tx.decode(raw)[0]))
        return len(new)


def run(senders, fd, spoil=None):
    FakePort.bus = []
    ports = [FakePort(0), FakePort(1)]
    plan = {c: tx.make_frames(c, 500 if c in senders else 0, fd) for c in (0, 1)}
    tx.transfer(ports, plan)
    if spoil:
        spoil(ports)
    return tx.judge(ports, plan)


for fd in (False, True):
    frames = tx.make_frames(0, 500, fd)
    assert frames == tx.make_frames(0, 500, fd) != tx.make_frames(1, 500, fd)
    j4, j5 = ({(f.id, f.ext) for f in tx.make_frames(c, 4000, fd)} for c in (0, 1))
    assert not j4 & j5          # a shared ID would collide on the bus
    assert {f.kind for f in frames} == ({"classic", "remote", "fd", "brs"} if fd
                                       else {"classic", "remote"})
    for f in frames:
        assert len(tx.encode(f)) == (72 if f.kind in ("fd", "brs") else 16)
        assert tx.decode(tx.encode(f)) == (f, False)
    for senders in ((0,), (1,), (0, 1)):
        assert run(senders, fd) == [], (fd, senders)


def lose(ports):
    del ports[1].seen[100]


def lose_end(ports):
    del ports[1].seen[-3:]


def double(ports):
    ports[1].seen.insert(50, ports[1].seen[49])


def unconfirmed(ports):
    ports[0].seen = [s for s in ports[0].seen if not s[0]]


def swap(ports):
    s = ports[0].seen
    n = next(i for i in range(len(s) - 1) if s[i][0] != s[i + 1][0])
    s[n], s[n + 1] = s[n + 1], s[n]


def damage(ports):
    own, f = ports[1].seen[10]
    ports[1].seen[10] = (own, f._replace(id=f.id ^ 1))


for spoil, senders, text in ((lose, (0,), "1 of 500 frames from J4 not received, 0 wrong"),
                             (lose_end, (0,), "3 of 500 frames from J4 not received"),
                             (double, (0,), "0 of 500 frames from J4 not received, 1 wrong"),
                             (damage, (0,), "1 of 500 frames from J4 not received, 1 wrong"),
                             (unconfirmed, (0,), "500 of 500 frames not confirmed"),
                             (swap, (0, 1), "different order")):
    result = run(senders, True, spoil)
    assert len(result) == 1 and text in result[0], (spoil.__name__, result)

settings = tx.bus_settings(tx.Plan())
assert settings[settings.index("listen-only") + 1] == "on"
assert hasattr(socket, "CAN_RAW")
print("can_tx_check: all tests passed")
