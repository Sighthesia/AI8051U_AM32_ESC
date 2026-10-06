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

The contract (Task 3 scope):

    driverDisable -> configSystemClock -> GPIO_Init -> driverDisable
    -> CMP_Init -> PWMA_Init -> TMR0_Init -> TMR1_Init -> TMR4_Init
    -> UN_TIM2_Init -> UN_PWMB_Init -> ADC_Init -> UART1_Init
    -> escSerialInit
    -> IWDG_Init -> EA = 1
    -> clock-fault gate -> driverFaultPresent / optional power-stage setter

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
* `escSerialInit()` after `UN_PWMB_Init()` / `ADC_Init()` / `UART1_Init()`:
  the serial protocol boundary.
  Task 2 links the Task 1 no-op stub; Task 5 replaces its body with the
  9-byte throttle parser, keeping the interface. It is deliberately
  *unguarded*: factory images must parse KISS throttle, so gating it by a
  console switch would silently kill the throttle path. Task 3 inserts
  `ADC_Init()` / `UART1_Init()` ahead of it.
* `IWDG_Init()` after every peripheral: it is the first write to WDT_CONTR and
  starts the ~157 ms timeout that the rest of the board has to be serviced
  within.
* `EA = 1` only after `escSerialInit()` / `IWDG_Init()`: no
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
* `#if ESC_WATCHDOG_ENABLE` around `IWDG_Init()` -- it arms a ~157 ms timeout,
  and a profile that compiles no feeder for it would reset in a loop.
  (Task 2 defaults it to 0: the skeleton main loop has no feeder yet;
  Task 4 flips it when the AM32 feed points land.)
* `escSerialInit()` must carry *no* preprocessor guard -- see above.
* `if (escPowerStageEnabled() && !driverFaultPresent())` around
  `escSetPowerStageEnable(1)` -- the only startup request that can reach the
  guarded board-protection setter.  Dropping the flag arms the stage in factory
  images; dropping nFAULT releases it onto a faulted gate driver. The setter
  must report failure before committing its runtime state, which is checked by
  verify-esc-build-contract.py.

So the guards are asserted too, on the effective body (comments stripped first,
so a comment that *documents* an `#if` cannot stand in for it, and an `#if`
cannot be satisfied by reordering).

How the body is read
--------------------
Only the two orchestrator function bodies are parsed, out of
`app/Mcu/8051u/Src/board_init.c`.  The register drivers live in the ten
responsibility-split owners below (`board_clock.c`, `board_gpio.c`,
`board_compare.c`, `board_pwm.c`, `board_timers.c`, `board_protection.c`,
`phaseouts.c`, `adc.c`, `uart.c`, `stc8051u_it.c`) and
deliberately contain their own `EA` / `__enable_irq()` writes --
`configSystemClock()` brackets the clock switch with them -- so scanning a whole
file for those would either fail on correct code or pass on a `driverEnable()`
that happened to move into a driver file.

Usage:
    python3 tools/verify-board-init-order.py
    python3 tools/verify-board-init-order.py --selftest
