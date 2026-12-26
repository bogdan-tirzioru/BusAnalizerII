"""Reads the error frames of BA2, which look like those of Linux (linux/can/error.h)."""
from __future__ import annotations

from dataclasses import dataclass

CRTL, PROT, ACK, BUSOFF, BUSERROR, RESTARTED, CNT = 0x04, 0x08, 0x20, 0x40, 0x80, 0x100, 0x200
BA2_STOPPED = 0xBA            # in data[0] of a bus-off frame
OVERFLOW, WARNING, PASSIVE = 0x01, 0x04 | 0x08, 0x10 | 0x20


@dataclass(frozen=True)
class BusError:
    lost: int = 0                 # frames that BA2 did not bring to the PC
    state: str | None = None      # the bus state from now on, None = as before
    text: str = ""                # what was wrong on the bus, "" = nothing
    timestamp: float = 0.0
    stopped: bool = False         # BA2 had a fault, no more frames will come

    @classmethod
    def decode(cls, can_id: int, data: bytes, timestamp: float = 0.0) -> BusError:
        data = bytes(data).ljust(8, b"\0")
        if can_id == CNT:         # only from BA2 (gs_usb_app.c)
            return cls(max(1, int.from_bytes(data[2:6], "little")), timestamp=timestamp)
        state = None
        if can_id & RESTARTED:
            state = "active"
        elif can_id & BUSOFF:
            state = "bus-off"
        elif can_id & CRTL and not data[1] & OVERFLOW:
            # Overflow: the Linux driver adds this frame to the one of BA2 above.
            state = "passive" if data[1] & PASSIVE else "warning" if data[1] & WARNING else "active"
        text = ""
        if can_id & (PROT | BUSERROR | ACK):
            kinds = [name for bit, name in ((0x02, "form"), (0x04, "stuff"), (0x08, "dominant bit"),
                                            (0x10, "recessive bit")) if data[2] & bit]
            if can_id & ACK:
                kinds.append("acknowledge")
            elif data[3] == 0x08:
                kinds.append("checksum")
            text = " and ".join(kinds or ["unknown"]) + " error"
        return cls(0, state, text, timestamp, bool(can_id & BUSOFF) and data[0] == BA2_STOPPED)
