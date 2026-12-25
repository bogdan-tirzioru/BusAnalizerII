#!/usr/bin/env python3
"""Test of the 'start' rule of check_log.py: python3 hil/test_check_log.py"""

import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import check_log  # noqa: E402

RULES = [("start", None, re.compile("BOOT"), ""),
         ("require", None, re.compile("ready"), ""),
         ("forbid", None, re.compile("busOff=[1-9]"), "")]


def verdict(*lines):
    return [r[0] for r in check_log.check(RULES, lines)]


assert verdict("BOOT", "ready", "busOff=0") == [True, True, True]
# Lines of the run before the reset don't count, also when the reset cut one off
assert verdict("busOff=2", "BOOT", "ready") == [True, True, True]
assert verdict("busOff=2BOOT", "ready") == [True, True, True]
assert verdict("ready", "BOOT") == [True, False, True]
# Errors after the reset do, also when the board restarts again later
assert verdict("BOOT", "ready", "busOff=1") == [True, True, False]
assert verdict("BOOT", "ready", "busOff=1", "BOOT") == [True, True, False]
# No reset seen: everything is checked and the check fails
assert verdict("ready", "busOff=2") == [False, True, False]
assert "line 3" in check_log.check(RULES, ["x", "BOOT", "busOff=1"])[2][3]

here = os.path.dirname(os.path.abspath(__file__))
for name in os.listdir(os.path.join(here, "expect")):
    check_log.load_rules(os.path.join(here, "expect", name))
print("check_log: all tests passed")