"""

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# The orchestration body lives here as of the Task 4 split; the Task 5 split put
# the register drivers into the six responsibility owners below.
BOARD_INIT_C = ROOT / "app" / "Mcu" / "8051u" / "Src" / "board_init.c"
PERIPHERALS_H = ROOT / "app" / "Mcu" / "8051u" / "Inc" / "peripherals.h"
UVPROJ = ROOT / "app" / "AM32_AI8051U.uvproj"

# Every module that owns part of the AI8051U board HAL, orchestrator included.
# `check_hal_ownership` scans all of them, so an orchestrator definition that
# reappears in a driver module is caught the same way a stale copy in the
# retired `peripherals.c` used to be.
SRC = ROOT / "app" / "Mcu" / "8051u" / "Src"
BOARD_SOURCES = (
    BOARD_INIT_C,
    SRC / "board_clock.c",
    SRC / "board_gpio.c",
    SRC / "board_compare.c",
    SRC / "board_pwm.c",
    SRC / "board_timers.c",
    SRC / "board_protection.c",
    SRC / "phaseouts.c",
    SRC / "adc.c",
    SRC / "uart.c",
    SRC / "stc8051u_it.c",
)
# The retired monolith. Its absence is asserted, not assumed: a re-created
# `peripherals.c` holding a second copy of every driver would link as a
# duplicate-symbol error on one node only, which reads as a build problem
# rather than as a reverted refactor.
RETIRED_SOURCES = (SRC / "peripherals.c",)

# The unconditional chain, in order.  `driverDisable` appears twice on purpose:
# the second call is the one that survives GPIO_Init()'s port-wide sweep.
# ADC_Init() / UART1_Init() sit between UN_PWMB_Init() and escSerialInit()
# without moving any entry below them or above escSerialInit().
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
    "escSerialInit",
)

# Profile-conditional steps that must sit after escSerialInit() and before EA = 1.
TAIL_STEPS = ("escSerialInit", "IWDG_Init")

# Nothing may enable interrupts before these have been called.
PRE_IRQ_STEPS = ("escSerialInit", "IWDG_Init")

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
    # IWDG_Init() arms a ~157 ms timeout. Some profiles compile no feeder for
    # it, so arming it unconditionally is a reset loop.
    ("IWDG_Init", "ESC_WATCHDOG_ENABLE"),
)

# What each guard is for, quoted in the failure message so the fix is obvious
# at the point of failure rather than requiring a lookup.
GUARD_RATIONALE = {
    "CMP_Init": ("In ESC_BRINGUP_LED images P4.1 belongs to the stage beacon "
                 "and main() initialises the comparator itself afterwards."),
    "IWDG_Init": ("IWDG_Init() starts the ~157 ms timeout; a profile that "
                  "compiles no feeder would reset in a loop."),
}

# The one condition allowed to reach the startup power-stage setter,
# whitespace-insensitive.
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
    anchor_line = dict(positions)["UN_PWMB_Init"]
    if not anchor_line < tail_lines["escSerialInit"] < tail_lines["IWDG_Init"]:
        fail("initCorePeripherals(): escSerialInit()@%d must sit between "
             "UN_PWMB_Init()@%d and IWDG_Init()@%d"
             % (tail_lines["escSerialInit"], anchor_line, tail_lines["IWDG_Init"]))

    # escSerialInit() must be reachable in every profile: factory images parse
    # KISS throttle through it, so hiding it behind a console/profile guard
    # would silently kill the throttle path while keeping the call sequence.
    for lineno, _name, guards in call_sites(init_calls, "escSerialInit"):
        if guards:
            fail("initCorePeripherals() line %d: escSerialInit() sits inside "
                 "#if %s; the serial protocol boundary must be unconditional "
                 "(factory images parse throttle through it)"
                 % (lineno, " && #if ".join(guards)))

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
    # Order alone cannot express these two. An unguarded `CMP_Init()` keeps
    # the call sequence byte-identical while stealing P4.1 from the stage
    # beacon; an unguarded `IWDG_Init()` arms a ~157 ms timeout whose only
    # feeder lives in code paths some profiles do not compile. Each guard is
    # therefore part of the contract, checked on the *effective* body after
    # comment stripping -- a comment that documents the `#if` cannot stand in
    # for the `#if`.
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

    # --- the startup power-stage request keeps both of its terms -------------
    # `escSetPowerStageEnable(1)` is the only startup call that can reach the
    # board-protection enable path. It must be reachable only through a
    # two-term guard:
    # the runtime enable flag *and* a live nFAULT reading. Either term alone
    # is unsafe -- dropping the flag arms the stage in factory images, dropping
    # nFAULT releases it onto a faulted gate driver.
    enable_sites = call_sites(init_calls, "escSetPowerStageEnable")
    if len(enable_sites) != 1:
        fail("initCorePeripherals(): escSetPowerStageEnable() must be called exactly "
             "once, found %d call(s)" % len(enable_sites))
    enclosing = if_conditions(init_stmts)
    enable_line = enable_sites[0][0]
    if enable_sites[0][2]:
        fail("initCorePeripherals() line %d: escSetPowerStageEnable() sits inside a "
             "preprocessor guard %s; it must be reached through the runtime "
             "nFAULT check instead" % (enable_line, enable_sites[0][2]))
    condition = enclosing.get(enable_line)
    if condition is None:
        fail("initCorePeripherals() line %d: escSetPowerStageEnable() is not inside an "
             "`if` -- the power stage would be enabled unconditionally, "
             "including on the nFAULT=0 path" % enable_line)
    if condition != POWER_STAGE_CONDITION:
        fail("initCorePeripherals() line %d: the startup power-stage guard "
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
    """Every board HAL source must be registered in *both* target groups.

    A file on disk is not a file that gets compiled: the Task 1 gate reads the
    uvproj, and a target that silently lacks a board driver would fail to link
    (that driver undefined) -- but the failure would look like a build problem,
    not a project-file problem, and only on one node. After the split there are
    ten such modules instead of two, and both nodes must list all ten.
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
        registered = {entry[0] for entry in entries}
        for module in BOARD_SOURCES:
            hits = [entry for entry in entries if entry[0] == module.name]
            if not hits:
                fail("uvproj target %s: %s is not registered -- a file that "
                     "exists on disk is not a file that gets compiled"
                     % (name, module.name))
            for file_name, file_type, path in hits:
                if file_type != "1":
                    fail("uvproj target %s: %s has FileType=%r, must be "
                         "1 (C source)" % (name, file_name, file_type))
                expected = ".\\Mcu\\8051u\\Src\\%s" % module.name
                if path != expected:
                    fail("uvproj target %s: %s FilePath is %r, expected %r"
                         % (name, file_name, path, expected))
        for retired in RETIRED_SOURCES:
            if retired.name in registered:
                fail("uvproj target %s: %s is still registered even though the "
                     "module was split up; keeping it compiles a second copy "
                     "of every board driver" % (name, retired.name))
    return [block.findtext("TargetName") for block in blocks]


