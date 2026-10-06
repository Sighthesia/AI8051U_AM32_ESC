#!/usr/bin/env python3
"""Verify the cross-context (ISR) data contract of the AM32 ESC port.

Context
-------
This board runs the same AM32 2.21 logic on an AI8051U with five interrupt
sources that all reach AM32 state:

  * main   -- the `while (1)` loop in main()
  * TMR4   -- 20kHz, calls tenKhzRoutine()      (stc8051u_it.c)
  * CMP    -- BEMF zero cross, calls interruptRoutine()
  * TMR0   -- commutation timer, calls PeriodElapsedCallback()
  * ADC    -- calls ADC_IRQHandler_body()       (adc.c)
  * UART1  -- calls escSerialRxIsr() only; frame handling runs in main

Every variable written by one of those contexts and read by another one is a
shared-state variable.  C251 is a plain single-core compiler: without
`volatile` it is free to keep such a variable in a register across a loop or
across a call, and the main context can then act on a stale copy.  That is a
real bug class on this port (the 20kHz ISR is the same priority tier as the
main loop's assumptions, and the commutation chain rewrites these values from
two different ISRs), so every declaration of a shared variable must carry
`volatile` -- the definition *and* every `extern` view of it.

What this script does
---------------------
It parses the C sources (comments and string/char literals blanked out first,
so a mention inside a comment can never satisfy a check), collects every
*file-scope* declaration of the listed variables, and asserts for each one:

  1. it is declared with `volatile`;
  2. its base type is the expected width (a qualifier-only change must not
     silently also change the width or the memory space);
  3. the expected definition site and the expected `extern` sites all exist
     (a deleted declaration must fail, not just a missing qualifier);
  4. no *other* file declares it -- a new translation unit that re-declares a
     shared variable without the qualifier would otherwise be invisible.

Run:
    python3 tools/verify-isr-shared-state.py
    python3 tools/verify-isr-shared-state.py --selftest

The `--selftest` mode runs the same checks against deliberately broken copies
of the tree (commented-out definition, qualifier dropped from an `extern`,
width changed) and requires every mutation to be rejected, so a future
weakening of the parser cannot turn this gate into a no-op.
"""
import argparse
import bisect
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# Directories that hold port sources.  app/libraries is the vendored Seekfree
# SDK: read-only, and it declares none of these symbols (checked below).
SCAN_DIRS = ("app/Src", "app/Inc", "app/Mcu", "app/target")
VENDORED_DIRS = ("app/libraries",)

# Every switch that may appear between the start of a declaration and its
# type.  Kept explicit so an unknown qualifier is reported instead of being
# silently ignored.
QUALIFIERS = ("extern", "static", "volatile", "const", "register",
              "code", "xdata", "idata", "pdata", "edata", "hdata", "data")

MEMORY_SPACES = ("code", "xdata", "idata", "pdata", "edata", "hdata", "data")

