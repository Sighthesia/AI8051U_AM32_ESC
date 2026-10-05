#!/usr/bin/env python3
"""Verify the board initialization order of the AM32 ESC port.

Context
-------
`initCorePeripherals()` / `enableCorePeripherals()` are the only place where the
whole AI8051U board is brought up, and their statement order *is* the safety
contract.  Nothing in the C toolchain checks it: reordering two lines keeps the
firmware building, keeps every compiler warning at zero, and produces an image
that passes every other gate in this repository while quietly changing what the
power stage does at reset.  So the order is pinned here instead.

The contract (identical to the pre-refactor body):

    driverDisable -> configSystemClock -> GPIO_Init -> driverDisable
    -> CMP_Init -> PWMA_Init -> TMR0_Init -> TMR1_Init -> TMR4_Init
    -> UN_TIM2_Init -> UN_PWMB_Init -> ADC_Init -> UART1_Init
    -> debugUartInit (service images only) -> IWDG_Init -> EA = 1
    -> clock-fault gate -> driverFaultPresent / optional driverEnable

Why each link in that chain is load bearing:

* `driverDisable()` first, and again right after `GPIO_Init()`: ENABLE_1 is
  pulled down by R17 (10k) and the DRV8320 EN pin is high-active, so the pin
  must leave its quasi-bidirectional reset state (weak pull-up = high) before
  anything else runs.  `GPIO_Init()` reconfigures the whole P3 port, so the
  second call is what puts it back after that port-wide sweep.
* `configSystemClock()` before `GPIO_Init()`: it clears P3M0/P3M1 for every
  port *except* P3 (deliberately -- that would re-open the gate driver), and
  the per-pin modes come from `GPIO_Init()`.
* `CMP_Init()` before `PWMA_Init()`: in bring-up images P4.1 belongs to the
  stage beacon, so `CMP_Init()` is deferred (`ESC_BRINGUP_LED`) and the
  conditional must stay exactly where it is.
* Timers before `ADC_Init()`: the ADC is triggered by a PWM update event
  (PWMA CR2.MMS), so the PWM has to exist first.
* `IWDG_Init()` after every peripheral: it is the first write to WDT_CONTR and
  starts the ~157 ms timeout that the rest of the board has to be serviced
  within.
* `EA = 1` only after `UART1_Init()` / `debugUartInit()` / `IWDG_Init()`: no
  ISR may run against an unconfigured peripheral.  Checked separately, because
  an `EA = 1` (or `__enable_irq()`) anywhere earlier is exactly the failure
  this gate exists to catch.
* The clock-fault gate stays *after* `EA = 1`: `escClockFaultBlink()` blinks
  via `halDelayMs()`, which needs the timers that were just configured, and
  the power stage is still off, so stopping there is safe.

How the order is read
---------------------
Only the two orchestrator function bodies are parsed, out of
`app/Mcu/8051u/Src/board_init.c`.  The register drivers stay in
`peripherals.c` and deliberately contain their own `EA` / `__enable_irq()`
writes -- `configSystemClock()` brackets the clock switch with them -- so
scanning a whole file for those would either fail on correct code or pass on a
`driverEnable()` that happened to move into a driver file.

Usage:
    python3 tools/verify-board-init-order.py
    python3 tools/verify-board-init-order.py --selftest
"""

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# The orchestration body lives here as of the Task 4 split; peripherals.c keeps
# the register drivers (GPIO_Init, PWMA_Init, the timers, IWDG_Init, ...).
BOARD_INIT_C = ROOT / "app" / "Mcu" / "8051u" / "Src" / "board_init.c"
PERIPHERALS_C = ROOT / "app" / "Mcu" / "8051u" / "Src" / "peripherals.c"
PERIPHERALS_H = ROOT / "app" / "Mcu" / "8051u" / "Inc" / "peripherals.h"
UVPROJ = ROOT / "app" / "AM32_AI8051U.uvproj"

