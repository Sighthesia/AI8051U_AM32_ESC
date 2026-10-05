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

Order is not the whole contract
-------------------------------
Three of the calls exist only under a profile conditional, and one is reached
only through a two-term runtime guard.  Each of these changes what the reset
path does while leaving the **call sequence identical**, so an order-only gate
passes on the broken version:

* `#if !ESC_BRINGUP_LED` around `CMP_Init()` -- in bring-up images P4.1 belongs
  to the stage beacon and `main()` initialises the comparator itself afterwards.
* `#if ESC_DEBUG_UART_ENABLE` around `debugUartInit()` -- the console shares one
  diode-OR'd wire with the other node and with the flight controller's KISS bus;
  factory images must compile it out.
* `#if ESC_WATCHDOG_ENABLE` around `IWDG_Init()` -- it arms a ~157 ms timeout,
  and a profile that compiles no feeder for it would reset in a loop.
* `if (escPowerStageEnabled() && !driverFaultPresent())` around `driverEnable()`
  -- the only call that can energise the three-phase bridge.  Dropping the flag
  arms the stage in factory images; dropping nFAULT releases it onto a faulted
  gate driver.

So the guards are asserted too, on the effective body (comments stripped first,
so a comment that *documents* an `#if` cannot stand in for it, and an `#if`
cannot be satisfied by reordering).

How the body is read
--------------------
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

# callee -> the one preprocessor condition allowed to enclose it.
#
# These are checked on the effective body (comments already stripped), so a
# comment that *documents* the guard cannot satisfy them, and an added `#if`
# cannot be satisfied by reordering.
REQUIRED_GUARDS = (
    # In bring-up images P4.1 is the stage-beacon LED and main() calls
    # CMP_Init() itself once the beacon is done. Calling it here would take the
    # pin away from the beacon in the middle of the flash sequence.
    ("CMP_Init", "!ESC_BRINGUP_LED"),
    # The console shares one diode-OR'd wire with the other node and with the
    # flight controller's KISS bus; factory images must compile it out.
    ("debugUartInit", "ESC_DEBUG_UART_ENABLE"),
    # IWDG_Init() arms a ~157 ms timeout. Some profiles compile no feeder for
    # it, so arming it unconditionally is a reset loop.
    ("IWDG_Init", "ESC_WATCHDOG_ENABLE"),
)

# What each guard is for, quoted in the failure message so the fix is obvious
# at the point of failure rather than requiring a lookup.
GUARD_RATIONALE = {
    "CMP_Init": ("In ESC_BRINGUP_LED images P4.1 belongs to the stage beacon "
                 "and main() initialises the comparator itself afterwards."),
    "debugUartInit": ("The console must not exist in factory images: it shares "
                      "the diode-OR'd control bus with the other node."),
    "IWDG_Init": ("IWDG_Init() starts the ~157 ms timeout; a profile that "
                  "compiles no feeder would reset in a loop."),
}

# The one condition allowed to reach driverEnable(), whitespace-insensitive.
# Kept in the squashed form the parser produces.
POWER_STAGE_CONDITION = "escPowerStageEnabled()&&!driverFaultPresent()"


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

    Preprocessor lines are kept in the returned body so `parse_statements` can
    attach each call's `#if` context; the ordering check then sees a call in a
    guarded block exactly as it sees an unguarded one, and a separate assertion
    requires the guard to be the expected one.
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


def squash_condition(text):
    """Whitespace-insensitive form of a preprocessor / `if` condition."""
    return re.sub(r"\s+", "", text)


def unspace(condition):
    """Re-insert spaces around the boolean operators of a squashed condition.

    Only the operators are spaced out. Spacing every letter boundary as well
    turns `escPowerStageEnabled` into `e s c P o w e r S t a g e E n a b l e d`,
    which is what a naive word-boundary regex does here and which makes the
    failure message unreadable -- the one thing it exists for.
    """
    text = re.sub(r"(?<=[^\s(&|!])&&(?=\S)", " && ", condition)
    return re.sub(r"(?<=[^\s(&|!])\|\|(?=\S)", " || ", text)


def parse_statements(body):
    """[(lineno, line, guards)] for every code line, with its `#if` context.

    `guards` is the tuple of enclosing preprocessor conditions, outermost first,
    with `#else` / `#elif` arms recorded as the negation of their `#if`.  Order
    alone cannot express "this call only happens in bring-up images": an
    unguarded `CMP_Init()` keeps the call sequence identical while taking the
    P4.1 comparator output away from the stage beacon, so the guard itself has
    to be part of what is pinned.

    `#if`/`#ifdef`/`#ifndef` push, `#elif`/`#else` replace the innermost arm,
    `#endif` pops.  A stray `#endif` is ignored rather than fatal, because the
    extractor has already proved the braces balance and an unbalanced `#if`
    here would be a compile error the build gate reports separately.
    """
    stack = []
    statements = []
    for lineno, line in body:
        if not line:
            continue
        if line.startswith("#"):
            directive = line[1:].lstrip()
            keyword, _, rest = directive.partition(" ")
            keyword = keyword.strip()
            condition = squash_condition(rest)
            if keyword in ("if", "ifdef", "ifndef"):
                stack.append(condition)
            elif keyword == "elif" and stack:
                stack[-1] = "!" + stack[-1] + "&&" + condition
            elif keyword == "else" and stack:
                stack[-1] = "!" + stack[-1]
            elif keyword == "endif" and stack:
                stack.pop()
            continue
        statements.append((lineno, line, tuple(stack)))
    return statements


