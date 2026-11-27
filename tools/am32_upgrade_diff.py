#!/usr/bin/env python3
"""Compare this port's firmware/Src/main.c against AM32's upstream main.c.

Why this exists
---------------
AI8051U cannot build AM32's main.c unmodified: C251 is C90, and 2.21 uses
designated initialisers (15), _Static_assert (1), `for (int i = ...)` (5), plus
192 flat `eepromBuffer.<field>` accesses against this port's nested
`eepromBuffer.eeppack.<field>`, plus 169 global definitions that collide with
definitions already in Mcu/8051u/.  There is no header or macro that bridges that
last group -- a `#define eepromBuffer` breaks both sides.

So this port's main.c is a permanent fork, not a thin adaptation.  Pretending
otherwise is how a version bump becomes a rewrite: the last one cost seven failed
hypotheses before the `rising` polarity was found.

What this script does about it: given the old and new upstream main.c, it says
which functions upstream changed, and of those, which ones this port has also
changed.  That is the review list for a version bump -- everything else can be
copied over mechanically or ignored.

Usage
-----
    # What does a version bump touch?
    python3 tools/am32_upgrade_diff.py \\
        --old firmware/AM32Core/upstream/Src/main.c \\
        --new /path/to/am32-2.22/Src/main.c

    # Just list which functions this port has modified
    python3 tools/am32_upgrade_diff.py --port-only

Exit codes: 0 = nothing to review, 1 = review needed, 2 = usage error.
"""

import argparse
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)                      # repo root
FW = os.path.join(REPO, "firmware")
PORT_MAIN = os.path.join(FW, "Src", "main.c")
UPSTREAM_MAIN = os.path.join(FW, "AM32Core", "upstream", "Src", "main.c")

# Comment prefixes that mark this port's edits.  Keep in sync with
# firmware/AM32Core/compat/README.md.
MARKERS = ("[Direct App]", "[compat]", "[bisect]")

# Functions whose body this port rewrote or gated.  Declared rather than derived,
# because "did we change it" has to be answerable when the marker comments are
# incomplete -- and they will be.
FUNC_RE = re.compile(
    r"^(?:static\s+)?(?:void|int|char|bool|"
    r"u?int(?:8|16|32)_t|int(?:8|16|32)_t|fastPID)\s+\**(\w+)\s*\([^;]*\)\s*$")


def functions(path: str) -> dict:
    """name -> (start_line, end_line, body_lines), 1-based inclusive."""
    try:
        lines = open(path, encoding="utf-8", errors="replace").read().split("\n")
    except OSError:
        return {}
    out = {}
    for i, line in enumerate(lines):
        m = FUNC_RE.match(line.rstrip())
        if not m:
            continue
        name = m.group(1)
        depth = 0
        began = False
        for j in range(i, len(lines)):
            code = re.sub(r"//.*$", "", lines[j])
            depth += code.count("{") - code.count("}")
            if "{" in code:
                began = True
            if began and depth == 0:
                out[name] = (i + 1, j + 1, lines[i:j + 1])
                break
    return out


def normalise(body: list) -> list:
    """Strip comments and blank lines so formatting churn is not a difference."""
    out = []
    for line in body:
        line = re.sub(r"/\*.*?\*/", " ", line)
        line = re.sub(r"//.*$", "", line)
        line = re.sub(r"\s+", " ", line).strip()
        if line:
            out.append(line)
    return out


def markers_in(body: list) -> int:
    return sum(1 for line in body if any(m in line for m in MARKERS))


# Differences that are mechanical -- renaming the EEPROM access path and calling
# this port's platform macros.  They carry no design decision, so a version bump
# can re-apply them with a script instead of a human reading the diff.
MECHANICAL = (
    ("eepromBuffer.eeppack.", "eepromBuffer."),
    ("INTERVAL_TIMER_COUNT()", "INTERVAL_TIMER_COUNT"),
    ("TIMER1_MAX_ARR", "TIMER1_MAX_ARR"),
    ("comStep(step)", "comStep(step)"),
    ("SET_TEMP_COMP_PWM(", "temp_comp_pwm ="),
)


def classify(port_body: list, upstream_body: list) -> str:
    """Rough label for why a function differs: mechanical, marker, or logic."""
    a = normalise(port_body)
    b = normalise(upstream_body)
    # Undo the mechanical renames in the port copy; if the result matches
    # upstream, the difference was only renaming.
    undone = []
    for line in a:
        for mine, theirs in MECHANICAL:
            line = line.replace(mine, theirs)
        # This port's macros are function-like; upstream's are object-like.
        # Undo by dropping the call parentheses, not by adding them.
        line = re.sub(r"\bINTERVAL_TIMER_COUNT\s*\(\s*\)", "INTERVAL_TIMER_COUNT", line)
        line = re.sub(r"\bSET_TEMP_COMP_PWM\s*\(([^;]*)\)", r"temp_comp_pwm = \1", line)
        undone.append(line)
    if undone == b:
        return "mechanical only"
    if markers_in(port_body):
        return "%d marker(s)" % markers_in(port_body)
    return "logic, no marker"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", help="baseline upstream main.c")
    ap.add_argument("--new", help="upstream main.c of the version you are moving to")
    ap.add_argument("--port", default=PORT_MAIN, help="this port's main.c")
    ap.add_argument("--port-only", action="store_true",
                    help="only report which functions this port has modified")
    args = ap.parse_args()

    port = functions(args.port)
    if not port:
        print("cannot read %s" % args.port)
        return 2

    old_path = args.old or UPSTREAM_MAIN
    old = functions(old_path)
    if not old:
        print("cannot read upstream baseline %s" % old_path)
        return 2

    # Which functions does this port differ from, relative to the baseline?
    changed = []
    for name, (_, _, body) in sorted(port.items()):
        if name not in old:
            changed.append((name, "port-only function"))
            continue
        if normalise(body) != normalise(old[name][2]):
            changed.append((name, classify(body, old[name][2])))

    print("port main.c: %d functions, upstream baseline: %d" % (len(port), len(old)))
    print("\nfunctions this port has changed (%d):" % len(changed))
    for name, why in changed:
        print("  %-26s %s" % (name, why))

    if args.port_only or not args.new:
        if not args.port_only:
            print("\npass --new <main.c> to see what a version bump would touch")
        return 0

    new = functions(args.new)
    if not new:
        print("\ncannot read %s" % args.new)
        return 2

    # Which functions did upstream change between the two versions?
    upstream_changed = set()
    for name, (_, _, body) in new.items():
        if name not in old:
            upstream_changed.add(name)
        elif normalise(body) != normalise(old[name][2]):
            upstream_changed.add(name)
    for name in old:
        if name not in new:
            upstream_changed.add(name)

    port_changed = {name for name, _ in changed}
    both = sorted(upstream_changed & port_changed)
    upstream_only = sorted(upstream_changed - port_changed)
    port_only = sorted(port_changed - upstream_changed)

    print("\nupstream changed %d function(s) between the two versions"
          % len(upstream_changed))
    print("\n*** needs manual review: changed on both sides (%d)" % len(both))
    for name in both:
        note = dict(changed).get(name, "")
        print("  %-26s %s" % (name, note))
    if upstream_only:
        print("\nupstream changed, this port did not -- take theirs (%d)"
              % len(upstream_only))
        for name in upstream_only:
            print("  %s" % name)
    if port_only:
        print("\nthis port changed, upstream did not -- keep ours (%d)"
              % len(port_only))
        for name in port_only:
            print("  %s" % name)

    return 1 if both else 0


if __name__ == "__main__":
    sys.exit(main())