def check_hal_ownership():
    """The orchestrator lives in board_init.c and nowhere else, and the
    upstream-shaped extern declarations stay in peripherals.h.

    Both directions are load bearing: a stale definition left in one of the
    driver modules would be a duplicate symbol the linker resolves by accident,
    and dropping the extern from peripherals.h would change which header main.c
    depends on -- a silent include-contract change that still compiles.

    Comments are stripped first, so a commented-out `void initCorePeripherals(`
    cannot stand in for the definition. The retired `peripherals.c` is asserted
    *absent* rather than merely unread: a re-created monolith holding a second
    copy of every driver would surface as a duplicate-symbol error on one node
    only, which reads as a build problem rather than as a reverted refactor.
    """
    stripped = {}
    for path in BOARD_SOURCES:
        if not path.exists():
            fail("missing %s -- the board HAL is split across ten modules "
                 "and a missing one silently stops being part of the bring-up "
                 "contract" % path.relative_to(ROOT))
        stripped[path] = strip_c_comments(path.read_text(
            encoding="utf-8", errors="replace"))
    for path in RETIRED_SOURCES:
        if path.exists():
            fail("%s exists again: the register HAL is split by "
                 "responsibility and every driver has exactly one owner"
                 % path.relative_to(ROOT))

    if not PERIPHERALS_H.exists():
        fail("missing %s" % PERIPHERALS_H.relative_to(ROOT))
    header = strip_c_comments(PERIPHERALS_H.read_text(encoding="utf-8",
                                                      errors="replace"))
    for name in ("initCorePeripherals", "enableCorePeripherals"):
        for path, text in stripped.items():
            if path is BOARD_INIT_C:
                continue
            if re.search(r"^\s*void\s+%s\s*\(" % name, text, re.M):
                fail("%s defines %s(); the orchestrator belongs in "
                     "board_init.c (a duplicate definition here would only be "
                     "caught by the linker, per translation unit)"
                     % (path.relative_to(ROOT), name))
        if not re.search(r"^\s*extern\s+void\s+%s\s*\(" % name, header, re.M):
            fail("peripherals.h must keep the `extern void %s(void)` "
                 "declaration: main.c includes peripherals.h for these entry "
                 "points, and moving the declaration with the implementation "
                 "silently changes that include contract" % name)
    return stripped


