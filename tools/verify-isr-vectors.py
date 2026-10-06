#!/usr/bin/env python3
"""Verify the five ISR vector declarations and their linked locations.

Context
-------
The AI8051U build must contain exactly five interrupt entries (TMR0=1,
UART1=4, ADC=5, TMR4=20, CMP=21), no vector above 31, and the linker must
place each one at the canonical INTVECTOR(0x0000) slot addresses:

    FF000B (1)  FF0023 (4)  FF002B (5)  FF00A3 (20)  FF00AB (21)

Two halves are checked:

  1. Source: app/Mcu/8051u/Src/stc8051u_it.c declares exactly the five
     expected `interrupt N ... using M` handlers, each N in 0..31.
  2. Map: each target's .map lists exactly the five `?PR?IV?N` segments at
     the expected FFxxxx addresses, and both targets agree.

Run:
    python3 tools/verify-isr-vectors.py
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ISR_SRC = ROOT / "app" / "Mcu" / "8051u" / "Src" / "stc8051u_it.c"
MAPS = (ROOT / "app" / "Listings" / "AM32_AI8051U.map",
        ROOT / "app" / "Listings" / "AM32_AI8051U_b.map")

# vector number -> (canonical map address, segment suffix)
EXPECTED = {
    1:  0xFF000B,
    4:  0xFF0023,
    5:  0xFF002B,
    20: 0xFF00A3,
    21: 0xFF00AB,
}


def fail(msg):
    print("FAIL: %s" % msg)
    sys.exit(1)


def check_source():
    text = ISR_SRC.read_text(encoding="utf-8", errors="replace")
    # strip comments so a commented-out `interrupt 16` cannot satisfy
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    found = {}
    for m in re.finditer(r"interrupt\s+(\d+)", text):
        n = int(m.group(1))
        found[n] = found.get(n, 0) + 1
    # Handlers are written `INTERRUPT(SOME_VECTOR)` via the mcu.h macro;
    # resolve the constant names through the vendor header's #defines.
    consts = {}
    for hv in (ROOT / "app" / "libraries" / "zf_common"
               / "stc8051u_32bit.h",):
        for cm in re.finditer(r"#define\s+(\w*_VECTOR)\s+(\d+)",
                              hv.read_text(encoding="utf-8", errors="replace")):
            consts[cm.group(1)] = int(cm.group(2))
    for m in re.finditer(r"INTERRUPT\(\s*(\w+)\s*\)", text):
        name = m.group(1)
        # IST vector aliases in stc8051u_it.h (COM_TIMER_VECTOR etc.):
        # resolve through one or two #define hops (alias -> alias -> number).
        aliases = {}
        it_h = (ROOT / "app" / "Mcu" / "8051u" / "Inc"
                / "stc8051u_it.h").read_text(encoding="utf-8",
                                             errors="replace")
        for am in re.finditer(r"#define\s+(\w+)\s+(\w+)", it_h):
            aliases[am.group(1)] = am.group(2)
        ref = name
        for _ in range(4):
            if ref in consts:
                break
            ref = aliases.get(ref, "")
        if ref in consts:
            n = consts[ref]
            found[n] = found.get(n, 0) + 1
        else:
            fail("stc8051u_it.c: unresolvable vector macro %s" % name)
    extra = sorted(set(found) - set(EXPECTED))
    missing = sorted(set(EXPECTED) - set(found))
    if extra:
        fail("stc8051u_it.c: unexpected interrupt vector(s) %r "
             "(only %s allowed)" % (extra, sorted(EXPECTED)))
    if missing:
        fail("stc8051u_it.c: missing interrupt vector(s) %r" % missing)
    for n, count in found.items():
        if n > 31:
            fail("stc8051u_it.c: vector %d exceeds 31" % n)
        if count != 1:
            fail("stc8051u_it.c: vector %d declared %d times" % (n, count))
    print("source: %s" % ", ".join("vector %d" % n
                                    for n in sorted(found)))


def check_map(path):
    if not path.exists():
        fail("missing %s -- run tools/build-app.sh first" % path)
    text = path.read_text(encoding="utf-8", errors="replace")
    found = {}
    for m in re.finditer(r"^([0-9A-F]{6})H\s+[0-9A-F]{6}H\s+\S+\s+\S+\s+\S+\s+CODE\s+\?PR\?IV\?(\d+)",
                         text, flags=re.M):
        addr, n = int(m.group(1), 16), int(m.group(2))
        found[n] = addr
    if sorted(found) != sorted(EXPECTED):
        fail("%s: expected vector segments %r, found %r"
             % (path.name, sorted(EXPECTED), sorted(found)))
    for n, addr in sorted(found.items()):
        if addr != EXPECTED[n]:
            fail("%s: vector %d at 0x%06X, expected 0x%06X"
                 % (path.name, n, addr, EXPECTED[n]))
        if n > 31:
            fail("%s: vector %d exceeds 31" % (path.name, n))
    print("%s: %s" % (path.name,
                      ", ".join("IV?%d@%06X" % (n, found[n])
                               for n in sorted(found))))
    return found


def main():
    check_source()
    seen = None
    for path in MAPS:
        found = check_map(path)
        if seen is None:
            seen = found
        elif found != seen:
            fail("map mismatch between targets: %s vs %s"
                 % (MAPS[0].name, MAPS[1].name))
    print("OK: five ISR vectors declared and linked at the canonical "
          "slots in both targets")
    return 0


if __name__ == "__main__":
    sys.exit(main())
