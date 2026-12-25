#!/usr/bin/env python3
"""Pass/fail check of a captured console log against an expectation file.

  check_log.py --rules hil/expect/hyperram.rules --log console.log \
      [--summary summary.txt]

Rule file: one rule per line, '#' starts a comment. Regexes are Python
syntax and are matched against each log line without its time stamp.

  require  <regex>          some line must match
  forbid   <regex>          no line may match
  order    <regex>          the 'order' lines must appear in this order
  min_last <value> <regex>  the regex has one number group; its value on
                            the LAST matching line must be >= value
  max_last <value> <regex>  same, must be <= value
  max_all  <value> <regex>  same, on EVERY matching line
  start    <regex>          the board's first line after the reset: everything
                            before it is from the previous run and is not
                            checked. Fails when it is missing
  include  <file>           read rules from another file (relative path)
  stop     <regex>          not checked here: run_hil.sh ends the capture
                            early when a console line matches it

Exit code 0 when every rule holds, 1 when one fails, 2 on a bad rule file.
"""

import argparse
import os
import re
import sys

STAMP = re.compile(r"^\[\s*\d+\.\d+\]\s?")


def load_rules(path, seen=None):
    seen = seen or set()
    path = os.path.abspath(path)
    if path in seen:
        raise ValueError(f"include loop at {path}")
    seen.add(path)
    rules = []
    with open(path, encoding="utf-8") as f:
        for n, raw in enumerate(f, 1):
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            kind, _, rest = line.partition(" ")
            rest = rest.strip()
            where = f"{os.path.basename(path)}:{n}"
            if kind == "stop":
                continue
            if kind == "include":
                rules += load_rules(os.path.join(os.path.dirname(path), rest), seen)
            elif kind in ("require", "forbid", "order", "start"):
                rules.append((kind, None, re.compile(rest), where))
            elif kind in ("min_last", "max_last", "max_all"):
                value, _, regex = rest.partition(" ")
                rx = re.compile(regex.strip())
                if rx.groups < 1:
                    raise ValueError(f"{where}: {kind} needs a (number) group")
                rules.append((kind, float(value), rx, where))
            else:
                raise ValueError(f"{where}: unknown rule '{kind}'")
    return rules


def check(rules, lines):
    results = []
    order_pos = -1
    for rx in [r[2] for r in rules if r[0] == "start"]:
        found = [(i, rx.search(l)) for i, l in enumerate(lines) if rx.search(l)]
        if found:       # emptied, not removed, so the line numbers stay right
            i, m = found[0]
            lines = [""] * i + [lines[i][m.start():]] + list(lines[i + 1:])
    for kind, value, rx, where in rules:
        hits = [(i, l) for i, l in enumerate(lines) if rx.search(l)]
        ok, detail = True, ""
        if kind in ("require", "start"):
            ok = bool(hits)
            detail = f"line {hits[0][0] + 1}" if ok else "not found"
        elif kind == "forbid":
            ok = not hits
            detail = "absent" if ok else f"line {hits[0][0] + 1}: {hits[0][1].strip()}"
        elif kind == "order":
            later = [h for h in hits if h[0] > order_pos]
            ok = bool(later)
            if ok:
                order_pos = later[0][0]
                detail = f"line {order_pos + 1}"
            else:
                detail = "not found after previous 'order' line"
        else:
            if not hits:
                ok, detail = False, "no matching line"
            else:
                nums = [(i, float(rx.search(l).group(1))) for i, l in hits]
                if kind == "min_last":
                    i, v = nums[-1]
                    ok = v >= value
                    detail = f"last={v:g} (line {i + 1}), need >= {value:g}"
                elif kind == "max_last":
                    i, v = nums[-1]
                    ok = v <= value
                    detail = f"last={v:g} (line {i + 1}), need <= {value:g}"
                else:
                    bad = [(i, v) for i, v in nums if v > value]
                    ok = not bad
                    detail = (f"all {len(nums)} <= {value:g}" if ok else
                              f"line {bad[0][0] + 1} has {bad[0][1]:g} > {value:g}")
        results.append((ok, kind, rx.pattern, detail, where))
    return results


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--rules", required=True)
    p.add_argument("--log", required=True)
    p.add_argument("--summary")
    args = p.parse_args()

    try:
        rules = load_rules(args.rules)
    except (OSError, ValueError, re.error) as e:
        print(f"Bad rule file: {e}", file=sys.stderr)
        return 2

    with open(args.log, encoding="utf-8", errors="replace") as f:
        lines = [STAMP.sub("", l.rstrip("\n")) for l in f]

    results = check(rules, lines)
    failed = [r for r in results if not r[0]]
    out = [f"HIL check: {args.rules} on {args.log} ({len(lines)} lines)"]
    for ok, kind, pattern, detail, where in results:
        out.append(f"  {'PASS' if ok else 'FAIL'}  {kind:<8} {pattern!r}  -> {detail}  [{where}]")
    out.append(f"RESULT: {'PASS' if not failed else 'FAIL'} "
               f"({len(results) - len(failed)}/{len(results)} rules)")
    text = "\n".join(out)
    print(text)
    if args.summary:
        with open(args.summary, "w", encoding="utf-8") as f:
            f.write(text + "\n")
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