def check():
    if not BOARD_INIT_C.exists():
        fail("missing %s" % BOARD_INIT_C.relative_to(ROOT))
    if not PERIPHERALS_H.exists():
        fail("missing %s" % PERIPHERALS_H.relative_to(ROOT))

    stripped = check_hal_ownership()
    positions, tail_lines = check_orchestrator(stripped[BOARD_INIT_C])
    names = check_project()
    return positions, tail_lines, names


def selftest():
    """Every mutation below must be rejected."""
    raw = BOARD_INIT_C.read_text(encoding="utf-8", errors="replace")

    # The ownership assertions live outside check_orchestrator (they are about
    # which module a definition sits in, not about its statement order), so
    # they need their own mutation set. Filesystem-level mutations -- a driver
    # module that disappears, a retired monolith that comes back -- are checked
    # on a scratch copy of the tree rather than by mutating a string, because
    # the gate reads paths off disk.
    for module in BOARD_SOURCES:
        if not module.exists():
            raise Failure("selftest fixture drift: %s is missing from the tree"
                          % module.name)
    for retired in RETIRED_SOURCES:
        if retired.exists():
            raise Failure("selftest fixture drift: %s still exists"
                          % retired.name)
    if not RETIRED_SOURCES:
        raise Failure("selftest: no retired source is listed, so the "
                      "re-created-monolith mutation cannot be expressed")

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
        ("interrupt enable moved before escSerialInit",
         edit(drop(raw, "    __enable_irq();\n"),
              "    escSerialInit();\n",
              "    __enable_irq();\n    escSerialInit();\n")),
        ("IWDG_Init moved before UN_PWMB_Init",
         edit(raw, "    UN_PWMB_Init();\n",
              "    IWDG_Init();\n    UN_PWMB_Init();\n")),
        ("escSerialInit moved before UN_PWMB_Init",
         edit(drop(raw, "    escSerialInit();\n"),
              "    UN_PWMB_Init();\n",
              "    escSerialInit();\n    UN_PWMB_Init();\n")),
        ("escSerialInit removed",
         drop(raw, "    escSerialInit();\n")),
        ("escSerialInit hidden under a profile guard",
         edit(raw, "    escSerialInit();\n",
              "#if ESC_DEBUG_UART_ENABLE\n"
              "    escSerialInit();\n#endif\n")),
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
        ("power-stage setter hoisted out of its guard",
             edit(raw,
              "    if (escPowerStageEnabled() && !driverFaultPresent()) {\n"
              "        escSetPowerStageEnable(1);\n    }\n",
              "    escSetPowerStageEnable(1);\n")),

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

    count = len(mutations)
    count += selftest_ownership()

    print("selftest ok: %d mutations, all rejected" % count)


