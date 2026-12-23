"""Predict the frames of BA1 generator_CAN from its console commands.

Python twin of Traffic_BuildFrame() in generator_CAN/Core/Src/traffic.c of the
BusAnalizer repository; change both together. hil/test_can_plan.py compares
the two when it is given the C test program.
"""
from collections import namedtuple

LENGTHS = (0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64)
RATES = {"125k": 125000, "250k": 250000, "500k": 500000, "1m": 1000000,
         "2m": 2000000, "4m": 4000000, "5m": 5000000}
SEED = 0x2545F491
STRESS_FPS = 4300

# kind: "classic", "fd" (no bit rate switch), "brs" or "remote". A remote frame
# has no data; its data here is as many zero bytes as the length it asks for,
# which is also how Linux delivers it.
# esi: marked by the sender as error passive (CAN FD only)
Frame = namedtuple("Frame", "id ext kind data esi", defaults=(False,))


def seconds(text):
    for unit, scale in (("us", 1e-6), ("ms", 1e-3), ("s", 1.0)):
        if text.endswith(unit) and text[:-len(unit)].isdigit():
            return int(text[:-len(unit)]) * scale
    raise ValueError(f"bad time '{text}'")


class Plan:
    """State of the generator after a list of commands."""

    def __init__(self):
        self.pace = ("stress", 100)
        self.set_bus(True, 1000000, 5000000)

    def set_bus(self, fd, bitrate, dbitrate):
        self.fd, self.bitrate, self.dbitrate = fd, bitrate, dbitrate
        self.ids = (0x100, 0x100)
        self.ext = False
        self.lens = (15, 15) if fd else (8, 8)
        self.kind = "brs" if fd else "classic"
        self.data = "count"
        self.ext_first = None    # 'id mix': 29-bit ID that belongs to ids[0]
        self.esi = "off"
        self.disturb = (0, 0)    # every n-th frame, how many (0 = no limit)
        self.count = 0

    def command(self, line):
        """Apply one command. Raises ValueError on what the plan cannot model."""
        w = line.lower().split()
        try:
            self._command(w)
        except (IndexError, KeyError, ValueError) as e:
            raise ValueError(f"generator command '{line}': {e!r}") from None

    def _command(self, w):
        if w[0] == "can" and w[1] == "classic" and len(w) == 3:
            self.set_bus(False, RATES[w[2]], 0)
        elif w[0] == "can" and w[1] == "fd" and len(w) == 4:
            self.set_bus(True, RATES[w[2]], RATES[w[3]])
        elif len(w) == 1 and w[0].isdigit() and 1 <= int(w[0]) <= 100:
            self.pace = ("stress", int(w[0]))
        elif w[0] == "rate" and len(w) == 2:
            self.pace = ("rate", int(w[1]))
        elif w[0] == "gap" and len(w) in (2, 3):
            self.pace = ("burst", 1, seconds(w[1]), seconds(w[-1]))
        elif w[0] == "burst" and len(w) in (3, 4):
            self.pace = ("burst", int(w[1]), seconds(w[2]), seconds(w[-1]))
        elif w[0] == "count" and len(w) == 2:
            self.count = int(w[1])
        elif w[0] == "id" and w[1] == "mix":
            args = [int(x, 16) for x in w[2:]]
            first, last = args[0], args[min(1, len(args) - 1)]
            ext_first = args[2] if len(args) > 2 else first
            if (len(args) > 3 or not first <= last <= 0x7FF
                    or ext_first + last - first > 0x1FFFFFFF):
                raise ValueError("bad ID range")
            self.ids, self.ext, self.ext_first = (first, last), False, ext_first
        elif w[0] == "esi" and len(w) == 2 and w[1] in ("off", "on", "mix"):
            if not self.fd and w[1] != "off":
                raise ValueError("needs a CAN FD bus")
            self.esi = w[1]
        elif w == ["disturb", "off"]:
            self.disturb = (0, 0)
        elif w[:2] == ["disturb", "shift"] and len(w) == 3:
            if not 0 <= int(w[2]) <= 1000:    # ns, doesn't change the frames
                raise ValueError("bad shift")
        elif w[0] == "disturb" and len(w) in (2, 3):
            self.disturb = (int(w[1]), int(w[2]) if len(w) == 3 else 0)
            if self.disturb[0] < 1 or (len(w) == 3 and self.disturb[1] < 1):
                raise ValueError("bad number")
        elif w[0] == "id" and len(w) > 1:
            args = w[2:] if w[1] == "ext" else w[1:]
            first, last = int(args[0], 16), int(args[-1], 16)
            if len(args) > 2 or last < first or last > 0x1FFFFFFF:
                raise ValueError("bad ID range")
            self.ids, self.ext_first = (first, last), None
            self.ext = w[1] == "ext" or last > 0x7FF
        elif w[0] == "len" and w[1:] == ["all"]:
            self.lens = (0, 15 if self.fd else 8)
        elif w[0] == "len" and len(w) in (2, 3):
            self.lens = (LENGTHS.index(int(w[1])), LENGTHS.index(int(w[-1])))
        elif w[0] == "frame" and len(w) == 2 and w[1] in ("classic", "fd", "brs", "mix", "remote"):
            if not self.fd and w[1] in ("fd", "brs"):
                raise ValueError("needs a CAN FD bus")
            self.kind = w[1]
        elif w[0] == "data" and len(w) == 2:
            self.data = w[1] if w[1] in ("count", "random") else int(w[1], 16)
        else:
            raise ValueError("not supported in a suite")

    def frame(self, counter):
        """Frame number <counter> of the plan."""
        index, n = divmod(counter, self.lens[1] - self.lens[0] + 1)
        dlc = self.lens[0] + n
        kind = self.kind
        if kind == "mix":
            kinds = ("classic", "fd", "brs") if self.fd else ("classic", "remote")
            index, n = divmod(index, len(kinds))
            kind = kinds[n]
        esi = self.esi == "on"
        if self.esi == "mix":
            index, n = divmod(index, 2)
            esi = n == 1
        esi = esi and kind in ("fd", "brs")
        ext, first = self.ext, self.ids[0]
        if self.ext_first is not None:
            index, n = divmod(index, 2)
            ext = n == 1
            first = self.ext_first if ext else first
        can_id = first + index % (self.ids[1] - self.ids[0] + 1)
        length = LENGTHS[min(dlc, 8) if kind in ("classic", "remote") else dlc]
        if kind == "remote":
            return Frame(can_id, ext, kind, bytes(length))

        data = bytearray((counter & 0xFFFFFFFF).to_bytes(4, "little")[:length])
        rest = range(4, length)
        if self.data == "count":
            data += bytes((counter + i) & 0xFF for i in rest)
        elif self.data == "random":
            x = (counter ^ SEED) or 1
            for _ in rest:
                x ^= (x << 13) & 0xFFFFFFFF
                x ^= x >> 17
                x ^= (x << 5) & 0xFFFFFFFF
                data.append(x >> 24)
        else:
            data += bytes([self.data]) * len(rest)
        return Frame(can_id, ext, kind, bytes(data), esi)

    def locate(self, frame, expected):
        """Counter of a received frame, or None when it fits no frame of the
        plan. Frames shorter than 4 bytes carry only the low counter bytes and
        remote frames none, so the counter is searched from the expected one
        onwards. An error passive mark that was not planned is let through:
        the generator sets it by itself after many bus errors."""
        size = 0 if frame.kind == "remote" else min(len(frame.data), 4)
        step = 1 << (8 * size)
        low = int.from_bytes(frame.data[:size], "little")
        counter = expected + ((low - expected) % step)
        for _ in range(1 if size == 4 else 256):
            want = self.frame(counter)
            if want == frame or (frame.esi and want._replace(esi=True) == frame):
                return counter
            counter += step
        return None

    def disturbed(self):
        """How many frames of the run the generator destroys once."""
        every, total = self.disturb
        n = self.count // every if every else 0
        return min(n, total) if total else n

    def pause_before(self, counter):
        """Shortest planned quiet time in seconds before a frame."""
        if self.pace[0] == "burst":
            return self.pace[2] if counter % self.pace[1] == 0 else 0.0
        if self.pace[0] == "stress" and self.pace[1] == 100:
            return 0.0
        fps = self.pace[1] * (STRESS_FPS / 100 if self.pace[0] == "stress" else 1)
        return 1 / fps

    def longest_pause(self):
        """Longest planned quiet time in seconds between two frames."""
        return self.pace[3] if self.pace[0] == "burst" else self.pause_before(1)

    def frame_time(self):
        """Longest frame of the plan in seconds, on the long side."""
        nominal = 60 / self.bitrate
        longest = LENGTHS[self.lens[1]] * 8 + 60
        if self.kind == "brs":
            return nominal + 1.2 * longest / self.dbitrate
        return nominal + 1.2 * longest / self.bitrate

    def duration(self):
        """Rough run time in seconds, on the long side."""
        frame = self.frame_time()
        # Close hits drive the generator bus-off about every 35th time, and it
        # needs 0.1 s to come back.
        errors = self.disturbed() * (frame + (0.004 if self.disturb[0] < 9 else 0))
        if self.pace[0] == "burst":
            _, burst, low, high = self.pace
            return self.count * (frame + (low + high) / 2 / burst) + high + errors
        fps = self.pace[1]
        if self.pace[0] == "stress":
            fps = fps * STRESS_FPS / 100 if fps < 100 else float("inf")
        return self.count * max(frame, 1 / fps) + errors
