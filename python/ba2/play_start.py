"""Starts a playback that `ba2 play --wait-for-start` has loaded, from another program such
as the next step of a Jenkins job. It needs nothing but Python itself and does not load the
package, which takes longer than everything else:

    python ba2/play_start.py            the same as: ba2 play-start

The program that waits listens on a port of this PC only. Port and key are in a file that
only this user can read."""
from __future__ import annotations

import glob
import json
import os
import secrets
import socket
import sys
import tempfile
import time

PREFIX = "ba2-play-"


def folder() -> str:
    """The same for every step of a job. BA2_PLAY_DIR, when they don't share it."""
    return os.environ.get("BA2_PLAY_DIR") or tempfile.gettempdir()


class Gate:
    """The side that waits."""

    def __init__(self, serial: str | None = None):
        self.key = secrets.token_hex(16)
        self.socket = socket.create_server(("127.0.0.1", 0))
        self.path = os.path.join(folder(), f"{PREFIX}{serial or 'ba2'}.json")
        new = f"{self.path}.{os.getpid()}"
        with open(os.open(new, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600), "w",
                  encoding="utf-8") as f:
            json.dump({"port": self.socket.getsockname()[1], "key": self.key,
                       "pid": os.getpid()}, f)
        os.replace(new, self.path)

    def wait(self, timeout: float | None, alive) -> socket.socket:
        """The connection of the program that starts it, for the answer. alive() is called
        now and then and raises an error when there is nothing left to start."""
        end = None if timeout is None else time.monotonic() + timeout
        self.socket.settimeout(0.5)
        while True:
            try:
                other, _ = self.socket.accept()
            except TimeoutError:
                alive()
                if end is not None and time.monotonic() >= end:
                    raise
                continue
            try:
                other.settimeout(2.0)
                if other.recv(100).decode("ascii", "replace").strip() == self.key:
                    return other
            except OSError:
                pass
            other.close()

    def close(self) -> None:
        self.socket.close()
        try:
            with open(self.path, encoding="utf-8") as f:
                mine = json.load(f)["key"] == self.key
            if mine:
                os.remove(self.path)
        except (OSError, ValueError, KeyError):
            pass


def start(serial: str | None = None, timeout: float = 10.0) -> dict:
    """The answer of the waiting program. Raises RuntimeError."""
    pattern = os.path.join(glob.escape(folder()), f"{PREFIX}{glob.escape(serial or '')}*.json")
    end = time.monotonic() + timeout
    while True:
        found = glob.glob(pattern)
        if len(found) > 1:
            raise RuntimeError("several playbacks wait for the start, choose one with --serial: "
                               + ", ".join(sorted(found)))
        if found:
            try:
                with open(found[0], encoding="utf-8") as f:
                    where = json.load(f)
                with socket.create_connection(("127.0.0.1", where["port"]), 2.0) as s:
                    s.sendall(where["key"].encode() + b"\n")
                    s.settimeout(10.0)
                    answer = s.makefile(encoding="utf-8").readline()
                answer = json.loads(answer)
                if "error" in answer:
                    raise RuntimeError(answer["error"])
                return answer
            except (OSError, ValueError, KeyError):
                pass                          # left behind, or it has just gone
        if time.monotonic() >= end:
            raise RuntimeError(f"no playback waits for the start (looked for {pattern})")
        time.sleep(0.02)


def main(argv: list[str] | None = None) -> int:
    argv = sys.argv[1:] if argv is None else argv
    if argv and (len(argv) != 2 or argv[0] != "--serial"):
        print("usage: play_start.py [--serial NUMBER]", file=sys.stderr)
        return 2
    try:
        print(json.dumps(start(argv[1] if argv else None)))
    except RuntimeError as e:
        print(f"ba2: {e}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