# name -> (base type, array size or None, storage space or None,
#          definition file, {extern file: expected storage space or None})
#
# Execution-context audit (why each one is volatile) is recorded in
# .superpowers/sdd/2026-10-05-am32-coreboard-stabilization/task-3-report.md
SHARED = {
    "ADC_raw_volts": (
        "uint16_t", None, None,
        "app/Mcu/8051u/Src/adc.c",
        {"app/Mcu/8051u/Inc/adc.h": None, "app/Inc/signal.h": None},
    ),
    "ADC_raw_current": (
        "uint16_t", None, None,
        "app/Mcu/8051u/Src/adc.c",
        {"app/Mcu/8051u/Inc/adc.h": None},
    ),
    "commutation_interval": (
        "uint16_t", None, None,
        "app/Src/main.c",
        {"app/Mcu/8051u/Inc/commutate.h": None, "app/Inc/dshot.h": None},
    ),
    "commutation_intervals": (
        "uint16_t", "6", None,
        "app/Src/main.c",
        {"app/Mcu/8051u/Inc/commutate.h": None},
    ),
    "lastzctime": (
        "uint16_t", None, None,
        "app/Src/main.c",
        {"app/Mcu/8051u/Inc/commutate.h": None},
    ),
    "thiszctime": (
        "uint16_t", None, None,
        "app/Src/main.c",
        {"app/Mcu/8051u/Inc/commutate.h": None},
    ),
    "waitTime": (
        "uint16_t", None, None,
        "app/Src/main.c",
        {"app/Mcu/8051u/Inc/commutate.h": None},
    ),
    "step": (
        "char", None, None,
        "app/Src/main.c",
        {"app/Mcu/8051u/Inc/commutate.h": None},
    ),
    "bemfcounter": (
        "uint8_t", None, None,
        "app/Src/main.c",
        {"app/Mcu/8051u/Inc/commutate.h": None},
    ),
    "old_routine": (
        "char", None, None,
        "app/Src/main.c",
        {"app/Mcu/8051u/Inc/commutate.h": None},
    ),
    "running": (
        "uint8_t", None, None,
        "app/Src/main.c",
        {
            "app/Inc/common.h": None,
            "app/Src/motor_test.c": None,
            "app/Mcu/8051u/Src/debug_uart.c": None,
        },
    ),
    "input": (
        "uint16_t", None, None,
        "app/Src/main.c",
        {"app/Inc/common.h": None},
    ),
    "signaltimeout": (
        "uint16_t", None, None,
        "app/Src/main.c",
        {
            "app/Inc/common.h": None,
            "app/Src/motor_test.c": None,
            "app/Src/esc_serial.c": None,
        },
    ),
    "PROCESS_ADC_FLAG": (
        "uint8_t", None, None,
        "app/Src/main.c",
        {},
    ),
    # BEMF zero-cross counter. Written from the CMP ISR path in main.c
    # (interruptRoutine) *and* from the main loop, read from the commutation
    # timeout decisions in main.c and from the two diagnostic readers
    # (debug_uart.c's `status` / `report`, esc_serial.c's boot report). Its
    # definition and those three views are volatile; esc_serial.c's view was
    # not, which is a type mismatch in C and lets the compiler assume a stale
    # value across a call in the only translation unit that reported the count
    # on the shared bus. Pinned here so it cannot come back.
    "zero_crosses": (
        "uint32_t", None, None,
        "app/Src/main.c",
        {
            "app/Mcu/8051u/Inc/commutate.h": None,
            "app/Src/esc_serial.c": None,
            "app/Mcu/8051u/Src/debug_uart.c": None,
        },
    ),
}

DECL_RE = re.compile(
    r"^[ \t]*"
    r"(?P<quals>(?:(?:%s)[ \t]+)*)"
    r"(?P<type>[A-Za-z_]\w*)"
    r"(?P<ptr>[ \t]*\*+[ \t]*)?"
    r"[ \t]+(?P<name>%s)"
    r"(?P<arr>[ \t]*\[[ \t]*[0-9]*[ \t]*\])?"
    r"[ \t]*(?P<end>=|;)"
    % ("|".join(QUALIFIERS), "|".join(sorted(SHARED, key=len, reverse=True)))
)


class Failure(Exception):
    pass


def report(problems):
    """Every problem in one error, so a baseline run lists the full gap."""
    if not problems:
        return
    head = "%d problem(s):\n  - %s" % (len(problems), "\n  - ".join(problems))
    raise Failure(head)


def blank_noncode(text):
    """Blank out comments, string and char literals; keep line structure.

    Newlines survive, so line numbers stay usable and a fragment taken from a
    comment can never look like code.
    """
    out = []
    i = 0
    n = len(text)
    state = "code"
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if state == "code":
            if ch == "/" and nxt == "*":
                state, out, i = "block", out + ["  "], i + 2
                continue
            if ch == "/" and nxt == "/":
                state, out, i = "line", out + ["  "], i + 2
                continue
            if ch == '"':
                state = "str"
                out.append(" ")
                i += 1
                continue
            if ch == "'":
                state = "chr"
                out.append(" ")
                i += 1
                continue
            out.append(ch)
            i += 1
            continue
        if state == "block":
            if ch == "*" and nxt == "/":
                state = "code"
                out.append("  ")
                i += 2
                continue
            out.append("\n" if ch == "\n" else " ")
            i += 1
            continue
        if state == "line":
            if ch == "\n":
                state = "code"
                out.append("\n")
            else:
                out.append(" ")
            i += 1
            continue
        # inside a string / char literal: only the newlines survive
        if ch == "\\" and nxt:
            out.append("  " if nxt != "\n" else "\n")
            i += 2
            continue
        out.append("\n" if ch == "\n" else " ")
        if (state == "str" and ch == '"') or (state == "chr" and ch == "'"):
            state = "code"
        i += 1
    return "".join(out)