def if_conditions(statements):
    """{lineno of a call: the `if (...)` condition that encloses it}.

    Only the immediately enclosing statement is recorded, which is exactly what
    the power-stage release needs: `driverEnable()` must be reachable *only*
    through its own two-term guard.
    """
    enclosing = {}
    open_line = None
    condition = None
    for lineno, line, _guards in statements:
        match = re.match(r"^if\s*\((.*)\)\s*\{?\s*$", line)
        if match:
            open_line = lineno
            condition = squash_condition(match.group(1))
            continue
        if line.startswith("}"):
            open_line = None
            condition = None
            continue
        if open_line is not None:
            enclosing[lineno] = condition
    return enclosing


def calls_in(statements):
    """[(lineno, callee, guards)] for every call, in order."""
    calls = []
    for lineno, line, guards in statements:
        for match in re.finditer(r"\b([A-Za-z_]\w*)\s*\(", line):
            name = match.group(1)
            if name in CONTROL_KEYWORDS:
                continue
            calls.append((lineno, name, guards))
    return calls


def irq_lines(statements):
    """[(lineno, line)] for every statement that enables interrupts."""
    found = []
    for lineno, line, _guards in statements:
        if re.search(r"\bEA\s*=\s*1\b", line) or "__enable_irq" in line:
            found.append((lineno, line))
    return found


def first_call_line(calls, name):
    for entry in calls:
        if entry[1] == name:
            return entry[0]
    return None


def call_sites(calls, name):
    return [entry for entry in calls if entry[1] == name]