# The unconditional chain, in order.  `driverDisable` appears twice on purpose:
# the second call is the one that survives GPIO_Init()'s port-wide sweep.
EXPECTED_ORDER = (
    "driverDisable",
    "configSystemClock",
    "GPIO_Init",
    "driverDisable",
    "CMP_Init",
    "PWMA_Init",
    "TMR0_Init",
    "TMR1_Init",
    "TMR4_Init",
    "UN_TIM2_Init",
    "UN_PWMB_Init",
    "ADC_Init",
    "UART1_Init",
)

# Profile-conditional steps that must sit between UART1_Init() and EA = 1.
TAIL_STEPS = ("debugUartInit", "IWDG_Init")

# Nothing may enable interrupts before these have been called.
PRE_IRQ_STEPS = ("UART1_Init", "debugUartInit", "IWDG_Init")

# Words that look like calls but are statements.
CONTROL_KEYWORDS = ("if", "while", "for", "switch", "sizeof", "return")


class Failure(Exception):
    pass


def fail(message):
    raise Failure(message)


def strip_c_comments(text):
    """Blank out C comments while keeping line structure.

    Same rationale as the sibling gates: a raw substring test can be satisfied
    by a comment that documents the very change the assertion forbids.  Comment
    bodies become spaces, newlines are kept so reported line numbers stay true.
    String and character literals are tracked so a `//` inside a string cannot
    desynchronise the scanner.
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
                state = "block"
                out.append("  ")
                i += 2
                continue
            if ch == "/" and nxt == "/":
                state = "line"
                out.append("  ")
                i += 2
                continue
            if ch == '"':
                state = "str"
            elif ch == "'":
                state = "chr"
            out.append(ch)
            i += 1
            continue
        if state == "line":
            out.append("\n" if ch == "\n" else " ")
            i += 1
            if ch == "\n":
                state = "code"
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
        out.append(ch)
        i += 1
        if ch == "\\" and i < n:
            out.append(text[i])
            i += 1
        elif (state == "str" and ch == '"') or (state == "chr" and ch == "'"):
            state = "code"
    return "".join(out)


def extract_function(text, name):
    """Return [(lineno, stripped_line)] for the body of `name(...)`.

    Scans forward for `name(` whose parentheses balance, then requires an
    opening brace: either on the same line (`...) {`) or on the next non-blank
    line, which is how Keil C251 formats definitions.  Anything else is a call
    or a forward declaration and is skipped -- board_init.c mentions both
    function names in its header comment, and a checker that latched onto a
    mention instead of the definition would be checking nothing.  The body is
    then brace-balanced, so a second definition further down the file cannot be
    mistaken for the first one's body.

    Preprocessor lines are kept and filtered by `code_lines`, so a profile
    conditional never hides a call from the ordering check.
    """
    lines = text.splitlines()
    for index, line in enumerate(lines):
        match = re.search(r"\b%s\s*\(" % re.escape(name), line)
        if not match:
            continue
        depth = 0
        paren_line = None
        for offset in range(index, len(lines)):
            current = lines[offset]
            depth += current.count("(") - current.count(")")
            if depth <= 0:
                paren_line = offset
                break
        if paren_line is None:
            fail("%s(): unbalanced parentheses -- cannot parse the body" % name)
        tail = lines[paren_line][match.start() + len(name):] \
            if paren_line == index else lines[paren_line]
        same_line = re.match(r"\s*\)\s*\{", tail)
        next_nonblank = next((l.strip() for l in lines[paren_line + 1:]
                              if l.strip()), "")
        if not same_line and not next_nonblank.startswith("{"):
            continue                       # a call or a declaration

        # Brace-balance from the opening brace to the closing one.
        open_line = paren_line if same_line else next(
            i for i in range(paren_line + 1, len(lines))
            if lines[i].strip().startswith("{"))
        braces = 0
        body = []
        for lineno in range(open_line, len(lines)):
            current = lines[lineno]
            body.append((lineno + 1, current.strip()))
            braces += current.count("{") - current.count("}")
            if braces <= 0:
                return body[1:-1]
        fail("%s(): unbalanced braces -- cannot parse the body" % name)
    fail("no definition of %s() found" % name)


def code_lines(body):
    """Drop preprocessor directives, keep everything else."""
    return [(lineno, line) for lineno, line in body
            if line and not line.startswith("#")]


def calls_in(body):
    """[(lineno, callee)] for every call expression in `body`, in order."""
    calls = []
    for lineno, line in body:
        for match in re.finditer(r"\b([A-Za-z_]\w*)\s*\(", line):
            name = match.group(1)
            if name in CONTROL_KEYWORDS:
                continue
            calls.append((lineno, name))
    return calls


def irq_lines(body):
    """[(lineno, line)] for every statement that enables interrupts."""
    found = []
    for lineno, line in body:
        if re.search(r"\bEA\s*=\s*1\b", line) or "__enable_irq" in line:
            found.append((lineno, line))
    return found


def first_call_line(calls, name):
    for lineno, callee in calls:
        if callee == name:
            return lineno
    return None


def check_orchestrator(board_text):
    """Order assertions on initCorePeripherals()/enableCorePeripherals()."""
    init_body = code_lines(extract_function(board_text, "initCorePeripherals"))
    enable_body = code_lines(extract_function(board_text,
                                              "enableCorePeripherals"))
    init_calls = calls_in(init_body)

    # --- the ordered chain -------------------------------------------------
    positions = []
    cursor = 0
    for step in EXPECTED_ORDER:
        for offset in range(cursor, len(init_calls)):
            if init_calls[offset][1] == step:
                positions.append((step, init_calls[offset][0]))
                cursor = offset + 1
                break
        else:
            done = ", ".join("%s@%d" % pair for pair in positions)
            fail("initCorePeripherals(): %s() is missing or out of order "
                 "(chain reached: %s). The reset-time bring-up order is the "
                 "safety contract of this board, not a style preference."
                 % (step, done or "nothing"))

    # driverDisable must bracket GPIO_Init().
    gpio_line = dict(positions)["GPIO_Init"]
    disables = [line for step, line in positions if step == "driverDisable"]
    if not any(line < gpio_line for line in disables) or \
            not any(line > gpio_line for line in disables):
        fail("initCorePeripherals(): driverDisable() must appear both before "
             "and after GPIO_Init() (found at %r, GPIO_Init at %d)"
             % (disables, gpio_line))

    # --- the conditional tail ---------------------------------------------
    tail_lines = {}
    for step in TAIL_STEPS:
        line = first_call_line(init_calls, step)
        if line is None:
            fail("initCorePeripherals(): %s() is never called" % step)
        tail_lines[step] = line
    uart_line = dict(positions)["UART1_Init"]
    if not uart_line < tail_lines["debugUartInit"] < tail_lines["IWDG_Init"]:
        fail("initCorePeripherals(): debugUartInit()@%d must sit between "
             "UART1_Init()@%d and IWDG_Init()@%d"
             % (tail_lines["debugUartInit"], uart_line, tail_lines["IWDG_Init"]))

    # --- no interrupt enable before the peripherals are ready --------------
    enables = irq_lines(init_body)
    if not enables:
        fail("initCorePeripherals(): no `EA = 1` / `__enable_irq()` at all -- "
             "the ISR sources stay masked forever")
    for step in PRE_IRQ_STEPS:
        step_line = (dict(positions).get(step)
                     or tail_lines.get(step))
        if step_line is None:
            fail("initCorePeripherals(): %s() is never called" % step)
        for lineno, line in enables:
            if lineno < step_line:
                fail("initCorePeripherals() line %d enables interrupts (%s) "
                     "before %s() at line %d: an ISR would run against a "
                     "half-initialised peripheral"
                     % (lineno, line, step, step_line))

    # The clock-fault gate and the (optional) power-stage release come last.
    gate_line = first_call_line(init_calls, "escClockFaultBlink")
    if gate_line is None:
        fail("initCorePeripherals(): the clock-fault gate "
             "(escClockFaultBlink) is gone")
    if gate_line < max(line for line, _ in enables):
        fail("initCorePeripherals(): the clock-fault gate moved before the "
             "interrupt enable (line %d < %d); escClockFaultBlink() blinks via "
             "halDelayMs(), which needs the timers configured above"
             % (gate_line, max(line for line, _ in enables)))
    if first_call_line(init_calls, "driverFaultPresent") is None:
        fail("initCorePeripherals(): the nFAULT pre-check (driverFaultPresent) "
             "is gone -- the power stage would be released without confirming "
             "the gate driver reported no fault")

    # --- enableCorePeripherals() stays a bare EA = 1 ------------------------
    enable_calls = [name for _lineno, name in calls_in(enable_body)]
    if enable_calls:
        fail("enableCorePeripherals() must stay a bare `EA = 1`; found calls: "
             "%r" % enable_calls)
    if not irq_lines(enable_body):
        fail("enableCorePeripherals() must set EA = 1")
    return positions, tail_lines


def check_project():
    """board_init.c must be registered in *both* target groups.

    A file on disk is not a file that gets compiled: the Task 1 gate reads the
    uvproj, and a target that silently lacks board_init.c would fail to link
    (initCorePeripherals undefined) -- but the failure would look like a build
    problem, not a project-file problem, and only on one node.
    """
    import xml.etree.ElementTree as ET

    if not UVPROJ.exists():
        fail("missing project: app/AM32_AI8051U.uvproj")
    targets = ET.parse(str(UVPROJ)).getroot().find("Targets")
    if targets is None:
        fail("uvproj: no <Targets> element")
    blocks = targets.findall("Target")
    if len(blocks) != 2:
        fail("uvproj: expected 2 <Target> blocks, found %d" % len(blocks))
    for block in blocks:
        name = block.findtext("TargetName")
        entries = [(f.findtext("FileName"), f.findtext("FileType"),
                    f.findtext("FilePath"))
                   for f in block.iter("File")]
        hits = [entry for entry in entries
                if entry[0] == "board_init.c"]
        if not hits:
            fail("uvproj target %s: board_init.c is not registered -- a file "
                 "that exists on disk is not a file that gets compiled" % name)
        for file_name, file_type, path in hits:
            if file_type != "1":
                fail("uvproj target %s: board_init.c has FileType=%r, must be "
                     "1 (C source)" % (name, file_type))
            if path != ".\\Mcu\\8051u\\Src\\board_init.c":
                fail("uvproj target %s: board_init.c FilePath is %r" %
                     (name, path))
    return [block.findtext("TargetName") for block in blocks]


def check_peripherals(peripherals_c_text, peripherals_h_text):
    """The orchestrator must not exist in peripherals.c any more, and the
    upstream-shaped extern declarations must stay in peripherals.h.

    Both directions are load bearing: a stale definition left in peripherals.c
    would be a duplicate symbol the linker resolves by accident, and dropping
    the extern from peripherals.h would change which header main.c depends on --
    a silent include-contract change that still compiles.
    """
    stripped_c = strip_c_comments(peripherals_c_text)
    stripped_h = strip_c_comments(peripherals_h_text)
    for name in ("initCorePeripherals", "enableCorePeripherals"):
        if re.search(r"^\s*void\s+%s\s*\(" % name, stripped_c, re.M):
            fail("peripherals.c still defines %s(); the orchestrator belongs "
                 "in board_init.c (a duplicate definition here would only be "
                 "caught by the linker, per translation unit)" % name)
        if not re.search(r"^\s*extern\s+void\s+%s\s*\(" % name, stripped_h,
                         re.M):
            fail("peripherals.h must keep the `extern void %s(void)` "
                 "declaration: main.c includes peripherals.h for these entry "
                 "points, and moving the declaration with the implementation "
                 "silently changes that include contract" % name)


def check():
    if not BOARD_INIT_C.exists():
        fail("missing %s" % BOARD_INIT_C.relative_to(ROOT))
    if not PERIPHERALS_C.exists():
        fail("missing %s" % PERIPHERALS_C.relative_to(ROOT))

    for path in (PERIPHERALS_C, PERIPHERALS_H):
        if not path.exists():
            fail("missing %s" % path.relative_to(ROOT))

    board_text = strip_c_comments(BOARD_INIT_C.read_text(encoding="utf-8",
                                                         errors="replace"))
    positions, tail_lines = check_orchestrator(board_text)
    check_peripherals(PERIPHERALS_C.read_text(encoding="utf-8",
                                             errors="replace"),
                      PERIPHERALS_H.read_text(encoding="utf-8",
                                              errors="replace"))
    names = check_project()
    return positions, tail_lines, names


def selftest():
    """Every mutation below must be rejected."""
    raw = BOARD_INIT_C.read_text(encoding="utf-8", errors="replace")

    def rejected(text):
        """True when the checker refuses `text`."""
        try:
            check_orchestrator(strip_c_comments(text))
        except Failure:
            return True
        return False

    if rejected(raw):
        raise Failure("selftest: the unmodified body was rejected -- the "
                      "checker is stricter than the shipped source, so it "
                      "cannot be used as a gate")

    def edit(text, needle, replacement, count=1):
        if needle not in text:
            raise Failure("selftest fixture drift: %r not in board_init.c"
                          % needle)
        return text.replace(needle, replacement, count)

    def drop(text, needle):
        return edit(text, needle, "")

    # Each mutation is a plausible single-edit mistake in the real body.
    mutations = [
        ("driverDisable after GPIO_Init removed",
         drop(raw, "    driverDisable();            /*")),
        ("PWMA_Init moved after TMR0_Init",
         edit(drop(raw, "    PWMA_Init();\n"),
              "    TMR0_Init();\n", "    TMR0_Init();\n    PWMA_Init();\n")),
        ("configSystemClock moved after GPIO_Init",
         edit(raw, "    configSystemClock();\n    GPIO_Init();\n",
              "    GPIO_Init();\n    configSystemClock();\n")),
        ("CMP_Init removed",
         drop(raw, "    CMP_Init();\n")),
        ("interrupt enable moved before UART1_Init",
         edit(drop(raw, "    __enable_irq();\n"),
              "    ADC_Init();\n", "    ADC_Init();\n    __enable_irq();\n")),
        ("IWDG_Init moved before UART1_Init",
         edit(raw, "    UART1_Init();\n", "    IWDG_Init();\n    UART1_Init();\n")),
        ("debugUartInit moved before UART1_Init",
         edit(drop(raw, "    UART1_Init();\n"),
              "    UN_PWMB_Init();\n",
              "    UN_PWMB_Init();\n    debugUartInit();\n    UART1_Init();\n")),
        ("clock-fault gate moved to the top of the function",
         edit(drop(raw, "        escClockFaultBlink();        /* 不返回 */\n"),
              "    driverDisable();\n\n    configSystemClock();",
              "    driverDisable();\n\n"
              "    if (escClockFaultPending()) {\n"
              "        escClockFaultBlink();\n    }\n\n"
              "    configSystemClock();")),
        ("nFAULT pre-check removed",
         drop(raw, "driverFaultPresent()")),
        ("enableCorePeripherals gained a call",
         edit(raw, "    EA = 1;\n",
              "    EA = 1;\n    driverFaultPresent();\n")),
    ]

    for label, mutated in mutations:
        if rejected(mutated):
            print("  rejected: %s" % label)
            continue
        raise Failure("selftest: mutation %r was accepted -- the checker is "
                      "not actually pinning that ordering rule" % label)
    print("selftest ok: %d mutations, all rejected" % len(mutations))


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--selftest", action="store_true",
                        help="prove the checker rejects a reordered body")
    args = parser.parse_args()

    try:
        if args.selftest:
            selftest()
            return 0
        positions, tail_lines, names = check()
    except Failure as exc:
        print("FAIL: %s" % exc)
        return 1

    print("board init order (%s):" % ", ".join(names))
    print("  " + " -> ".join("%s@%d" % pair for pair in positions))
    print("  debugUartInit@%d -> IWDG_Init@%d -> EA=1 (profile-conditional)"
          % (tail_lines["debugUartInit"], tail_lines["IWDG_Init"]))
    print("OK: initCorePeripherals() keeps the board bring-up order and "
          "enableCorePeripherals() is still a bare EA = 1")
    return 0


if __name__ == "__main__":
    sys.exit(main())
