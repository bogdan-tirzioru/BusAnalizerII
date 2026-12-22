#!/usr/bin/env python3
"""Check that the BA1 generator_CAN accepted the commands run_hil.sh sent.

  check_cangen.py --log cangen.log [--cmd "can fd 1m 5m" --cmd 50 ...]

Fails (exit 1) when the generator
  - answered "Unknown command", "CAN command failed", "Command too long" or
    "TRAFFIC invalid" to any command,
  - never printed its 'CAN STATUS' line (it is not responding: replug the
    CH340 or check the port), or
  - reports a CAN mode or bit rate other than the last 'can ...' command
    asked for.
"""

import argparse
import re
import sys

STAMP = re.compile(r"^\[\s*\d+\.\d+\]\s?")
RATES = {"125k": 125000, "250k": 250000, "500k": 500000, "1m": 1000000,
         "2m": 2000000, "4m": 4000000, "5m": 5000000}
REJECT = re.compile(r"Unknown command|CAN command failed|Command too long|"
                    r"TRAFFIC invalid")


def expected_status(cmds):
    """(mode, nominal, data) wanted by the last 'can ...' command, or None."""
    want = None
    for c in cmds:
        if c.strip().lower() == "defaults":
            want = ("FD+BRS", RATES["1m"], RATES["5m"])
            continue
        w = c.strip().lower().split()
        if len(w) == 3 and w[0] == "can" and w[1] == "classic" and w[2] in RATES:
            want = ("CLASSIC", RATES[w[2]], None)
        elif (len(w) == 4 and w[0] == "can" and w[1] == "fd"
              and w[2] in RATES and w[3] in RATES):
            want = ("FD+BRS", RATES[w[2]], RATES[w[3]])
    return want


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--log", required=True)
    p.add_argument("--cmd", action="append", default=[])
    a = p.parse_args()

    with open(a.log, encoding="utf-8", errors="replace") as f:
        lines = [STAMP.sub("", l.rstrip("\n")) for l in f]

    problems = []
    sent = None
    for line in lines:
        if line.startswith(">>> "):
            sent = line[4:]
        elif REJECT.search(line):
            problems.append(f"generator rejected '{sent}': {line.strip()}")

    status = [l for l in lines if l.startswith("CAN STATUS")]
    if not status:
        problems.append("no 'CAN STATUS' reply: generator not responding "
                        "(wrong port, or the CH340 needs a replug)")
    else:
        want = expected_status(a.cmd)
        if want:
            mode, nominal, data = want
            s = status[-1]
            got_mode = re.search(r"mode=(\S+)", s)
            got_nom = re.search(r"nominal=(\d+)", s)
            got_data = re.search(r"data=(\d+)", s)
            if (not got_mode or got_mode.group(1) != mode
                    or not got_nom or int(got_nom.group(1)) != nominal
                    or (data is not None
                        and (not got_data or int(got_data.group(1)) != data))):
                problems.append(f"generator status does not match the command: "
                                f"want mode={mode} nominal={nominal}"
                                f"{'' if data is None else f' data={data}'}, "
                                f"got: {s.strip()}")

    if problems:
        for msg in problems:
            print(f"CAN GENERATOR: FAIL: {msg}")
        return 1
    print(f"CAN GENERATOR: OK: {status[-1].strip()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
