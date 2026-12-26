"""Signals by name, from DBC and ARXML files (read with cantools)."""
from __future__ import annotations

import difflib
import math
import os
from collections.abc import Iterable, Mapping

import cantools

from .errors import Ba2Error
from .frame import FD_LENGTHS, Frame


class Database:
    """The messages of one bus. Several files can be put together."""

    def __init__(self, *paths: str | os.PathLike):
        self._by_name = {}
        self._by_id = {}
        for path in paths:
            try:
                db = cantools.database.load_file(path)
                messages = db.messages
            except (OSError, AttributeError, cantools.database.Error) as e:
                raise Ba2Error(f"can't read {os.fspath(path)}: {e}") from e
            for m in messages:
                key = (m.frame_id, m.is_extended_frame)
                for other in (self._by_name.get(m.name), self._by_id.get(key)):
                    if other is not None:
                        raise Ba2Error(
                            f"{os.fspath(path)}: message {m.name} (0x{m.frame_id:X}) and "
                            f"{other.name} (0x{other.frame_id:X}) have the same name or ID. "
                            "A database can hold one bus only")
                self._by_name[m.name] = m
                self._by_id[key] = m

    @classmethod
    def load(cls, source) -> Database | None:
        """From a Database, a path, or a list of paths."""
        if source is None or isinstance(source, Database):
            return source
        if isinstance(source, (str, os.PathLike)):
            return cls(source)
        return cls(*source)

    @property
    def names(self) -> list[str]:
        return list(self._by_name)

    @property
    def messages(self) -> list:
        """The cantools messages."""
        return list(self._by_name.values())

    def find(self, can_id: int, extended: bool):
        return self._by_id.get((can_id, extended))

    def message(self, name: str):
        """The cantools message."""
        return _pick(self._by_name, name, "message")

    def encode(self, name: str, signals: Mapping[str, float | str] | None = None,
               fd: bool | None = None, brs: bool = True) -> Frame:
        """A frame with these physical values. Signals that are not given have the
        initial value of the file, or raw 0 if it has none."""
        message = self.message(name)
        _no_container(message)
        given = dict(signals or {})
        for s in given:
            signal_of(message, s)
        values = {}
        for s in message.signals:
            value = given.get(s.name)
            if value is None:
                raw = s.raw_initial if s.raw_initial is not None else 0
                value = s.conversion.raw_to_scaled(raw, decode_choices=False)
            values[s.name] = value
        try:
            for s, value in given.items():
                if isinstance(value, str):
                    raw_value(message, s, value)
            used = message.gather_signals(values)
            unused = [s for s in given if s not in used]
            if unused:
                raise Ba2Error(f"{name}: {', '.join(unused)} is not sent with this value of the "
                               "multiplexer signal")
            # An ARXML says what unused bits are. A DBC doesn't, there they are 0.
            data = message.encode(used, padding=message.autosar is not None)
        except (cantools.database.EncodeError, OverflowError, TypeError, ValueError) as e:
            raise Ba2Error(f"{name}: {e}") from e
        if fd is None:
            fd = message.is_fd or len(data) > 8
        if fd:
            data = data.ljust(next(n for n in FD_LENGTHS if n >= len(data)), b"\0")
        return Frame(message.frame_id, data, message.is_extended_frame, fd, fd and brs,
                     database=self)

    def decode(self, frame: Frame) -> dict[str, float | str]:
        raw = self._raw_values(frame)
        message = self.find(frame.id, frame.extended)
        out = {}
        for name, value in raw.items():
            value = message.get_signal_by_name(name).conversion.raw_to_scaled(value)
            out[name] = value if isinstance(value, (int, float)) else str(value)
        return out

    def differences(self, frame: Frame, expected: Mapping[str, float | str]) -> list[str]:
        """What is not as expected, none = all right. A value is right when BA2
        would send the same bits for it, so 0.1 needs no tolerance."""
        try:
            raw = self._raw_values(frame)
        except Ba2Error as e:
            return [str(e)]
        message = self.find(frame.id, frame.extended)
        out = []
        for name, value in expected.items():
            want = raw_value(message, name, value)
            if name not in raw:
                out.append(f"{name} is not in this frame (multiplexed)")
            elif not (raw[name] == want or
                      isinstance(want, float) and math.isclose(raw[name], want, rel_tol=1e-6)):
                out.append(f"{name} = {self.decode(frame)[name]}, not {value}")
        return out

    def check_names(self, message_name: str, signals: Iterable[str]) -> None:
        message = self.message(message_name)
        for s in signals:
            signal_of(message, s)

    def _raw_values(self, frame: Frame) -> dict[str, float]:
        message = self.find(frame.id, frame.extended)
        if message is None:
            raise Ba2Error(f"ID 0x{frame.id:X} is not in the database")
        _no_container(message)
        if frame.remote:
            raise Ba2Error(f"{message.name}: a remote frame has no signals")
        try:
            return message.decode(frame.data, decode_choices=False, scaling=False)
        except (cantools.database.DecodeError, ValueError, KeyError) as e:
            raise Ba2Error(f"{message.name}: can't read {len(frame.data)} data bytes: {e}") from e


def _pick(items: Mapping, name: str, what: str):
    if name in items:
        return items[name]
    close = difflib.get_close_matches(name, items, 3)
    hint = f". Did you mean {' or '.join(close)}?" if close else ""
    raise Ba2Error(f"{what} {name} is not in the database{hint}")


def signal_of(message, name: str):
    return _pick({s.name: s for s in message.signals}, name, f"{message.name}: signal")


def raw_value(message, name: str, value):
    """The number on the bus for a physical value or a name."""
    signal = signal_of(message, name)
    try:
        return signal.conversion.scaled_to_raw(value)
    except (KeyError, TypeError, ValueError) as e:
        names = ", ".join(str(c) for c in (signal.choices or {}).values())
        raise Ba2Error(f"{message.name}: {name} can't be {value!r}. "
                       f"{'Possible names: ' + names if names else 'It needs a number'}") from e


def _no_container(message) -> None:
    if message.is_container:
        raise Ba2Error(f"{message.name} is a container message, which is not supported yet")