def file_scope_declarations(text):
    """Yield (offset, statement) for every file-scope declaration statement.

    Depth tracking keeps struct members (`esc_reset_diag_t.signaltimeout`),
    function bodies and local declarations out: only what a translation unit
    can legally declare at file scope is considered.
    """
    code = blank_noncode(text)
    # Line continuations would otherwise split a declaration in two.
    code = re.sub(r"\\\n", " ", code)

    depth = 0
    start = 0
    for idx, ch in enumerate(code):
        if ch == "{":
            if depth == 0:
                head = code[start:idx]
                if head.strip():
                    yield start, head
                start = idx + 1
            depth += 1
            continue
        if ch == "}":
            depth = max(0, depth - 1)
            if depth == 0:
                start = idx + 1
            continue
        if ch == ";" and depth == 0:
            stmt = code[start:idx + 1]
            if stmt.strip():
                yield start, stmt
            start = idx + 1
    tail = code[start:]
    if depth == 0 and tail.strip():
        yield start, tail


def collect(sources):
    """{relpath: text} -> {name: [decl_info]}"""
    found = {}
    for relpath in sorted(sources):
        text = sources[relpath]
        newlines = [i for i, ch in enumerate(blank_noncode(text)) if ch == "\n"]
        for offset, stmt in file_scope_declarations(text):
            pos = 0
            for line in stmt.splitlines(keepends=True):
                lineno = bisect.bisect_right(newlines, offset + pos) + 1
                pos += len(line)
                if not line.strip():
                    continue
                match = DECL_RE.match(line)
                if not match:
                    continue
                name = match.group("name")
                quals = match.group("quals").split()
                unknown = [q for q in quals if q not in QUALIFIERS]
                if unknown:
                    raise Failure("%s:%d unknown qualifier(s) %s"
                                  % (relpath, lineno, unknown))
                arr = match.group("arr")
                arr = arr.strip()[1:-1].strip() if arr else None
                found.setdefault(name, []).append({
                    "file": relpath,
                    "line": lineno,
                    "quals": quals,
                    "type": match.group("type"),
                    "ptr": bool(match.group("ptr")),
                    "array": arr,
                    "extern": "extern" in quals,
                    "init": match.group("end") == "=",
                    "text": line.strip(),
                })
    return found


def load_sources():
    sources = {}
    for base in SCAN_DIRS:
        for path in sorted((ROOT / base).rglob("*")):
            if path.suffix in (".c", ".h") and path.is_file():
                sources[str(path.relative_to(ROOT))] = path.read_text(
                    encoding="utf-8", errors="replace")
    for base in VENDORED_DIRS:
        for path in sorted((ROOT / base).rglob("*")):
            if path.suffix in (".c", ".h") and path.is_file():
                sources[str(path.relative_to(ROOT))] = path.read_text(
                    encoding="utf-8", errors="replace")
    if not sources:
        raise Failure("no sources found under %s" % ", ".join(SCAN_DIRS))
    return sources


def check(sources):
    found = collect(sources)
    problems = []

    for name in sorted(SHARED):
        base_type, array, storage, def_file, externs = SHARED[name]
        sites = found.get(name, [])
        if not sites:
            problems.append("%s: no file-scope declaration found" % name)
            continue

        # 3. expected sites must exist, and nothing outside them.
        by_file = {}
        for site in sites:
            by_file.setdefault(site["file"], []).append(site)

        defs = [s for s in sites if not s["extern"]]
        if len(defs) != 1:
            problems.append(
                "%s: expected exactly one definition, found %d (%s)"
                % (name, len(defs),
                   ", ".join("%s:%d" % (s["file"], s["line"]) for s in defs)))
            continue
        if defs[0]["file"] != def_file:
            problems.append("%s: definition is in %s, expected %s"
                            % (name, defs[0]["file"], def_file))
            continue
        if "static" in defs[0]["quals"]:
            # a static definition would leave every extern view unlinkable
            problems.append("%s: definition at %s:%d is static"
                            % (name, def_file, defs[0]["line"]))

        expected_files = set(externs) | {def_file}
        extra = sorted(set(by_file) - expected_files)
        if extra:
            problems.append(
                "%s: unlisted declaration(s) in %s -- add them to the expected "
                "table or drop the declaration" % (name, ", ".join(extra)))
        missing = sorted(expected_files - set(by_file))
        if missing:
            problems.append("%s: missing declaration(s) in %s"
                            % (name, ", ".join(missing)))

        for relpath in sorted(expected_files):
            for site in by_file.get(relpath, []):
                where = "%s:%d" % (relpath, site["line"])
                # 1. qualifier
                if "volatile" not in site["quals"]:
                    problems.append(
                        "%s: %s declared without volatile -> %s"
                        % (name, where, site["text"]))
                # 2. width / memory space unchanged
                if site["type"] != base_type or site["ptr"]:
                    problems.append(
                        "%s: %s changed type to '%s%s' (expected %s)"
                        % (name, where, site["type"],
                           " *" if site["ptr"] else "", base_type))
                if site["array"] != array:
                    problems.append("%s: %s array bound is %r (expected %r)"
                                    % (name, where, site["array"], array))
                want_space = storage if relpath == def_file else externs[relpath]
                got_spaces = [q for q in site["quals"] if q in MEMORY_SPACES]
                if got_spaces != ([want_space] if want_space else []):
                    problems.append(
                        "%s: %s memory space changed to %r (expected %r)"
                        % (name, where, got_spaces,
                           [want_space] if want_space else []))
                if relpath in externs and (site["init"]
                                           or "static" in site["quals"]):
                    problems.append(
                        "%s: %s is not a plain extern declaration -> %s"
                        % (name, where, site["text"]))

    report(problems)
    return found