def selftest_ownership():
    """Prove the ownership assertions reject a reverted or duplicated split.

    These mutate the tree on disk (a module that vanishes, a retired monolith
    that returns, an orchestrator definition that reappears in a driver module,
    a module unregistered from the project file) rather than a string, because
    the gate reads paths off disk. Everything is restored in a finally block,
    and the real tree is re-verified afterwards so a crash cannot leave the
    repository in a mutated state.
    """
    import shutil
    import tempfile

    def ownership_rejected():
        try:
            check_hal_ownership()
            check_project()
        except Failure:
            return True
        return False

    # The unmodified tree must be accepted first, otherwise a check that is
    # stricter than the shipped source cannot be used as a gate at all.
    if ownership_rejected():
        raise Failure("selftest: the unmodified HAL ownership was rejected -- "
                      "the ownership check is stricter than the shipped source")

    driver = next(m for m in BOARD_SOURCES if m is not BOARD_INIT_C)
    backups = {}
    scratch = None
    try:
        scratch = tempfile.mkdtemp(prefix="board-init-selftest-")
        for module in BOARD_SOURCES:
            target = Path(scratch) / module.name
            shutil.copy2(str(module), str(target))
            backups[module] = target
        retired = RETIRED_SOURCES[0]

        cases = []

        def case(label):
            """Assert the gate refuses the mutation currently on disk.

            Evaluated immediately, while the mutation is in place: a deferred
            check would run against the restored tree and pass vacuously, which
            is exactly the failure mode this selftest exists to prevent.
            """
            if ownership_rejected():
                cases.append(label)
                print("  rejected: %s" % label)
                return
            raise Failure("selftest: mutation %r was accepted -- the checker "
                          "is not actually pinning that ownership rule" % label)

        # 1. a driver module disappears from the tree
        module = driver
        module.unlink()
        case("driver module deleted (%s)" % module.name)
        shutil.copy2(str(backups[module]), str(module))

        # 2. the retired monolith comes back holding a second copy of a driver
        retired.write_text("void PWMA_Init(void) {\n}\n", encoding="utf-8")
        case("retired peripherals.c re-created")
        retired.unlink()

        # 3. the orchestrator reappears inside a driver module
        saved = module.read_text(encoding="utf-8")
        module.write_text(
            saved + "\nvoid initCorePeripherals(void)\n{\n    EA = 1;\n}\n",
            encoding="utf-8")
        case("orchestrator duplicated into %s" % module.name)
        module.write_text(saved, encoding="utf-8")

        # 4. the retired source exists but carries no live definition: proves
        #    the presence check is not satisfied by commented-out text
        retired.write_text("/* void initCorePeripherals(void) { } */\n",
                           encoding="utf-8")
        case("retired source present but only a comment")
        retired.unlink()

        # 5. a board module dropped from the project file
        project_text = UVPROJ.read_text(encoding="utf-8")
        needle = "<FileName>%s</FileName>" % module.name
        occurrences = project_text.count(needle)
        if occurrences != 2:
            raise Failure("selftest fixture drift: %s appears %d time(s) in "
                          "the uvproj, expected 2 (one per target)"
                          % (module.name, occurrences))
        UVPROJ.write_text(project_text.replace(
            needle, "<FileName>ghost.c</FileName>", 2), encoding="utf-8")
        case("%s unregistered from the uvproj" % module.name)
        UVPROJ.write_text(project_text, encoding="utf-8")

        # 6. the retired monolith is still registered in the project file
        entries = ("<File><FileName>peripherals.c</FileName>"
                   "<FileType>1</FileType>"
                   "<FilePath>.\\Mcu\\8051u\\Src\\peripherals.c</FilePath>"
                   "</File>")
        with_retired = project_text.replace(
            "<FileName>%s</FileName>" % module.name,
            "<FileName>%s</FileName>%s" % (module.name, entries), 1)
        UVPROJ.write_text(with_retired, encoding="utf-8")
        case("retired peripherals.c still registered in the uvproj")
        UVPROJ.write_text(project_text, encoding="utf-8")
    finally:
        for module, backup in backups.items():
            if not module.exists():
                shutil.copy2(str(backup), str(module))
        if RETIRED_SOURCES[0].exists():
            RETIRED_SOURCES[0].unlink()
        if scratch:
            shutil.rmtree(scratch, ignore_errors=True)

    # Leave no trace: the real tree must still pass.
    if ownership_rejected():
        raise Failure("selftest: the tree did not recover after the ownership "
                      "mutations -- something was not restored")
    return len(cases)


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
    print("  escSerialInit@%d -> IWDG_Init@%d -> EA=1 (serial boundary, "
          "then profile-conditional watchdog)"
          % (tail_lines["escSerialInit"], tail_lines["IWDG_Init"]))
    print("  HAL ownership: %d modules, orchestrator only in board_init.c, "
          "retired peripherals.c absent" % len(BOARD_SOURCES))
    print("OK: initCorePeripherals() keeps the board bring-up order and "
          "enableCorePeripherals() is still a bare EA = 1")
    return 0


if __name__ == "__main__":
    sys.exit(main())
