from __future__ import annotations

from dataclasses import dataclass, field
from typing import TYPE_CHECKING

import can

from .errors import Ba2Error

if TYPE_CHECKING:
    from .database import Database

FD_LENGTHS = (0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64)


@dataclass(frozen=True)
class Frame:
    """One CAN frame. Two frames are equal when they look the same on the bus."""

    id: int
    data: bytes = b""
    extended: bool = False       # 29-bit ID
    fd: bool = False
    brs: bool = False            # CAN FD with the faster data rate
    remote: bool = False
    timestamp: float = field(default=0.0, compare=False)   # seconds, start of the frame
    channel: str = field(default="", compare=False)        # "J4" or "J5"
    database: Database | None = field(default=None, compare=False, repr=False)

    def __post_init__(self):
        if not 0 <= self.id <= (0x1FFFFFFF if self.extended else 0x7FF):
            raise Ba2Error(f"ID 0x{self.id:X} does not fit in "
                           f"{29 if self.extended else 11} bits")
        if self.remote and (self.fd or self.data):
            raise Ba2Error("a remote frame has no data and can't be CAN FD")
        if self.brs and not self.fd:
            raise Ba2Error("only CAN FD frames can use the faster data rate (brs)")
        if len(self.data) not in (FD_LENGTHS if self.fd else FD_LENGTHS[:9]):
            raise Ba2Error(f"a {'CAN FD' if self.fd else 'classic CAN'} frame can't have "
                           f"{len(self.data)} data bytes")

    @property
    def name(self) -> str | None:
        """Name of the message in the database, None if it isn't there."""
        message = self.database and self.database.find(self.id, self.extended)
        return message.name if message else None

    @property
    def signals(self) -> dict[str, float | str]:
        """Physical values by signal name. Values with a name come as that name."""
        if self.database is None:
            raise Ba2Error("no signals: the channel was opened without a database")
        return self.database.decode(self)

    def __str__(self) -> str:
        can_id = f"{self.id:08X}" if self.extended else f"{self.id:03X}"
        kind = "remote" if self.remote else self.data.hex(" ").upper()
        text = f"{can_id} [{len(self.data)}] {kind}".rstrip()
        return f"{self.name} {text}" if self.name else text

    def to_message(self) -> can.Message:
        return can.Message(arbitration_id=self.id, data=self.data, is_extended_id=self.extended,
                           is_fd=self.fd, bitrate_switch=self.brs, is_remote_frame=self.remote)

    @classmethod
    def from_message(cls, m: can.Message, channel="", database=None) -> Frame:
        return cls(m.arbitration_id, b"" if m.is_remote_frame else bytes(m.data),
                   m.is_extended_id, m.is_fd, m.bitrate_switch, m.is_remote_frame,
                   m.timestamp, channel, database)