def sub(pattern, repl):
    """A mutation that must actually match, so a stale selftest is loud."""
    def apply(text):
        mutated, count = re.subn(pattern, repl, text, count=1,
                                 flags=re.MULTILINE)
        if count != 1:
            raise Failure("selftest: pattern %r did not match" % pattern)
        return mutated
    return apply


MUTATIONS = (
    # a comment must never satisfy the checker
    ("definition commented out",
     "app/Mcu/8051u/Src/adc.c",
     sub(r"^(volatile uint16_t ADC_raw_volts\s*= 0;)$",
         r"/* \1 */")),
    # ... and neither must a comment that mentions the right qualifier
    ("volatile moved into a comment",
     "app/Mcu/8051u/Inc/commutate.h",
     sub(r"^(extern volatile char   step;)",
         r"extern char   step; /* volatile char step; */")),
    ("qualifier dropped from one extern view",
     "app/Src/esc_serial.c",
     sub(r"^extern volatile uint16_t signaltimeout;",
         "extern uint16_t signaltimeout;")),
    ("width changed",
     "app/Src/main.c",
     sub(r"^volatile uint16_t commutation_interval = 12500;",
         "volatile uint8_t commutation_interval = 12500;")),
    ("array bound changed",
     "app/Src/main.c",
     sub(r"^volatile uint16_t commutation_intervals\[6\]",
         "volatile uint16_t commutation_intervals[5]")),
    ("declaration deleted",
     "app/Inc/common.h",
     sub(r"^extern volatile uint16_t input;\n", "")),
    ("undeclared re-declaration added",
     "app/Src/esc_serial.c",
     sub(r"^(extern volatile uint16_t signaltimeout;)",
         r"\1\nextern uint16_t commutation_intervals[6];")),
    # The exact defect the final review found: the esc_serial.c view of
    # zero_crosses carried no volatile while the definition and the other two
    # views did.
    ("qualifier dropped from the zero_crosses view",
     "app/Src/esc_serial.c",
     sub(r"^extern volatile uint32_t zero_crosses;",
         "extern uint32_t zero_crosses;")),
    ("zero_crosses declaration deleted",
     "app/Mcu/8051u/Inc/commutate.h",
     sub(r"^extern volatile uint32_t zero_crosses;\n", "")),
    ("zero_crosses narrowed to 16 bits",
     "app/Src/main.c",
     sub(r"^volatile uint32_t zero_crosses;",
         "volatile uint16_t zero_crosses;")),
    # ... and the debug_uart.c view is a real expected site, not just a
    # declaration the parser happens to skip: a shared variable declared
    # anywhere else is reported.
    ("undeclared re-declaration added to the debug view",
     "app/Mcu/8051u/Src/debug_uart.c",
     sub(r"^(extern volatile uint32_t zero_crosses;)",
         r"\1\nextern volatile uint16_t thiszctime;")),
)


def selftest():
    sources = load_sources()
    try:
        check(sources)
    except Failure as exc:
        raise Failure("selftest: baseline tree must pass, got: %s" % exc)
    for label, relpath, mutate in MUTATIONS:
        broken = dict(sources)
        broken[relpath] = mutate(broken[relpath])
        try:
            check(broken)
        except Failure:
            print("  rejected: %s (%s)" % (label, relpath))
            continue
        raise Failure("selftest: mutation %r was accepted" % label)
    print("selftest ok: %d mutations, all rejected" % len(MUTATIONS))


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--selftest", action="store_true",
                        help="prove the checker rejects broken declarations")
    args = parser.parse_args()

    try:
        if args.selftest:
            selftest()
        else:
            check(load_sources())
    except Failure as exc:
        print("FAIL: %s" % exc)
        return 1
    print("OK: %d shared ISR variables carry volatile in every declaration"
          % len(SHARED))
    return 0


if __name__ == "__main__":
    sys.exit(main())
