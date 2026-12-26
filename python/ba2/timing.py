"""Bit timing for BA2's CAN controllers, the same on Linux and Windows."""
from __future__ import annotations

import math
from dataclasses import dataclass
from functools import cached_property

import can

from .errors import Ba2Error

CLOCK = 80_000_000
SAMPLE_POINT = 0.875
DATA_SAMPLE_POINT = 0.8


@dataclass(frozen=True)
class Segments:
    """Parts of one bit, in clocks after the prescaler."""

    prescaler: int
    before: int        # sample point, without the first clock (tseg1)
    after: int         # tseg2
    jump: int          # sjw

    @property
    def sample_point(self) -> float:
        return (1 + self.before) / (1 + self.before + self.after)


def _segments(what: str, rate: int, sample_point: float, max_before: int, max_after: int,
              max_prescaler: int, max_jump: int) -> Segments:
    # The smallest prescaler gives the finest steps. Linux finds the same one.
    for prescaler in range(1, max_prescaler + 1):
        if rate <= 0 or CLOCK % (rate * prescaler):
            continue
        clocks = CLOCK // (rate * prescaler)
        before = round(clocks * sample_point) - 1
        after = clocks - 1 - before
        if before <= max_before and 1 <= after <= max_after and clocks >= 8:
            return Segments(prescaler, before, after, min(after, max_jump))
    raise Ba2Error(f"BA2 can't do a {what} of {rate} bit/s")


@dataclass(frozen=True)
class Timing:
    bitrate: int
    data_bitrate: int | None = None

    def __post_init__(self):
        self.nominal, self.data   # report a wrong rate now
        if self.data_bitrate and self.data_bitrate < self.bitrate:
            raise Ba2Error("data_bitrate must not be lower than bitrate")

    @property
    def fd(self) -> bool:
        return self.data_bitrate is not None

    # The values of the rig tests (hil/can_suite.py), which match the generator.
    @cached_property
    def nominal(self) -> Segments:
        return _segments("bit rate", self.bitrate, SAMPLE_POINT, 256, 128, 512, 128)

    @cached_property
    def data(self) -> Segments | None:
        if self.data_bitrate is None:
            return None
        return _segments("data bit rate", self.data_bitrate, DATA_SAMPLE_POINT, 32, 16, 32, 4)

    def ip_arguments(self, listen_only: bool) -> list[str]:
        """For `ip link set ... type can`."""
        def point(s: Segments) -> str:      # Linux never samples later than asked
            return f"{math.ceil(round(s.sample_point * 1000, 6)) / 1000:g}"

        args = ["bitrate", str(self.bitrate), "sample-point", point(self.nominal),
                "sjw", str(self.nominal.jump)]
        if self.data:
            args += ["dbitrate", str(self.data_bitrate), "dsample-point", point(self.data),
                     "dsjw", str(self.data.jump)]
        return args + ["fd", "on" if self.fd else "off",
                       "listen-only", "on" if listen_only else "off"]

    def is_set(self, info: dict, listen_only: bool) -> bool:
        """Whether Linux has these values already (info_data of `ip -json`)."""
        def same(have: dict | None, want: Segments | None, rate: int | None) -> bool:
            if want is None:
                return True
            return (have is not None and have.get("bitrate") == rate
                    and have.get("brp") == want.prescaler and have.get("sjw") == want.jump
                    and have.get("phase_seg2") == want.after)

        modes = set(info.get("ctrlmode") or ()) - {"TDC-AUTO", "BERR-REPORTING"}
        wanted = {"FD"} if self.fd else set()
        if listen_only:
            wanted.add("LISTEN-ONLY")
        return (modes == wanted and same(info.get("bittiming"), self.nominal, self.bitrate)
                and same(info.get("data_bittiming"), self.data, self.data_bitrate))

    def python_can(self) -> can.BitTiming | can.BitTimingFd:
        n, d = self.nominal, self.data
        if d is None:
            return can.BitTiming(CLOCK, n.prescaler, n.before, n.after, n.jump)
        return can.BitTimingFd(CLOCK, n.prescaler, n.before, n.after, n.jump,
                               d.prescaler, d.before, d.after, d.jump)