def check_orchestrator(board_text):
    """Order and guard assertions on the two orchestrator bodies."""
    init_stmts = parse_statements(extract_function(board_text,
                                                   "initCorePeripherals"))
    enable_stmts = parse_statements(extract_function(board_text,
                                                    "enableCorePeripherals"))
    init_calls = calls_in(init_stmts)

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
    enables = irq_lines(init_stmts)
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

    # --- profile guards ----------------------------------------------------
    # Order alone cannot express these three. An unguarded `CMP_Init()` keeps
    # the call sequence byte-identical while stealing P4.1 from the stage
    # beacon; an unguarded `debugUartInit()` puts the console on the shared
    # bus in images that must stay silent; an unguarded `IWDG_Init()` arms a
    # ~157 ms timeout whose only feeder (`RELOAD_WATCHDOG_COUNTER`) lives in
    # code paths some profiles do not compile. Each guard is therefore part of
    # the contract, checked on the *effective* body after comment stripping --
    # a comment that documents the `#if` cannot stand in for the `#if`.
    for callee, expected in REQUIRED_GUARDS:
        sites = call_sites(init_calls, callee)
        if not sites:
            fail("initCorePeripherals(): %s() is never called" % callee)
        for lineno, _name, guards in sites:
            if guards != (expected,):
                fail("initCorePeripherals() line %d: %s() must be guarded by "
                     "`#if %s` and nothing else; effective guard is %s. "
                     "%s"
                     % (lineno, callee, expected,
                        "unguarded" if not guards else
                        "#if " + " && #if ".join(guards),
                        GUARD_RATIONALE[callee]))

    # --- the power-stage release keeps both of its terms -------------------
    # `driverEnable()` is the one call in the file that can energise the
    # three-phase bridge. It must be reachable only through a two-term guard:
    # the runtime enable flag *and* a live nFAULT reading. Either term alone
    # is unsafe -- dropping the flag arms the stage in factory images, dropping
    # nFAULT releases it onto a faulted gate driver.
    enable_sites = call_sites(init_calls, "driverEnable")
    if len(enable_sites) != 1:
        fail("initCorePeripherals(): driverEnable() must be called exactly "
             "once, found %d call(s)" % len(enable_sites))
    enclosing = if_conditions(init_stmts)
    enable_line = enable_sites[0][0]
    if enable_sites[0][2]:
        fail("initCorePeripherals() line %d: driverEnable() sits inside a "
             "preprocessor guard %s; it must be reached through the runtime "
             "nFAULT check instead" % (enable_line, enable_sites[0][2]))
    condition = enclosing.get(enable_line)
    if condition is None:
        fail("initCorePeripherals() line %d: driverEnable() is not inside an "
             "`if` -- the power stage would be enabled unconditionally, "
             "including on the nFAULT=0 path" % enable_line)
    if condition != POWER_STAGE_CONDITION:
        fail("initCorePeripherals() line %d: the power-stage release guard "
             "must be exactly `if (%s)`, found `if (%s)`. Both terms are load "
             "bearing: dropping the flag energises the stage in factory images, "
             "dropping nFAULT releases it onto a faulted gate driver."
             % (enable_line, unspace(POWER_STAGE_CONDITION),
                unspace(condition)))

    # --- enableCorePeripherals() stays a bare EA = 1 ------------------------
    enable_calls = [entry[1] for entry in calls_in(enable_stmts)]
    if enable_calls:
        fail("enableCorePeripherals() must stay a bare `EA = 1`; found calls: "
             "%r" % enable_calls)
    if not irq_lines(enable_stmts):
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

        # --- profile guards: removing or weakening them --------------------
        # These keep the *call sequence* intact, so the reorder mutations above
        # cannot see them. Each one leaves the firmware building with zero
        # warnings and changes only what the reset path does.
        ("CMP_Init guard removed",
         edit(raw, "#if !ESC_BRINGUP_LED\n    CMP_Init();\n#endif\n",
              "    CMP_Init();\n")),
        ("CMP_Init guard inverted",
         edit(raw, "#if !ESC_BRINGUP_LED\n",
              "#if ESC_BRINGUP_LED\n")),
        ("CMP_Init guard widened to an OR",
         edit(raw, "#if !ESC_BRINGUP_LED\n",
              "#if !ESC_BRINGUP_LED || ESC_WATCHDOG_ENABLE\n")),
        ("CMP_Init guard nested under another #if",
         edit(raw, "#if !ESC_BRINGUP_LED\n    CMP_Init();\n#endif\n",
              "#if ESC_WATCHDOG_ENABLE\n#if !ESC_BRINGUP_LED\n"
              "    CMP_Init();\n#endif\n#endif\n")),
        ("debugUartInit guard removed",
         edit(raw, "#if ESC_DEBUG_UART_ENABLE\n    debugUartInit();\n#endif\n",
              "    debugUartInit();\n")),
        ("debugUartInit guard inverted",
         edit(raw, "#if ESC_DEBUG_UART_ENABLE\n    debugUartInit();\n#endif\n",
              "#if !ESC_DEBUG_UART_ENABLE\n    debugUartInit();\n#endif\n")),
        ("IWDG_Init guard removed",
         edit(raw, "#if ESC_WATCHDOG_ENABLE\n    IWDG_Init();\n#endif\n",
              "    IWDG_Init();\n")),
        ("IWDG_Init guard replaced by a literal",
         edit(raw, "#if ESC_WATCHDOG_ENABLE\n",
              "#if 1\n")),

        # --- power-stage release: weakening either term -------------------
        ("power-stage guard dropped entirely",
         edit(raw, "    if (escPowerStageEnabled() && !driverFaultPresent()) {\n",
              "")),
        ("nFAULT term dropped from the power-stage guard",
         edit(raw, "    if (escPowerStageEnabled() && !driverFaultPresent()) {\n",
              "    if (escPowerStageEnabled()) {\n")),
        ("enable-flag term dropped from the power-stage guard",
         edit(raw, "    if (escPowerStageEnabled() && !driverFaultPresent()) {\n",
              "    if (!driverFaultPresent()) {\n")),
        ("power-stage guard ORed instead of ANDed",
         edit(raw, "escPowerStageEnabled() && !driverFaultPresent()",
              "escPowerStageEnabled() || !driverFaultPresent()")),
        ("power-stage guard hardcoded to always-true",
         edit(raw, "    if (escPowerStageEnabled() && !driverFaultPresent()) {\n",
              "    if (1) {\n")),
        ("driverEnable hoisted out of its guard",
         edit(raw,
              "    if (escPowerStageEnabled() && !driverFaultPresent()) {\n"
              "        driverEnable();\n    }\n",
              "    driverEnable();\n")),

        # --- comment injection: a comment must never satisfy a check ------
        # The pre-existing bug class this guards against, reproduced on the
        # body itself: strip_c_comments() blanks comment bodies, so these all
        # fail even though the text a naive substring test would look for is
        # present verbatim in the file.
        ("CMP_Init documented in a comment but not guarded",
         edit(raw, "#if !ESC_BRINGUP_LED\n    CMP_Init();\n#endif\n",
              "    /* #if !ESC_BRINGUP_LED\n    CMP_Init();\n    #endif */\n")),
        ("power-stage guard satisfied by a comment",
         edit(raw, "    if (escPowerStageEnabled() && !driverFaultPresent()) {\n",
              "    /* if (escPowerStageEnabled() && !driverFaultPresent()) { */\n"
              "    if (1) {\n")),
        ("guard directives hidden in a comment while the call goes live",
         edit(raw, "#if ESC_WATCHDOG_ENABLE\n    IWDG_Init();\n#endif\n",
              "    /* #if ESC_WATCHDOG_ENABLE */\n    IWDG_Init();\n"
              "    /* #endif */\n")),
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
