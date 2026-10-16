#!/usr/bin/env python3
"""Static gate for the AM32 AI8051U hardware / image build contract.

This is the *baseline* task of the Coreboard stabilisation work: it pins down
every fact about the production source tree and the generated map/HEX images
that later steps (image profile work, HAL extraction) are not allowed to move.
Nothing here builds, flashes or writes firmware -- it only reads.

Usage:
    python3 tools/verify-esc-build-contract.py                # source + image
    python3 tools/verify-esc-build-contract.py --source-only  # skip map/HEX
    python3 tools/verify-esc-build-contract.py --build-log /tmp/am32.log
    python3 tools/verify-esc-build-contract.py --selftest     # profile gate only

`--build-log` may be repeated (one log per uVision target) or given as
`TARGET=PATH`. When omitted, $AM32_BUILD_LOG is used if it exists -- build-app.sh
already exposes that variable, so no build script change is needed to feed the
compiler-warning half of the gate. Note that build-app.sh overwrites its log per
target, so gating both nodes takes two invocations:

    AM32_BUILD_LOG=/tmp/a.log tools/build-app.sh AM32
    AM32_BUILD_LOG=/tmp/b.log tools/build-app.sh AM32_B
    python3 tools/verify-esc-build-contract.py --build-log AM32=/tmp/a.log \
                                               --build-log AM32_B=/tmp/b.log

Design notes (why these assertions are written the way they are):

* Fragments are matched against **comment-stripped, whitespace-collapsed** code
  lines. A substring check on raw text can be satisfied by a comment that
  *documents* the very change the assertion is meant to forbid -- see the
  note in verify-runtime-config.py about the console latch assertion that used
  to pass against its own removal comment. Stripping comments removes that
  class of false pass while still tolerating reformatting (column alignment
  in board_pwm.c / board_gpio.c is hand-tuned and must not be load-bearing).
* The PWM event registers get a **uniform-value** assertion on top of the
  fragment one, because "the fragment appears somewhere" is not the contract:
  the contract is that *every* commutation issues COMG and the init path
  issues only UG. A single stray `EGR = 0x01` in phaseouts.c satisfies a
  substring check and still mis-times the three-phase bridge. Both are also
  swept across *all six* board_* owners, so a COMG written into an init file
  (or an UG written into the commutation path) is caught wherever it lands.
* Map assertions cross-check the HEX: the set of 8-byte vector slots holding an
  `LJMP` (opcode 0x02) must be exactly the five declared ISRs. A sixth ISR
  cannot be added silently, and a missing one is caught in both artefacts.
* The factory-image switch contract is resolved out of
  app/Inc/esc_image_profile.h through that file's own preprocessor evaluator
  (imported, same as tools/verify-esc-image.py does). It used to be pinned on
  the raw `#ifndef` fallback text in targets.h, which is dead code: three of
  those fallbacks are 1 while the production profile compiles them to 0, so the
  old assertion contradicted what actually ships and would have rejected a
  correct cleanup. `--selftest` proves the new gate is live by flipping each
  production `#define` to 1 and requiring a failure.
"""

from pathlib import Path
import argparse
import importlib.util
import os
import re
import sys
import xml.etree.ElementTree as ET


ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "app" / "Mcu" / "8051u" / "Src"

TARGETS_H = ROOT / "app" / "Inc" / "targets.h"
PROFILE_H = ROOT / "app" / "Inc" / "esc_image_profile.h"
PROFILE_CHECKER = ROOT / "tools" / "verify-image-profile.py"
EEPROM_C = ROOT / "app" / "Src" / "eeprom.c"
UVPROJ = ROOT / "app" / "AM32_AI8051U.uvproj"
PHASEOUTS_C = ROOT / "app" / "Mcu" / "8051u" / "Src" / "phaseouts.c"
UART_C = ROOT / "app" / "Mcu" / "8051u" / "Src" / "uart.c"
ESC_SERIAL_C = ROOT / "app" / "Src" / "esc_serial.c"
ESC_SERIAL_H = ROOT / "app" / "Inc" / "esc_serial.h"
ESC_PROTOCOL_PY = ROOT / "tools" / "verify-esc-protocol.py"
SIGNAL_C = ROOT / "app" / "Src" / "signal.c"
BOARD_INIT_C = ROOT / "app" / "Mcu" / "8051u" / "Src" / "board_init.c"
PERIPHERALS_H = ROOT / "app" / "Mcu" / "8051u" / "Inc" / "peripherals.h"
COMMUTATE_H = ROOT / "app" / "Mcu" / "8051u" / "Inc" / "commutate.h"
BOARD_COMPARE_C = SRC / "board_compare.c"
BOARD_PROTECTION_C = SRC / "board_protection.c"
MAIN_C = ROOT / "app" / "Src" / "main.c"
ISR_C = SRC / "stc8051u_it.c"
SOUNDS_C = ROOT / "app" / "Src" / "sounds.c"
SOUNDS_H = ROOT / "app" / "Inc" / "sounds.h"

# The register HAL is split by responsibility (Task 5).  `peripherals.c` no
# longer exists; `peripherals.h` is still the single compatibility header every
# AM32 source includes, and the declarations were deliberately *not* moved into
# per-module headers so that include contract does not change.
BOARD_CLOCK_C = SRC / "board_clock.c"        # clock source + start-up fault exit
BOARD_GPIO_C = SRC / "board_gpio.c"          # port modes + bring-up beacons
BOARD_COMPARE_C = SRC / "board_compare.c"    # BEMF comparator
BOARD_PWM_C = SRC / "board_pwm.c"            # PWMA init + PWM register accessors
BOARD_TIMERS_C = SRC / "board_timers.c"      # TMR0/1/4, TMR2, PWMB shutdown
BOARD_PROTECTION_C = SRC / "board_protection.c"  # ENABLE, nFAULT, WDT, SW reset

# Every module that owns a piece of the board HAL.  Order matters only for the
# failure message; the set is what is load bearing.
BOARD_SOURCES = (BOARD_INIT_C, BOARD_CLOCK_C, BOARD_GPIO_C, BOARD_COMPARE_C,
                 BOARD_PWM_C, BOARD_TIMERS_C, BOARD_PROTECTION_C)

# Per-module function ownership.  A function that is defined in two modules is a
# duplicate symbol the linker resolves by accident; a function that is defined in
# none of them fails to link with an error that reads like a build problem, not
# like a missing board driver.
BOARD_OWNERSHIP = {
    BOARD_CLOCK_C: ("configSystemClock", "escClockFaultPending",
                    "escClockFaultBlink"),
    BOARD_GPIO_C: ("GPIO_Init",),
    BOARD_COMPARE_C: ("CMP_Init",),
    BOARD_PWM_C: ("PWMA_Init", "generatePwmTimerEvent", "SET_PRESCALER_PWM",
                  "SET_AUTO_RELOAD_PWM", "SET_DUTY_CYCLE_ALL", "setPWMCompare1",
                  "setPWMCompare2", "setPWMCompare3",
                  "escPhaseLowEnableCount"),
    BOARD_TIMERS_C: ("TMR0_Init", "TMR1_Init", "TMR4_Init", "UN_TIM2_Init",
                     "UN_PWMB_Init"),
    BOARD_PROTECTION_C: ("driverDisable", "driverEnable",
                         "driverFaultPresent", "escPowerStageEnabled",
                         "escSetPowerStageEnable", "escResetCauseWdtFlag",
                         "initAfterJump", "escSoftwareReset", "IWDG_Init"),
    BOARD_INIT_C: ("initCorePeripherals", "enableCorePeripherals"),
}

# Anything that would mean the split was silently undone or bypassed.
FORBIDDEN_SOURCES = (SRC / "peripherals.c",)

# Per-target generated artefacts: target name -> (map, hex).
IMAGES = {
    "AM32": (ROOT / "app" / "Listings" / "AM32_AI8051U.map",
             ROOT / "app" / "Objects" / "AM32_AI8051U.hex"),
    "AM32_B": (ROOT / "app" / "Listings" / "AM32_AI8051U_b.map",
              ROOT / "app" / "Objects" / "AM32_AI8051U_b.hex"),
    "AM32_C": (ROOT / "app" / "Listings" / "AM32_AI8051U_c.map",
              ROOT / "app" / "Objects" / "AM32_AI8051U_c.hex"),
    "AM32_D": (ROOT / "app" / "Listings" / "AM32_AI8051U_d.map",
              ROOT / "app" / "Objects" / "AM32_AI8051U_d.hex"),
    "AM32_E": (ROOT / "app" / "Listings" / "AM32_AI8051U_e.map",
              ROOT / "app" / "Objects" / "AM32_AI8051U_e.hex"),
    "AM32_F": (ROOT / "app" / "Listings" / "AM32_AI8051U_f.map",
              ROOT / "app" / "Objects" / "AM32_AI8051U_f.hex"),
}

# Accepted --build-log label prefixes. Anything else before an `=` is treated as
# part of the path, so a log file whose name contains `=` still works.
KNOWN_TARGETS = tuple(IMAGES)

# INTVECTOR(0x0000) puts interrupt vector n at program base + 8n + 3.
VECTOR_BASE = 0xFF0000
VECTOR_STRIDE = 8
VECTOR_ENTRY_OFFSET = 3

EXPECTED_VECTORS = {
    1: 0xFF000B,   # COM_TIMER_IRQHandler  (TMR0 commutation timer)
    4: 0xFF0023,   # CONTROL_UART_IRQHandler(UART1 KISS + console)
    5: 0xFF002B,   # ADC_IRQHandler       (current / voltage)
    20: 0xFF00A3,  # TWENTY_KHZ_IRQHandler (TMR4 20 kHz main loop)
    21: 0xFF00AB,  # CMP_IRQHandler       (BEMF zero cross)
}

# AI8051U-34K64: 34 KB of program flash, written from base 0xFF0000.
PROGRAM_REGION_BYTES = 0x8800

# Every switch the factory image must compile off.
#
# These are asserted against the *effective* production profile value, resolved
# out of app/Inc/esc_image_profile.h by that file's own preprocessor evaluator
# (shared with tools/verify-image-profile.py and tools/verify-esc-image.py) --
# **not** against the `#ifndef` compatibility fallbacks in app/Inc/targets.h.
# Those fallbacks are dead code (the profile header is included first), so a
# raw-text pin on them is not a contract at all: it can only ever disagree
# with what ships. It did exactly that -- three of them are 1 in targets.h while
# the production profile compiles them to 0 -- which would have made a correct
# cleanup of those dead blocks fail this gate. Deleting dead code is not a
# hardware regression.
#
# The isolated-UART switches (ESC_UART_BRINGUP / _P1 / _RAW_RX_ACK / _RX_PROBE /
# _SOFT_TEST) are deliberately absent: section 4 of the profile header `#undef`s
# and re-`#define`s them to 0 for every non-isolated profile, and a
# non-isolated profile can never turn ESC_IMAGE_ISOLATED_UART_LOOP on without
# also being one of the isolated ones -- tools/verify-image-profile.py
# (check_no_dead_isolated_decls / check_every_profile) owns that pair.
PRODUCTION_SWITCHES_OFF = (
    "ESC_POWER_STAGE_ENABLE",
    "ESC_MOTOR_TEST_ENABLE",
    "ESC_RUNTIME_CONFIG_ENABLE",
    "ESC_RESET_DIAG_ENABLE",
    "ESC_BOOT_TRACE",
    "ESC_SERIAL_TELEMETRY_ENABLE",
    "ESC_BRINGUP_LED",
    "ESC_DEBUG_UART_ENABLE",
    "ESC_UART_BRINGUP",
    "ESC_UART_BRINGUP_P1",
    "ESC_UART_RAW_RX_ACK",
    "ESC_UART_RX_PROBE",
    "ESC_UART_SOFT_TEST",
    "ESC_ISR_TIMING_PROBE",
)

PRODUCTION_ENGINE_SWITCH = "ESC_MINIMAL_ENGINE"

# label -> (source file, code fragment). Comment-stripped, whitespace-tolerant.
REQUIRED_FRAGMENTS = (
    # PWMA is the only timer with all six gate-drive outputs on P0.0-P0.5.
    ("PWMA pin mux", BOARD_PWM_C, "PWMA_PS   = 0x55"),
    # CR2.CCPC = 1 turns CCER into a preload register, so CCER writes only take
    # effect on the next COM event. Getting 0x20 here silently breaks phase
    # enable/disable.
    ("PWM control preload", BOARD_PWM_C, "PWMA->CR2 = 0x21"),
    # Dead time is inserted by the hardware (DTR), not by software.
    ("PWM dead time", BOARD_PWM_C, "PWMA->DTR  = DEAD_TIME"),
    # Every commutation must issue a COM event (EGR.COMG) so the preloaded
    # CCER bits take effect. EGR = 0x01 is UG and means something else.
    ("COM update", PHASEOUTS_C, "PWMA->EGR   = 0x20"),
    ("timer update", BOARD_PWM_C, "PWMA->EGR = 0x01"),
    # S1_S = 0b10 selects UART1 on P1.6/P1.7 (not P3.0/P3.1, and P_SW2 is
    # wrong for this port).
    ("UART mux", UART_C,
     "P_SW1 = (unsigned char)((P_SW1 & 0x3F) | 0x80)"),
    # The three-line control-bus port contract. All three are required: a
    # quasi-bidirectional P1.6 loads the shared bus with a ~4K pull-up, and
    # P1SR/P1DR reset to 1111,1111 -- 0 is the fast/strong setting, so setting
    # only P1M1/P1M0 leaves TX on the same footing as a quasi-bidirectional
    # port and the host reads illegal bit patterns.
    ("UART RX high impedance", BOARD_GPIO_C, "P1_MODE_IN_HIZ(GPIO_ModePin_6)"),
    ("UART RX pull-up off", BOARD_GPIO_C, "P1_PULL_UP_DISABLE(GPIO_ModePin_6)"),
    ("UART RX pull-down off", BOARD_GPIO_C, "P1_PULL_DOWN_DISABLE(GPIO_ModePin_6)"),
    ("UART TX push-pull", BOARD_GPIO_C, "P1_MODE_OUT_PP(GPIO_ModePin_7)"),
    ("UART TX fast edges", BOARD_GPIO_C, "P1_SPEED_HIGH(GPIO_ModePin_7)"),
    ("UART TX enhanced drive", BOARD_GPIO_C, "P1_DRIVE_HIGH(GPIO_ModePin_7)"),
    # CMP vector 21 is controlled by CMPCR1 PIE/NIE, not the routed P4.1
    # GPIO-port interrupt enable. P4INTE is required to remain closed.
    ("CMP positive edge init", BOARD_COMPARE_C, "PIE = 0"),
    ("CMP negative edge init", BOARD_COMPARE_C, "NIE = 0"),
    ("CMP edge mask", COMMUTATE_H, "PIE = 0; NIE = 0"),
    ("CMP rising expectation selects falling edge", COMMUTATE_H,
     "PIE = (rising ? 0 : 1)"),
    ("CMP rising expectation selects falling edge NIE", COMMUTATE_H,
     "NIE = (rising ? 1 : 0)"),
    ("P4.1 GPIO interrupt disabled", BOARD_COMPARE_C,
     "P4INTE &= (unsigned char)~CMP_OUTPUT_MODE_PIN"),
    # Arming opens the runtime gate only after success; allOff closes it again.
    ("power stage arm", MAIN_C, "if (!escSetPowerStageEnable(1) || !escPowerStageEnabled())"),
    ("power stage shutdown", PHASEOUTS_C, "escSetPowerStageEnable(0)"),
)

# Dead time is a hardware constant of this board, not a tuning knob.
REQUIRED_DEFINES = (
    (TARGETS_H, "DEAD_TIME", "35"),
)

# (path, short label, assignment regex, the one legal right-hand side, why).
#
# Presence of a fragment is not enough for these: a *uniform* value is the
# actual contract. Writing PWMA->EGR = 0x20 once somewhere satisfies a
# substring check while every commutation still issues the wrong event, and
# mixing 0x01 (UG) into the commutation path compiles and links perfectly.
UNIFORM_WRITES = (
    (PHASEOUTS_C, "COM events only", r"PWMA->EGR\s*=\s*(0x[0-9A-Fa-f]+)", "0x20",
     "every commutation must issue a COM event (EGR.COMG)"),
    (BOARD_PWM_C, "UG events only", r"PWMA->EGR\s*=\s*(0x[0-9A-Fa-f]+)", "0x01",
     "the PWM init path only ever issues an update event (EGR.UG)"),
    (BOARD_PWM_C, "one pin mux", r"PWMA_PS\s*=\s*(0x[0-9A-Fa-f]+)", "0x55",
     "the six gate-drive outputs stay on P0.0-P0.5"),
    (BOARD_PWM_C, "one dead time", r"PWMA->DTR\s*=\s*([A-Za-z_]\w*)",
     "DEAD_TIME", "dead time stays the single hardware constant"),
)

# (path, short label, assignment regex, the value that must appear NOWHERE,
# why). This is the cross-module half of the EGR contract above: the uniform
# assertions pin the file each event *belongs* to, these pin that the other
# event never leaks into it. `require_uniform_write` cannot express that
# (it fails on "no occurrence at all"), and after the HAL split the leak could
# land in any of the six owners, so the sweep is over all of them.
FORBIDDEN_WRITES = (
    (BOARD_PWM_C, "no COMG in the init path",
     r"PWMA->EGR\s*=\s*(0x[0-9A-Fa-f]+)", "0x20",
     "COMG only belongs in phaseouts.c: the init path must not re-trigger the "
      "preloaded CCER bits it just wrote"),
)


def fail(message):
    raise AssertionError(message)


def read_text(path):
    if not path.exists():
        fail("missing file: %s" % path.relative_to(ROOT))
    return path.read_text(encoding="utf-8", errors="replace")


def strip_c_comments(text):
    """Blank out C comments while preserving line structure.

    String and character literals are tracked so that a "//" inside a string
    cannot desynchronise the scanner. Comment bodies are replaced by spaces
    (newlines kept) so that a fragment can never match a comment.
    """
    out = []
    i = 0
    n = len(text)
    state = "code"  # code | line | block | str | chr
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
            if ch == "\n":
                state = "code"
                out.append("\n")
            else:
                out.append(" ")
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
        # inside a string or character literal: copy verbatim, honour escapes
        out.append(ch)
        i += 1
        if ch == "\\" and i < n:
            out.append(text[i])
            i += 1
        elif (state == "str" and ch == '"') or (state == "chr" and ch == "'"):
            state = "code"
    return "".join(out)


def squash(text):
    return re.sub(r"\s+", " ", text).strip()


# `#define` must be the first token on its line: leading whitespace and an
# optional space after `#` are the only things allowed in front of it.
DEFINE_RE = re.compile(r"^[ \t]*#[ \t]*define[ \t]+([A-Za-z_]\w*)")


def normalise_replacement_list(rest):
    """Canonicalise a `#define` replacement list for comparison.

    Collapses internal whitespace and unwraps one layer of fully-enclosing
    parentheses, so `#define X 0`, `#define X  0  /* default */` and
    `#define X (0)` all compare equal while `#define X 0x10` and
    `#define X 0 /* then flipped to 1 elsewhere */` do not.
    """
    value = re.sub(r"\s+", " ", rest).strip()
    if value.startswith("(") and value.endswith(")"):
        depth = 0
        for index, ch in enumerate(value):
            if ch == "(":
                depth += 1
            elif ch == ")":
                depth -= 1
                if depth == 0 and index != len(value) - 1:
                    return value        # trailing text: not a bare group
        value = value[1:-1].strip()
    return value


def parse_defines(text):
    """Every uncommented, line-anchored `#define` in `text`.

    Returns [(lineno, name, value)] in source order, with backslash-newline
    continuations joined and the reported line number pointing at the start of
    the directive.
    """
    joined = []            # [lineno, accumulated text]
    for lineno, line in enumerate(strip_c_comments(text).splitlines(), 1):
        if joined and joined[-1][1].endswith("\\"):
            joined[-1][1] = joined[-1][1][:-1] + line
            continue
        joined.append([lineno, line])

    defines = []
    for lineno, line in joined:
        match = DEFINE_RE.match(line)
        if match:
            defines.append((lineno, match.group(1),
                            normalise_replacement_list(line[match.end():])))
    return defines


def require_code_fragment(source_text, path, fragment, label):
    wanted = squash(fragment)
    for lineno, line in enumerate(strip_c_comments(source_text).splitlines(), 1):
        if wanted in squash(line):
            return lineno
    fail("%s: missing %s: %s" % (path.relative_to(ROOT), label, fragment))


def require_define(text, path, name, value):
    """Require an uncommented, line-anchored `#define NAME value` for `name`.

    A bare `re.search` over the raw file can be satisfied by three different
    things that are not a definition at all:

    * the directive is commented out (`// #define ESC_POWER_STAGE_ENABLE 0`
      or the same inside a `/* */` block) -- so the real line can be disabled
      and the check still passes;
    * the text is not the first token on its line, e.g. a mention inside a
      longer line or a macro body;
    * a *later* duplicate `#define NAME <other>` re-opens the switch while the
      first, correct-looking one still satisfies a "found at least once" test.

    So the comment stripping runs first, the directive is anchored to the start
    of a line, and *every* uncommented definition of the name must carry the
    expected value.
    """
    found = [(lineno, found_value) for lineno, found_name, found_value
             in parse_defines(text) if found_name == name]
    if not found:
        fail("%s: no uncommented, line-anchored `#define %s` at all"
             % (path.relative_to(ROOT), name))
    wrong = [(lineno, found_value) for lineno, found_value in found
             if found_value != value]
    if wrong:
        fail("%s: `#define %s` must expand to %s everywhere, but line%s %s "
             "define%s it as %s -- a commented-out directive does not count, "
             "and a later duplicate silently overrides the earlier one"
             % (path.relative_to(ROOT), name, value,
                "s" if len(wrong) > 1 else "",
                ", ".join(str(lineno) for lineno, _v in wrong),
                "" if len(wrong) > 1 else "s",
                ", ".join(repr(v) for _l, v in wrong)))
    return len(found)


def require_uniform_write(source_text, path, assignment, value, meaning):
    """Every occurrence of `assignment` must write exactly `value`."""
    found = re.findall(assignment, strip_c_comments(source_text))
    if not found:
        fail("%s: no occurrence of %s at all"
             % (path.relative_to(ROOT), assignment))
    wrong = sorted({f for f in found if f.lower() != value.lower()})
    if wrong:
        fail("%s: %s is written as %s, must be %s everywhere (%d write(s), "
             "offenders: %s)"
             % (path.relative_to(ROOT), assignment.split("\\s*")[0], wrong,
                value, len(found), ", ".join(wrong[:4])))
    return len(found)


def require_forbidden_write(source_text, path, assignment, value, why):
    """`assignment` must never write `value` in this file.

    `require_uniform_write` pins what a file *may* write but insists the file
    writes the assignment at all, so it cannot express "this event must never
    appear here". That absence is the real half of the UG/COMG split: a COMG
    leaking into the PWM init path re-triggers the CCER bits it just wrote,
    and a stray `EGR = 0x01` in the commutation path reloads ARR and wastes a
    PWM cycle. Both compile and link silently.
    """
    offenders = sorted({f for f in re.findall(assignment,
                                             strip_c_comments(source_text))
                        if f.lower() == value.lower()})
    if offenders:
        fail("%s: %s is written as %s here (%d time(s)) -- %s"
             % (path.relative_to(ROOT), assignment.split("\\s*")[0], value,
                len(re.findall(assignment, strip_c_comments(source_text))),
                why))
    return 0


def function_body(source, name):
    """Return one top-level function body with comments removed."""
    code = strip_c_comments(source)
    match = re.search(r"^[A-Za-z_]\w*(?:[ \t\*]+[A-Za-z_]\w*)*[ \t\*]+"
                      + re.escape(name) + r"\s*\([^{};]*\)\s*\{", code, re.M)
    if not match:
        fail("missing function definition: %s" % name)
    start = match.end()
    depth = 1
    for index in range(start, len(code)):
        if code[index] == "{":
            depth += 1
        elif code[index] == "}":
            depth -= 1
            if depth == 0:
                return code[start:index]
    fail("unterminated function definition: %s" % name)


def block_body(source, marker):
    """Return the brace-delimited block immediately following a marker."""
    start = source.find(marker)
    if start < 0:
        fail("missing required block marker: %s" % marker)
    opening = source.find("{", start + len(marker))
    if opening < 0:
        fail("missing block body after marker: %s" % marker)
    depth = 1
    for index in range(opening + 1, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[opening + 1:index]
    fail("unterminated block after marker: %s" % marker)


def check_startup_beep_window(overrides=None):
    """Production boot beeps through a temporary power-stage window.

    The factory profile keeps ESC_POWER_STAGE_ENABLE=0, so the bridge is
    closed at boot and a bare playStartupTune() is physically silent. The
    window enables DRV8320 only while nFAULT reads high, plays the upstream
    three-tone tune, then allOff()s and disables again -- a short beep, never
    a motor start. Service images are UART-only and must not compile it.
    """
    overrides = overrides or {}

    def text(path):
        return overrides.get(path, read_text(path))

    sounds = text(SOUNDS_C)
    guard = sounds.find("#if !ESC_DEBUG_UART_ENABLE")
    definition = sounds.find("void playStartupTuneWithPowerStageWindow(void)")
    if guard < 0 or definition < 0 or guard > definition:
        fail("sounds.c: beep window must sit under #if !ESC_DEBUG_UART_ENABLE")
    header = text(SOUNDS_H)
    if header.find("#if !ESC_DEBUG_UART_ENABLE") < 0 or \
       "playStartupTuneWithPowerStageWindow" not in header:
        fail("sounds.h: beep window declaration must stay service-gated")
    body = function_body(sounds, "playStartupTuneWithPowerStageWindow")
    if "driverFaultPresent()" not in body or \
       "escSetPowerStageEnable(1)" not in body:
        fail("sounds.c: window must gate the enable on live nFAULT")
    if body.index("driverFaultPresent()") > body.index("escSetPowerStageEnable(1)"):
        fail("sounds.c: nFAULT check must precede the window enable")
    for token in ("startupTuneKeepEnable()", "allOff()", "escSetPowerStageEnable(0)"):
        if token not in body:
            fail("sounds.c: window must contain %s" % token)
    if "playStartupTune()" in body:
        fail("sounds.c: window tune must not use tone()/allOff() segments")
    tail = body[body.index("startupTuneKeepEnable()"):]
    if tail.count("allOff()") != 1 or \
       "escSetPowerStageEnable(0)" not in tail or \
       not (tail.index("allOff()") < tail.index("escSetPowerStageEnable(0)")):
        fail("sounds.c: window end must be exactly one allOff, then disable")
    for token in ("startMotor(", "armed=", "running="):
        if token in body:
            fail("sounds.c: window must never start the motor (%s)" % token)

    silence = function_body(sounds, "beepSilenceKeepEnable")
    for token in ("PWMA->CCER1 = 0x00", "PWMA->CCER2 = 0x00", "PWMA->EGR = 0x20"):
        if token not in silence:
            fail("sounds.c: inter-segment silence must clear %s" % token)
    for token in ("escSetPowerStageEnable", "driverDisable", "DRIVER_ENABLE_PIN"):
        if token in silence:
            fail("sounds.c: inter-segment silence must not touch ENABLE (%s)"
                 % token)
    tune = function_body(sounds, "startupTuneKeepEnable")
    tone = function_body(sounds, "startupToneKeepEnable")
    if "delayMillis(2U)" not in tune or "driverFaultPresent()" not in tune:
        fail("sounds.c: startup tune must wait for DRV8320 wake and recheck nFAULT")
    if "driverFaultPresent()" in tone:
        fail("sounds.c: startup tone must not treat ENABLE transients as run faults")
    for token in ("startupToneKeepEnable(55U, 3U)",
                  "startupToneKeepEnable(40U, 5U)",
                  "startupToneKeepEnable(25U, 6U)"):
        if token not in tune:
            fail("sounds.c: window tune must keep the AM32 segment %s" % token)
    if "SET_PRESCALER_PWM(prescale)" not in tone or "comStep(phase)" not in tone:
        fail("sounds.c: startup tone helper must apply its prescale and phase")
    if tune.count("startupToneKeepEnable(") != 3:
        fail("sounds.c: startup tune must invoke exactly three tone segments")
    if tone.count("beepSilenceKeepEnable();") != 1 or \
       sounds.count("beepSilenceKeepEnable();") != 1:
        fail("sounds.c: tone helper must have one normal segment silence exit")
    if "__disable_irq()" not in tune or "__enable_irq()" not in tune or \
       not (tune.index("__disable_irq()") < tune.index("startupToneKeepEnable")) or \
       not (tune.rindex("__enable_irq()") > tune.rindex("startupToneKeepEnable")):
        fail("sounds.c: window tune must bracket the segments with "
             "irq disable/enable like upstream playStartupTune")

    main = function_body(text(MAIN_C), "main")
    if "playStartupTuneWithPowerStageWindow()" not in main:
        fail("main.c: production boot must beep through the power-stage window")
    if "playStartupTune()" in main:
        fail("main.c: production boot must not beep with the stage closed")
    if "startMotor(" in main:
        fail("main.c: boot path must never start the motor")


def check_commutation_gating(overrides=None):
    """Polling/interrupt-mode gating must match AM32 polarity.

    old_routine=1 is the polling/startup mode (upstream main.c:1420); the
    20kHz polling block runs on it, and a step wrap writes desync_check, not
    old_routine (upstream main.c:875-885). Inverting the gate or forcing
    polling on wrap stalls the chain after the first edge: CMP re-arm (which
    requires !old_routine) and polling BEMF both stop.
    """
    overrides = overrides or {}

    def text(path):
        return overrides.get(path, read_text(path))

    main = text(MAIN_C)
    tick = function_body(main, "tenKhzRoutine")
    if "if(old_routine && running)" not in tick:
        fail("main.c: 20kHz polling BEMF must run on old_routine && running")
    if "if(!old_routine && running)" in tick:
        fail("main.c: inverted polling gate stalls startup and closed loop")
    commutate = function_body(main, "commutate")
    if "step=1; old_routine=1" in commutate or \
       "step=6; old_routine=1" in commutate:
        fail("main.c: step wrap must not force old_routine=1")
    if commutate.count("old_routine=1") != 1 or \
       "polling_mode_changeover" not in commutate:
        fail("main.c: commutate may only set old_routine=1 on the "
             "low-speed return to polling")


def check_arming_beep_deferral(overrides=None):
    """The arming chime must not execute inside the 20kHz ISR.

    tenKhzRoutine() runs in the TMR4 ISR (hardware-fixed priority 0, the
    lowest). playInputTune() blocks ~300ms and disables IRQs internally, and
    the cell-count loop stretches that past two seconds -- inside the ISR
    that wedges the commutation chain and the serial port (zero throttle for
    ~2s, then throttle, leaves P4.1 dark and P1.7 wedged low until power
    cycle). The ISR therefore only raises input_tune_pending (keeping the
    upstream cell-count/single-chime semantics); the production main loop
    takes-and-clears it after escSerialPoll() and plays the chime there.
    The service/UART-only branch must never play a motor chime.
    """
    overrides = overrides or {}

    def text(path):
        return overrides.get(path, read_text(path))

    main = text(MAIN_C)
    tick = function_body(main, "tenKhzRoutine")
    for token in ("playInputTune(", "playInputTune2(", "playStartupTune(",
                  "playDefaultTone(", "playChangedTone(", "playBeaconTune3(",
                  "delayMillis(", "delayMicros(", "__disable_irq()",
                  "__enable_irq()"):
        if token in tick:
            fail("main.c: tenKhzRoutine() (TMR4 ISR) must not contain %s -- "
                 "the arming chime blocks with IRQs disabled; the ISR only "
                 "raises input_tune_pending" % token)
    gate_start = tick.find("if(!armed && inputSet && adjusted_input==0U)")
    if gate_start < 0:
        fail("main.c: arming gate missing from tenKhzRoutine()")
    gate = tick[gate_start:]
    if "armed=1" not in gate or "input_tune_pending" not in gate:
        fail("main.c: arming gate must set armed=1 and raise "
             "input_tune_pending")
    if gate.find("armed=1") > gate.find("input_tune_pending"):
        fail("main.c: armed=1 must precede the pending chime request")

    body = function_body(main, "main")
    window = body.find("playStartupTuneWithPowerStageWindow();")
    if window < 0:
        fail("main.c: production boot window marker missing")
    prod = body[window:]
    if "input_tune_pending=0" not in prod or "playInputTune()" not in prod:
        fail("main.c: production main loop must consume input_tune_pending "
             "and play the chime")
    if not (prod.find("escSerialPoll()") < prod.find("input_tune_pending=0")
            < prod.find("playInputTune()")):
        fail("main.c: main loop must poll serial, then take-and-clear "
             "pending, then play")
    # The only playInputTune() in main() is the deferred consumer after the
    # boot window: the service/UART-only branch stays silent.
    if body.count("playInputTune()") != 1 or \
            body.rfind("playInputTune()") < window:
        fail("main.c: the only playInputTune() in main() must be the "
             "deferred consumer")


def check_motor_start_wake_deferral(overrides=None):
    """Do not commutate in the same tick as DRV8320 ENABLE."""
    overrides = overrides or {}

    def text(path):
        return overrides.get(path, read_text(path))

    main = text(MAIN_C)
    start = function_body(main, "startMotor")
    tick = function_body(main, "motorStartTick")
    if "motor_start_pending=1" not in start or \
       "motor_start_wait_ticks=MOTOR_START_WAKE_TICKS" not in start:
        fail("main.c: startMotor must defer after enabling the gate driver")
    deferred_start = start[:start.index("motor_start_pending=1")]
    for token in ("commutate()", "enableCompInterrupts()", "running=1"):
        if token in deferred_start:
            fail("main.c: startMotor must not %s before wake delay" % token)
    if "motor_start_wait_ticks--" not in tick or \
       "motor_start_wait_ticks!=0U" not in tick:
        fail("main.c: motorStartTick must implement a bounded wake wait")
    for token in ("commutate()", "SET_INTERVAL_TIMER_COUNT(5000)",
                  "running=1", "enableCompInterrupts()"):
        if token not in tick:
            fail("main.c: motorStartTick must complete startup with %s" % token)
    if not (tick.index("commutate()") < tick.index("running=1") <
            tick.index("enableCompInterrupts()")):
        fail("main.c: startup order must be commutate, running, comparator")
    if "driverFaultPresent()" not in tick or "signalLockout()" not in tick:
        fail("main.c: wake-time fault must abort and disarm pending start")
    if "motorStartTick();" not in function_body(main, "tenKhzRoutine"):
        fail("main.c: tenKhzRoutine must service pending motor startup")


def check_cmp_power_runtime_contract(overrides=None):
    """Check edge re-arm on filtered CMP events and fail-closed enable flow."""
    overrides = overrides or {}

    def text(path):
        return overrides.get(path, read_text(path))

    commutate = strip_c_comments(text(COMMUTATE_H))
    if "PIE = (rising ? 0 : 1)" not in commutate or \
       "NIE = (rising ? 1 : 0)" not in commutate:
        fail("commutate.h: rising=1 must arm only CMP falling edge (NIE); rising=0 only PIE")
    if "do { PIE = 0; NIE = 0; } while (0)" not in commutate:
        fail("commutate.h: CMP mask must close both edge enables")

    compare = strip_c_comments(text(BOARD_COMPARE_C))
    if re.search(r"P4INTE\s*\|=", compare) or \
       "P4INTE &= (unsigned char)~CMP_OUTPUT_MODE_PIN" not in compare:
        fail("board_compare.c: P4.1 GPIO interrupt must remain disabled")

    main = text(MAIN_C)
    change = function_body(main, "changeCompInput")
    if not (change.index("maskPhaseInterrupts()") < change.index("CMPIF=0") <
            change.index("CMPEXCFG=phase")):
        fail("main.c: changeCompInput must mask/clear old CMP event before changing phase")
    irq = function_body(main, "interruptRoutine")
    if not re.search(r"if\s*\(\s*getCompOutputLevel\(\)\s*==\s*rising\s*\)\s*\{\s*"
                     r"enableCompInterrupts\(\)\s*;\s*return\s*;\s*\}", irq):
        fail("main.c: filtered CMP early return must re-arm the expected edge")
    if not ("maskPhaseInterrupts()" in irq and "SET_AND_ENABLE_COM_INT" in irq):
        fail("main.c: accepted CMP zero-cross must stay masked while scheduling commutation")
    isr = function_body(text(ISR_C), "CMP_IRQHandler")
    if not (isr.index("maskPhaseInterrupts()") < isr.index("CMPIF = 0") <
            isr.index("interruptRoutine()")):
        fail("stc8051u_it.c: CMP ISR must mask, clear CMPIF, then run AM32 filtering")

    protection = text(BOARD_PROTECTION_C)
    setter = function_body(protection, "escSetPowerStageEnable")
    if not ("if (!driverEnable())" in setter and
            setter.index("if (!driverEnable())") < setter.index("power_stage_enable = 1")):
        fail("board_protection.c: runtime enable state may be committed only after driverEnable succeeds")
    if not re.search(r"if\s*\(\s*driverFaultPresent\(\)\s*\)", setter):
        fail("board_protection.c: runtime enable must reject live nFAULT")
    if not re.search(r"if\s*\(\s*driverFaultPresent\(\)\s*\)\s*\{[^}]*return\s+0\s*;", setter, re.S):
        fail("board_protection.c: rejected power-stage enable must return failure")
    driver = function_body(protection, "driverEnable")
    if not re.search(r"if\s*\(\s*driverFaultPresent\(\)\s*\)\s*\{[^}]*return\s+0\s*;", driver, re.S):
        fail("board_protection.c: driverEnable must report fault rejection")
    if not re.search(r"DRIVER_ENABLE_PIN\s*=.*?return\s+1\s*;", driver, re.S):
        fail("board_protection.c: driverEnable must report success only after ENABLE assertion")
    enable_pos = driver.index("DRIVER_ENABLE_PIN =")
    if "driverFaultPresent()" in driver[enable_pos:]:
        fail("board_protection.c: post-ENABLE nFAULT must be checked after DRV8320 tWAKE")

    start_body = function_body(main, "motorStartTick")
    wake_wait = start_body.find("if(motor_start_wait_ticks!=0U)")
    wake_fault_check = start_body.find("if(driverFaultPresent())")
    if wake_wait < 0 or wake_fault_check < 0 or wake_wait > wake_fault_check:
        fail("main.c: motorStartTick must recheck nFAULT after the wake delay")

    pwm_init = function_body(text(BOARD_PWM_C), "PWMA_Init")
    if "P0 &= 0xC0;" not in pwm_init:
        fail("board_pwm.c: clear P0.0-P0.5 latches while preserving P0.6/P0.7")
    latch_clear = pwm_init.index("P0 &= 0xC0;")
    pin_mux = pwm_init.index("PWMA_PS   = 0x55")
    if latch_clear > pin_mux:
        fail("board_pwm.c: clear gate output latches before selecting PWMA pins")
    if not all(token in pwm_init for token in (
            "PWMA->CCR1H = 0x00", "PWMA->CCR2H = 0x00",
            "PWMA->CCR3H = 0x00", "PWMA->CCER1 = 0x00",
            "PWMA->CCER2 = 0x00")):
        fail("board_pwm.c: PWMA must initialize CCR and CCER to the disabled state")

    # nFAULT is observation-only: no latch variable, no halt routine, and
    # driverFaultPresent() must be a pure pin read (no allOff/driverDisable
    # side effects inside it; momentary protection lives in tenKhzRoutine).
    if "driver_fault_latched" in protection or "driverFaultLatched" in protection:
        fail("board_protection.c: nFAULT latch must stay removed")
    if "escDriverFaultHalt" in protection:
        fail("board_protection.c: nFAULT halt must stay removed")
    fault_present = function_body(protection, "driverFaultPresent")
    if "DRIVER_FAULT_PIN" not in fault_present:
        fail("board_protection.c: driverFaultPresent must read the live pin")
    for token in ("allOff()", "driverDisable()", "for (;;)"):
        if token in fault_present:
            fail("board_protection.c: driverFaultPresent must stay side-effect free")

    start = function_body(main, "startMotor")
    if "driverFaultLatched()" in start:
        fail("main.c: nFAULT latch must stay removed from startMotor")
    if not ("driverFaultPresent()" in start and
            "if (!escSetPowerStageEnable(1) || !escPowerStageEnabled())" in start and
            "running=0" in start and "allOff()" in start and "SET_DUTY_CYCLE_ALL(0)" in start):
        fail("main.c: startMotor failure must check fault/status and leave running/PWM off")
    start_failure = block_body(start, "if (!escSetPowerStageEnable(1) || !escPowerStageEnabled())")
    if not all(token in start_failure for token in
               ("running=0", "allOff()", "SET_DUTY_CYCLE_ALL(0)", "return")):
        fail("main.c: power-enable failure branch must clear running/PWM and return")

    phaseouts = function_body(text(PHASEOUTS_C), "allOff")
    if not ("DISABLE_COM_TIMER_INT()" in phaseouts and "PWMA->CCER1 = 0x00" in phaseouts and
            "PWMA->CCER2 = 0x00" in phaseouts and "escSetPowerStageEnable(0)" in phaseouts):
        fail("phaseouts.c: allOff must disable commutation, PWM outputs, and runtime enable")

    # A live nFAULT can arrive after arming and without any serial command.
    # The 20kHz control path must sample it before the normal PWM write,
    # cut PWM and disarm through momentary protection, and leave the tick
    # before any regular duty update can execute. No halt, no latch: the
    # loop and the console stay alive and recovery is automatic.
    tick = function_body(main, "tenKhzRoutine")
    fault_guard = re.search(
        r"if\s*\(\s*driverFaultPresent\(\)\s*&&\s*running\s*\)\s*\{(.*?)\}",
        tick, re.S)
    if not fault_guard:
        fail("main.c: tenKhzRoutine() must check live nFAULT while running")
    fault_body = fault_guard.group(1)
    for token in ("running=0", "armed=0", "input=0", "inputSet=0",
                  "SET_DUTY_CYCLE_ALL(0)", "signalLockout()"):
        if token not in fault_body:
            fail("main.c: runtime nFAULT branch must clear %s and return" % token)
    for token in ("driverFaultLatched", "escDriverFaultHalt"):
        if token in tick:
            fail("main.c: nFAULT latch/halt must stay removed from tenKhzRoutine")
    normal_pwm = tick.find("SET_DUTY_CYCLE_ALL(adjusted_duty_cycle)")
    if normal_pwm < 0 or fault_guard.start() > normal_pwm:
        fail("main.c: runtime nFAULT check must precede the normal PWM update")

    signal = function_body(text(SIGNAL_C), "signalSetInput")
    if "driverFaultLatched()" in signal:
        fail("signal.c: nFAULT latch must stay removed from signalSetInput")
    if not re.search(r"if\s*\(\s*driverFaultPresent\(\)\s*\)\s*return\s*;", signal):
        fail("signal.c: signalSetInput() must ignore new input while nFAULT reads low")
    lockout = function_body(text(SIGNAL_C), "signalLockout")
    if not all(token in lockout for token in ("newinput=0", "inputSet=0", "signal_seen=0")):
        fail("signal.c: signalLockout() must clear stored input and input-seen state")

    # driverEnable must be reachable only through the guarded runtime setter.
    callsites = []
    for path in (ROOT / "app").rglob("*.c"):
        code = strip_c_comments(text(path) if path in overrides else
                                path.read_text(encoding="utf-8", errors="replace"))
        for match in re.finditer(r"\bdriverEnable\s*\(", code):
            close = code.find(")", match.end())
            if close >= 0 and code[close+1:].lstrip().startswith("{"):
                continue
            callsites.append((path, match.start()))
    if len(callsites) != 1 or callsites[0][0] != BOARD_PROTECTION_C or \
       "if (!driverEnable())" not in setter:
        fail("driverEnable must be called only by the guarded board protection setter")


# ------------------------------------------------------------------- ownership

DEFINITION_RE_CACHE = {}


def defined_functions(path):
    """{name: lineno} for every top-level function *definition* in `path`.

    A definition is `void name(` (or another return type) followed by a brace;
    a call, a macro or a comment does not count. `strip_c_comments` runs first
    so a commented-out definition cannot satisfy the ownership table -- that is
    the failure mode the old path-based check had: deleting the code but
    leaving the text would keep it "present".
    """
    if path in DEFINITION_RE_CACHE:
        return DEFINITION_RE_CACHE[path]
    found = {}
    if not path.exists():
        DEFINITION_RE_CACHE[path] = found
        return found
    pattern = re.compile(r"^[A-Za-z_][\w \t\*]*?\b([A-Za-z_]\w*)\s*\([^;]*\)\s*$")
    for lineno, line in enumerate(strip_c_comments(
            path.read_text(encoding="utf-8", errors="replace")).splitlines(), 1):
        match = pattern.match(line.rstrip())
        if not match:
            continue
        name = match.group(1)
        if name in ("if", "while", "for", "switch", "return", "sizeof"):
            continue
        found.setdefault(name, lineno)
    DEFINITION_RE_CACHE[path] = found
    return found


def check_ownership():
    """Each board HAL function is defined in exactly one owner, and the
    retired shell is really gone.

    Path-based fragment checks cannot see this. If `PWMA_Init` were copied into
    `board_gpio.c` while `board_pwm.c` kept its copy, every fragment and
    uniform-write assertion below would still pass -- the duplicate would only
    surface as an LNK error on one target, or worse, as two copies that each
    look correct in review. And if `peripherals.c` were re-created as a
    'temporary' copy of the old file, the HAL would have two live definitions
    of every driver with nothing in the gates noticing.
    """
    texts = {}
    for path in BOARD_SOURCES:
        if not path.exists():
            fail("missing board source: %s -- a file that exists on disk is "
                 "not a file that gets compiled, and its functions would "
                 "silently stop being part of the hardware contract"
                 % path.relative_to(ROOT))
        texts[path] = strip_c_comments(
            path.read_text(encoding="utf-8", errors="replace"))

    definitions = {path: defined_functions(path) for path in BOARD_SOURCES}

    for path, expected in BOARD_OWNERSHIP.items():
        present = definitions[path]
        for name in expected:
            if name not in present:
                fail("%s does not define %s(); ownership moved without "
                     "updating the ownership table in this gate"
                     % (path.relative_to(ROOT), name))
        # Anything else this module defines must not be claimed by a sibling.
        for sibling, names in BOARD_OWNERSHIP.items():
            if sibling is path:
                continue
            for name in names:
                if name in present:
                    fail("%s and %s both define %s(); the board HAL has two "
                         "live definitions of one driver"
                         % (path.relative_to(ROOT),
                            sibling.relative_to(ROOT), name))

    for path in FORBIDDEN_SOURCES:
        if path.exists():
            fail("%s exists again: the register HAL is split across the six "
                 "board_* owners, and a second copy of any driver is a "
                 "duplicate symbol the linker resolves by accident"
                 % path.relative_to(ROOT))

    print("board HAL ownership: %d modules, %d functions, each defined in "
          "exactly one owner; %s absent"
          % (len(BOARD_OWNERSHIP),
             sum(len(v) for v in BOARD_OWNERSHIP.values()),
             ", ".join(p.name for p in FORBIDDEN_SOURCES)))
    for path in BOARD_SOURCES:
        print("    %-40s %2d function(s)"
              % (path.relative_to(ROOT), len(definitions[path])))
    return texts


# ------------------------------------------------------------------- profile

def load_profile_evaluator():
    """Import tools/verify-image-profile.py so this gate cannot drift from it.

    Its `resolve()` walks app/Inc/esc_image_profile.h the way the preprocessor
    does, so the values asserted below are what an image *compiles*, not what
    the header text happens to say: a commented-out `#define`, a value sitting
    in a branch that does not apply, or a later duplicate that re-opens a
    switch are all caught here because they are caught there. Same import
    pattern (and the same rationale) as tools/verify-esc-image.py.
    """
    if not PROFILE_CHECKER.is_file():
        fail("cannot load the profile evaluator: %s is missing"
             % PROFILE_CHECKER.relative_to(ROOT))
    spec = importlib.util.spec_from_file_location("verify_image_profile",
                                                  PROFILE_CHECKER)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def minimal_engine_enabled():
    """Return the effective production engine selector value."""
    module = load_profile_evaluator()
    source = module.read(module.PROFILE_H)
    lines = module.join_continuations(
        module.strip_c_comments(source).splitlines())
    defines, errors = module.resolve(
        "ESC_IMAGE_PROFILE_PRODUCTION", module.parse_constants(lines))
    if errors:
        fail("production profile trips its own guard at line %d: %s"
             % (errors[0][0], errors[0][1]))
    return defines.get(PRODUCTION_ENGINE_SWITCH) == "1"


def check_production_profile(module=None, text=None):
    """The factory profile must compile every diagnostic/write switch off.

    `text` replaces the on-disk esc_image_profile.h so the selftest can ask
    "what if this one `#define` were 1?" without editing the tree.
    """
    module = module or load_profile_evaluator()
    source = module.read(module.PROFILE_H) if text is None else text
    lines = module.join_continuations(
        module.strip_c_comments(source).splitlines())
    selector_line, selector = module.active_selector(lines)
    if selector != "ESC_IMAGE_PROFILE_PRODUCTION":
        fail("%s:%d: the checked-in selector is %s. This gate only describes the "
             "factory image, so it must be run on a tree that is actually on "
             "PRODUCTION. tools/build-profile.sh restores it on exit; if it was "
             "interrupted, restore it by hand before trusting any result here."
             % (PROFILE_H.name, selector_line, selector))

    consts = module.parse_constants(lines)
    defines, errors = module.resolve("ESC_IMAGE_PROFILE_PRODUCTION", consts,
                                     text=source)
    if errors:
        fail("%s: the production profile trips its own #error guard at line %d: "
             "%s" % (PROFILE_H.name, errors[0][0], errors[0][1]))
    if defines.get(PRODUCTION_ENGINE_SWITCH) != "1":
        fail("%s: production must compile %s=1, got %r"
             % (PROFILE_H.name, PRODUCTION_ENGINE_SWITCH,
                defines.get(PRODUCTION_ENGINE_SWITCH)))
    for name in PRODUCTION_SWITCHES_OFF:
        value = defines.get(name)
        if value is None:
            fail("%s: production does not define %s at all; it would silently "
                 "fall back to the `#ifndef` guard in targets.h"
                 % (PROFILE_H.name, name))
        if not re.fullmatch(r"\d+", value) or int(value) != 0:
            fail("%s: production compiles %s=%s. The factory image carries KISS "
                 "receive and the AM32 control loop and nothing else -- a "
                 "console, a runtime-config write path or the RAM diagnostics "
                 "here would turn it into a different firmware."
                 % (PROFILE_H.name, name, value))
    return {"selector": selector, "defines": defines}


def check_production_reply_is_noop(text=None):
    """Production reply code must not retain any UART transmit call."""
    source = (ESC_SERIAL_C.read_text(encoding="utf-8", errors="replace")
              if text is None else text)
    code = strip_c_comments(source)
    match = re.search(r"void\s+escSerialReply\s*\([^)]*\)\s*\{(.*?)\n\}",
                      code, re.S)
    if not match:
        fail("esc_serial.c: escSerialReply() definition is missing")
    body = match.group(1)
    production_else = re.search(r"#else\s*(.*?)#endif", body, re.S)
    if not production_else:
        fail("esc_serial.c: escSerialReply() must retain an explicit production #else")
    if re.search(r"\b(?:uartTxPush|uartTxKick|SBUF|TI|SCON)\b",
                 production_else.group(1)):
        fail("esc_serial.c: production escSerialReply() path touches UART TX")


def check_esc_serial_protocol(overrides=None):
    """Pin the six-slot, 11-byte FC-to-ESC wire contract.

    The protocol test exercises the behavior, while this source gate prevents
    a superficially passing test from drifting away from the firmware parser:
    the length, slot indexing, shared-byte validation, counter byte, XOR byte,
    and CRC span are all load-bearing offsets.
    """
    overrides = overrides or {}

    def text(path):
        return overrides.get(path, read_text(path))

    header = text(ESC_SERIAL_H)
    serial = text(ESC_SERIAL_C)
    host = text(ESC_PROTOCOL_PY)

    if not re.search(r"^\s*#define\s+ESC_SERIAL_THROTTLE_LEN\s+11U\s*$",
                     strip_c_comments(header), re.M):
        fail("esc_serial.h: ESC_SERIAL_THROTTLE_LEN must be exactly 11U")
    if not re.search(r"#if\s+ESC_NODE_ADDRESS\s*<\s*1\s*\|\|\s*"
                     r"ESC_NODE_ADDRESS\s*>\s*6",
                     strip_c_comments(text(TARGETS_H))):
        fail("targets.h: ESC_NODE_ADDRESS must be constrained to 1..6")

    code = strip_c_comments(serial)
    required = (
        ("shared throttle fixed at zero",
         r"throttle_frame\[7\]\s*!=\s*0U"),
        ("XOR at bytes 7/8 and byte 9",
         r"throttle_frame\[9\]\s*!=\s*\(uint8_t\)\(throttle_frame\[7\]\^throttle_frame\[8\]\)"),
        ("CRC over bytes 0..9",
         r"get_crc8\(throttle_frame,\s*10U\)\s*!=\s*throttle_frame\[10\]"),
        ("counter at byte 8", r"counterIsForward\(throttle_frame\[8\]\)"),
        ("slot throttle input",
         r"throttle_frame\[ESC_NODE_ADDRESS-1U\]\*1000UL"),
        ("slot eRPM output", r"e_rpm\s*=\s*throttle_frame\[ESC_NODE_ADDRESS-1U\]"),
        ("counter commit at byte 8", r"last_counter\s*=\s*throttle_frame\[8\]"),
    )
    for label, pattern in required:
        if not re.search(pattern, code):
            fail("esc_serial.c: missing six-slot protocol assertion %s" % label)
    if re.search(r"signalSetInput\s*\(\s*\(uint16_t\)\(1000UL\+\s*"
                 r"\(\(uint32_t\)throttle_frame\[5\]", code):
        fail("esc_serial.c: signalSetInput() must not use shared byte 5")
    if "throttle_frame[ESC_NODE_ADDRESS]" in code:
        fail("esc_serial.c: node throttle must use ESC_NODE_ADDRESS-1U")

    host_code = host
    if not re.search(r"if len\(slots\) != 6:", host_code):
        fail("verify-esc-protocol.py: encoder must require six slots")
    if not re.search(r"throttle\s*=\s*0", host_code):
        fail("verify-esc-protocol.py: shared throttle field must be fixed at zero")
    if not re.search(r"frame\[7\]\s*!=\s*0", host_code):
        fail("verify-esc-protocol.py: decoder must reject non-zero shared throttle")
    if not re.search(r"len\(frame\) != 11", host_code):
        fail("verify-esc-protocol.py: decoder must require 11-byte frames")
    if not re.search(r"frame\[9\].*frame\[7\].*frame\[8\]", host_code, re.S):
        fail("verify-esc-protocol.py: decoder must validate XOR at offsets 7..9")
    if not re.search(r"crc8\(frame\[:10\]\).*frame\[10\]", host_code):
        fail("verify-esc-protocol.py: decoder must validate CRC over bytes 0..9")
    if not re.search(r"frame\[self\.node\]", host_code):
        fail("verify-esc-protocol.py: decoder must select slot node-1")
    return True


def sub_once(pattern, replacement, text):
    """A mutation that must actually match, so a stale selftest is loud."""
    mutated, count = re.subn(pattern, replacement, text, count=1,
                             flags=re.MULTILINE)
    if count != 1:
        raise AssertionError("selftest: pattern %r did not match once (%d)"
                             % (pattern, count))
    return mutated


def flip_production_define(text, name, value):
    """Set `#define <name>` to `value` inside the PRODUCTION profile block only.

    Scoped to the block on purpose: the same switch is defined in most other
    profile blocks with the same value, so an unscoped substitution would hit
    whichever came first and prove nothing about the factory profile.
    """
    pattern = r"^#\s*define\s+%s\s+(\S+)" % re.escape(name)
    start = re.search(r"^#if\s+ESC_IMAGE_PROFILE\s*==\s*"
                      r"ESC_IMAGE_PROFILE_PRODUCTION\s*$", text, re.M)
    if not start:
        raise AssertionError("selftest: no PRODUCTION block in the profile "
                             "header")
    head, tail = text[:start.end()], text[start.end():]
    stop = re.search(r"^#(elif|else|endif)\b", tail, re.M)
    block = tail[:stop.start()] if stop else tail
    return head + sub_once(pattern, "#define %s %s" % (name, value), block) \
        + (tail[stop.start():] if stop else "")


PROFILE_MUTATIONS = tuple(
    ("production switch flipped on: %s" % name,
     lambda text, _name=name: flip_production_define(text, _name, "1"))
    for name in PRODUCTION_SWITCHES_OFF
) + (
    # The console may not come back by way of the selector either.
    ("checked-in selector moved off PRODUCTION",
     lambda text: sub_once(
         r"^(#define ESC_IMAGE_PROFILE\s+)ESC_IMAGE_PROFILE_PRODUCTION\s*$",
         r"\1ESC_IMAGE_PROFILE_SERVICE", text)),
) + tuple(
    ("production reserved switch flipped on: %s" % name,
     lambda text, _name=name: flip_production_define(text, _name, "1"))
    for name in PRODUCTION_SWITCHES_OFF
    if name not in (
        "ESC_POWER_STAGE_ENABLE", "ESC_MOTOR_TEST_ENABLE",
        "ESC_RUNTIME_CONFIG_ENABLE", "ESC_RESET_DIAG_ENABLE",
        "ESC_BOOT_TRACE", "ESC_SERIAL_TELEMETRY_ENABLE",
        "ESC_BRINGUP_LED", "ESC_DEBUG_UART_ENABLE",
    )
)


def selftest():
    """Prove the production gate is live, not just present.

    Each mutation flips one production `#define` to 1 (and one moves the
    selector off PRODUCTION). Every one must be rejected, otherwise this gate
    has quietly become a no-op and the factory image could ship with a console
    or a diagnostics RAM record and nothing would say so.
    """
    module = load_profile_evaluator()
    source = module.read(module.PROFILE_H)
    try:
        check_production_profile(module, text=source)
    except AssertionError as exc:
        raise AssertionError("selftest: the real tree must pass, got: %s" % exc)
    for label, mutate in PROFILE_MUTATIONS:
        try:
            check_production_profile(module, text=mutate(source))
        except AssertionError:
            print("    rejected: %s" % label)
            continue
        raise AssertionError("selftest: mutation %r was accepted" % label)
    check_production_reply_is_noop()
    print("profile selftest ok: %d mutations, all rejected"
          % len(PROFILE_MUTATIONS))

    def expect_protocol_reject(label, path, replacement):
        source = read_text(path)
        mutated, count = re.subn(*replacement, source, count=1)
        if count != 1:
            fail("selftest fixture drift for %s" % label)
        try:
            check_esc_serial_protocol({path: mutated})
        except AssertionError:
            print("    rejected: %s" % label)
            return
        fail("selftest: protocol mutation accepted: %s" % label)

    if not minimal_engine_enabled():
        expect_protocol_reject(
            "restored 9-byte firmware frame length", ESC_SERIAL_H,
            (r"#define ESC_SERIAL_THROTTLE_LEN 11U",
             "#define ESC_SERIAL_THROTTLE_LEN 9U"))
        expect_protocol_reject(
            "restored 1..2 node address guard", TARGETS_H,
            (r"#if ESC_NODE_ADDRESS < 1 \|\| ESC_NODE_ADDRESS > 6",
             "#if ESC_NODE_ADDRESS != 1 && ESC_NODE_ADDRESS != 2"))
        expect_protocol_reject(
            "restored shared throttle input", ESC_SERIAL_C,
            (r"\(\(uint32_t\)throttle_frame\[ESC_NODE_ADDRESS-1U\]\*1000UL\)/255UL",
             "((uint32_t)throttle_frame[5]*1000UL)/255UL"))
        expect_protocol_reject(
            "accepted non-zero shared throttle", ESC_SERIAL_C,
            (r"throttle_frame\[7\]!=0U", "throttle_frame[7]==0U"))
        expect_protocol_reject(
            "restored old XOR offsets", ESC_SERIAL_C,
            (r"throttle_frame\[9\]\s*!=\s*\(uint8_t\)\(throttle_frame\[7\]\^throttle_frame\[8\]\)",
             "throttle_frame[7]!=(uint8_t)(throttle_frame[5]^throttle_frame[6])"))
        expect_protocol_reject(
            "restored old CRC offsets", ESC_SERIAL_C,
            (r"get_crc8\(throttle_frame,10U\)!=throttle_frame\[10\]",
             "get_crc8(throttle_frame,8U)!=throttle_frame[8]"))
        expect_protocol_reject(
            "restored old node slot index", ESC_SERIAL_C,
            (r"throttle_frame\[ESC_NODE_ADDRESS-1U\]",
             "throttle_frame[ESC_NODE_ADDRESS]"))

    def expect_runtime_contract_reject(label, path, replacement):
        source = read_text(path)
        mutated, count = re.subn(*replacement, source, count=1)
        if count != 1:
            fail("selftest fixture drift for %s" % label)
        try:
            check_cmp_power_runtime_contract({path: mutated})
        except AssertionError:
            print("    rejected: %s" % label)
            return
        fail("selftest: runtime contract mutation accepted: %s" % label)

    expect_runtime_contract_reject(
        "CMP filtered early return without re-arm", MAIN_C,
        (r"enableCompInterrupts\(\);\s*return;", "return;"))
    expect_runtime_contract_reject(
        "CMP rising edge mapped to wrong CMPCR1 edge", COMMUTATE_H,
        (r"NIE = \(rising \? 1 : 0\)", "NIE = (rising ? 0 : 1)"))
    expect_runtime_contract_reject(
        "runtime enable state set before driver enable succeeds", BOARD_PROTECTION_C,
        (r"if \(!driverEnable\(\)\) \{", "power_stage_enable = 1;\n    if (!driverEnable()) {"))
    expect_runtime_contract_reject(
        "startMotor no longer closes gate on enable failure", MAIN_C,
        (r"if \(!escSetPowerStageEnable\(1\) \|\| !escPowerStageEnabled\(\)\) \{",
         "if (0) {"))
    expect_runtime_contract_reject(
        "live nFAULT check removed from runtime enable setter", BOARD_PROTECTION_C,
        (r"if \(driverFaultPresent\(\)\) \{\n        power_stage_enable = 0;",
         "if (0) {\n        power_stage_enable = 0;"))
    expect_runtime_contract_reject(
        "runtime nFAULT check removed from 20kHz path", MAIN_C,
        (r"if\(driverFaultPresent\(\) && running\)", "if(0)"))
    expect_runtime_contract_reject(
        "nFAULT latch reintroduced in protection layer", BOARD_PROTECTION_C,
        (r"return \(uint8_t\)\(DRIVER_FAULT_PIN == DRIVER_FAULT_ACTIVE\);",
         "driver_fault_latched = 1; return (uint8_t)(DRIVER_FAULT_PIN == DRIVER_FAULT_ACTIVE);"))
    expect_runtime_contract_reject(
        "nFAULT halt reintroduced in 20kHz path", MAIN_C,
        (r"inputSet=0;\n        SET_DUTY_CYCLE_ALL\(0\);\s*signalLockout\(\);",
         "inputSet=0;\n        SET_DUTY_CYCLE_ALL(0); signalLockout(); escDriverFaultHalt();"))
    expect_runtime_contract_reject(
        "runtime nFAULT branch no longer clears PWM", MAIN_C,
        (r"inputSet=0;\n        SET_DUTY_CYCLE_ALL\(0\);\s*signalLockout\(\);",
         "inputSet=0;\n        signalLockout();"))
    expect_runtime_contract_reject(
        "faulted signal input no longer rejected", SIGNAL_C,
        (r"if\(driverFaultPresent\(\)\) return;", "if(0) return;"))
    expect_runtime_contract_reject(
        "signal lockout no longer clears stored input", SIGNAL_C,
        (r"newinput=0;", "newinput=newinput;"))

    def expect_window_reject(label, path, replacement):
        source = read_text(path)
        mutated, count = re.subn(*replacement, source, count=1)
        if count != 1:
            fail("selftest fixture drift for %s" % label)
        try:
            check_startup_beep_window({path: mutated})
        except AssertionError:
            print("    rejected: %s" % label)
            return
        fail("selftest: beep-window mutation accepted: %s" % label)

    expect_window_reject(
        "boot beeps with the stage closed", MAIN_C,
        (r"playStartupTuneWithPowerStageWindow\(\);", "playStartupTune();"))
    expect_window_reject(
        "window leaves the stage enabled", SOUNDS_C,
        (r"    \(void\)startupTuneKeepEnable\(\);\n    allOff\(\);\n    escSetPowerStageEnable\(0\);",
         "    (void)startupTuneKeepEnable();\n    allOff();"))
    expect_window_reject(
        "window starts the motor", SOUNDS_C,
        (r"    \(void\)startupTuneKeepEnable\(\);",
         "    (void)startupTuneKeepEnable();\n    startMotor();"))
    expect_window_reject(
        "mid-beep allOff kills ENABLE", SOUNDS_C,
        (r"    \(void\)startupTuneKeepEnable\(\);",
         "    (void)startupTuneKeepEnable();\n    allOff();"))
    expect_window_reject(
        "silence helper touches ENABLE", SOUNDS_C,
        (r"    PWMA->EGR = 0x20;\n\}",
         "    PWMA->EGR = 0x20;\n    escSetPowerStageEnable(0);\n}"))
    expect_window_reject(
        "silence helper called outside window tune", SOUNDS_C,
        (r"static bit startupToneKeepEnable\(uint16_t prescale, uint8_t phase\)",
         "static void buzzerHook(void){ beepSilenceKeepEnable(); }\nstatic bit startupToneKeepEnable(uint16_t prescale, uint8_t phase)"))
    expect_window_reject(
        "window tune not irq-bracketed", SOUNDS_C,
        (r"\n    __disable_irq\(\);\n    delayMillis\(2U\);",
         "\n    delayMillis(2U);"))
    expect_window_reject(
        "window compiled into service", SOUNDS_C,
        (r"#if !ESC_DEBUG_UART_ENABLE", "#if 1"))

    def expect_commutation_reject(label, path, replacement):
        source = read_text(path)
        mutated, count = re.subn(*replacement, source, count=1)
        if count != 1:
            fail("selftest fixture drift for %s" % label)
        try:
            check_commutation_gating({path: mutated})
        except AssertionError:
            print("    rejected: %s" % label)
            return
        fail("selftest: commutation-gating mutation accepted: %s" % label)

    expect_commutation_reject(
        "polling gate inverted", MAIN_C,
        (r"if\(old_routine && running\)", "if(!old_routine && running)"))
    expect_commutation_reject(
        "step wrap forces polling", MAIN_C,
        (r"if\(step>6U\) \{ step=1; \}", "if(step>6U) { step=1; old_routine=1; }"))
    expect_commutation_reject(
        "low-speed return to polling removed", MAIN_C,
        (r"    if\(commutation_interval>\(uint32_t\)polling_mode_changeover\+500UL\) old_routine=1;\n", ""))

    def expect_beep_reject(label, path, replacement):
        source = read_text(path)
        mutated, count = re.subn(*replacement, source, count=1)
        if count != 1:
            fail("selftest fixture drift for %s" % label)
        try:
            check_arming_beep_deferral({path: mutated})
        except AssertionError:
            print("    rejected: %s" % label)
            return
        fail("selftest: beep-deferral mutation accepted: %s" % label)

    expect_beep_reject(
        "arming chime executed in the 20kHz ISR", MAIN_C,
        (r"                    input_tune_pending=cell_count;",
         "                    input_tune_pending=cell_count;\n                    playInputTune();"))
    expect_beep_reject(
        "main loop no longer consumes the pending chime", MAIN_C,
        (r"        pending_tunes=input_tune_pending;\n        input_tune_pending=0;",
         "        pending_tunes=input_tune_pending;"))

    def expect_motor_start_reject(label, path, replacement):
        source = read_text(path)
        mutated, count = re.subn(*replacement, source, count=1)
        if count != 1:
            fail("selftest fixture drift for %s" % label)
        try:
            check_motor_start_wake_deferral({path: mutated})
        except AssertionError:
            print("    rejected: %s" % label)
            return
        fail("selftest: motor-start mutation accepted: %s" % label)

    expect_motor_start_reject(
        "startMotor commutates before wake delay", MAIN_C,
        (r"if\(!running\) \{\n        if \(!escSetPowerStageEnable\(1\) \|\| !escPowerStageEnabled\(\)\) \{",
         "if(!running) {\n        commutate();\n        if (!escSetPowerStageEnable(1) || !escPowerStageEnabled()) {"))
    expect_motor_start_reject(
        "motorStartTick no longer waits", MAIN_C,
        (r"if\(motor_start_wait_ticks!=0U\)", "if(0)"))
    expect_motor_start_reject(
        "pending start no longer serviced by TMR4", MAIN_C,
        (r"motorStartTick\(\);", ""))


# --------------------------------------------------------------------- source

def check_source():
    targets = read_text(TARGETS_H)
    phaseouts = read_text(PHASEOUTS_C)
    uart = read_text(UART_C)
    eeprom = read_text(EEPROM_C)

    # Ownership first: every board_* source must exist, own exactly its own
    # functions, and the retired peripherals.c must be gone. Run before the
    # fragment checks so a missing module reports as a missing module rather
    # than as six unrelated "missing fragment" failures.
    board_texts = check_ownership()

    by_name = {"targets.h": targets, "eeprom.c": eeprom,
               "phaseouts.c": phaseouts, "uart.c": uart,
               "commutate.h": read_text(COMMUTATE_H),
               "main.c": read_text(MAIN_C)}
    for path, text in board_texts.items():
        by_name[path.name] = text

    for path in (TARGETS_H, PHASEOUTS_C, UART_C, EEPROM_C):
        if not path.exists():
            fail("missing source: %s" % path.relative_to(ROOT))

    hits = {}
    for label, path, fragment in REQUIRED_FRAGMENTS:
        hits[label] = require_code_fragment(by_name[path.name], path, fragment,
                                            label)

    uniform = {}
    for path, label, assignment, value, meaning in UNIFORM_WRITES:
        uniform[label] = require_uniform_write(by_name[path.name], path,
                                               assignment, value, meaning)

    forbidden = {}
    for path, label, assignment, value, why in FORBIDDEN_WRITES:
        forbidden[label] = require_forbidden_write(by_name[path.name], path,
                                                   assignment, value, why)

    # Cross-module sweep: the UG/COMG split is a property of the *whole* board
    # HAL, not of one file. If a COMG were added to any of the other five
    # owners, the per-file uniform checks above would not see it (they only
    # constrain the files that already write EGR), so every board source is
    # swept here.
    com_event = r"PWMA->EGR\s*=\s*(0x[0-9A-Fa-f]+)"
    leaks = []
    for path in BOARD_SOURCES:
        text = board_texts[path]
        for found in re.findall(com_event, text):
            if found.lower() != "0x20":
                continue
            leaks.append(path.name)
    if leaks:
        fail("COMG (EGR = 0x20) found outside phaseouts.c, in %s -- only the "
             "commutation path may issue a COM event"
             % ", ".join(sorted(set(leaks))))

    for path, name, value in REQUIRED_DEFINES:
        require_define(targets, path, name, value)

    profile_module = load_profile_evaluator()
    production = profile_module.resolve(
        "ESC_IMAGE_PROFILE_PRODUCTION",
        profile_module.parse_constants(profile_module.join_continuations(
            profile_module.strip_c_comments(
                profile_module.read(profile_module.PROFILE_H)).splitlines())))
    minimal_engine = production[0].get(PRODUCTION_ENGINE_SWITCH) == "1"

    if not minimal_engine:
        check_cmp_power_runtime_contract()
        check_esc_serial_protocol()
        check_startup_beep_window()
        check_commutation_gating()
        check_arming_beep_deferral()
        check_motor_start_wake_deferral()

    # Factory image profile. A non-zero bench/diagnostic switch silently turns
    # the "production" image into a different firmware; that must be a
    # deliberate, reviewed act, never a leftover. Checked on the effective
    # profile value -- see PRODUCTION_SWITCHES_OFF for why the raw fallback
    # text in targets.h is not an acceptable signal source.
    profile = check_production_profile()

    # Telemetry is the only remaining unsolicited transmitter. Both nodes share
    # one diode-OR'd wire, so a non-zero interval means two overlapping frames.
    # The table documents each entry as `/* <index> */ <value>, /* <name> ... */`,
    # so locate the entry by name and read the value that precedes it.
    values = re.findall(r"0x[0-9A-Fa-f]+", eeprom.split("default_settings[192]", 1)[-1])
    if len(values) != 192:
        fail("eeprom.c: default_settings must contain exactly 192 explicit values, found %d" % len(values))
    if len(values) >= 32 and int(values[31], 16) != 0:
        fail("eeprom.c: telemetry_on_interval defaults to %s, must be 0 "
             "(both nodes share one diode-OR'd bus)" % values[31])
    telemetry_index = 31

    print("source contract: %d hardware fragments, %d uniform writes, "
          "%d forbidden-write checks, %d production switches off, "
          "telemetry_on_interval[index %d] = 0"
          % (len(REQUIRED_FRAGMENTS), len(UNIFORM_WRITES), len(forbidden),
             len(PRODUCTION_SWITCHES_OFF), telemetry_index))
    for label, path, _fragment in REQUIRED_FRAGMENTS:
        print("    %-24s %s:%d" % (label, path.name, hits[label]))
    for path, label, assignment, value, meaning in UNIFORM_WRITES:
        print("    %-24s %s: %d write(s), all == %s"
              % (label, path.name, uniform[label], value))
    for label in forbidden:
        print("    %-24s %s" % (label, "clean"))
    print("    %-24s %s -> %d switch(s) all 0 (resolved from %s)"
          % ("production profile", profile["selector"],
             len(PRODUCTION_SWITCHES_OFF), PROFILE_H.name))
    return {"telemetry_index": telemetry_index}


# -------------------------------------------------------------------- project

def check_project():
    if not UVPROJ.exists():
        fail("missing project: app/AM32_AI8051U.uvproj")
    # Parse as XML rather than slicing on "</Target>": <TargetOption> contains a
    # nested, 10-space-indented <Target> (uVision's target selector), and a
    # substring match on it writes the project file.
    root = ET.parse(str(UVPROJ)).getroot()
    targets = root.find("Targets")
    if targets is None:
        fail("uvproj: no <Targets> element")
    blocks = targets.findall("Target")
    names = [t.findtext("TargetName") for t in blocks]
    if names != list(IMAGES):
        fail("uvproj: target blocks are %r, expected %r"
             % (names, list(IMAGES)))

    for block in blocks:
        name = block.findtext("TargetName")
        where = "uvproj target %s" % name

        def field(tag, node=block):
            """Text of a single, explicitly-pathed uVision element.

            Paths matter: the same tag name appears under Target251Misc, C251,
            Ax51 and Lx51, and a bare .// walk plus "contains" would happily
            satisfy the assertion from the wrong (e.g. linker) element.
            """
            hits = node.findall(".//" + tag)
            if len(hits) != 1:
                fail("%s: expected exactly one <%s>, found %d"
                     % (where, tag, len(hits)))
            return hits[0].text

        if field("Target251Misc/MemoryModel") != "3":
            fail("%s: MemoryModel must be 3, got %r (4 pulls in C2SXS.LIB and "
                 "fails with ?C_C51STARTUP)"
                 % (where, field("Target251Misc/MemoryModel")))
        if field("C251/Optim") != "7":
            fail("%s: Optim must be 7, got %r (the 20 kHz loop lives or dies "
                 "on it)" % (where, field("C251/Optim")))
        if field("Lx51/ReserveString") != "0xFF0003-0xFF1003":
            fail("%s: ReserveString must be 0xFF0003-0xFF1003, got %r"
                 % (where, field("Lx51/ReserveString")))
        c251_misc = (field("C251/VariousControls/MiscControls") or "").strip()
        if c251_misc != "INTVECTOR(0x0000)":
            fail("%s: C251 MiscControls must be exactly 'INTVECTOR(0x0000)', "
                 "got %r" % (where, c251_misc))
        # No stray assembler/linker option slots: a second MiscControls is how
        # a flag quietly reappears in one tool but not the other.
        for tag in ("Ax51/VariousControls/MiscControls",
                    "Lx51/MiscControls"):
            value = (field(tag) or "").strip()
            if value:
                fail("%s: %s must be empty, got %r" % (where, tag, value))
        # The Seekfree template ships a stale 35 MHz here. Every compile-time
        # constant (PWM ARR, commutation prescaler, delay factors, baud rate)
        # is derived from CPU_FREQUENCY_MHZ, so a wrong CLOCK mis-times the
        # three-phase bridge.
        cpu = field("TargetCommonOption/Cpu") or ""
        if "CLOCK(48000000)" not in cpu:
            fail("%s: Cpu must declare CLOCK(48000000), got %r" % (where, cpu))
        # Node addressing rides on the IncludePath head, because C251 rejects
        # -D on the command line. If this drifts, both nodes report node 1.
        include = field("C251/VariousControls/IncludePath") or ""
        head = include.split(";")[0]
        suffix = "" if name == "AM32" else name.rsplit("_", 1)[1]
        expected_head = ".\\target\\" + ("A" if not suffix else suffix)
        if head != expected_head:
            fail("%s: IncludePath head must be %r, got %r"
                 % (where, expected_head, head))
        out = field("TargetCommonOption/OutputName")
        expected_output = {
            "AM32": "AM32_AI8051U",
            "AM32_B": "AM32_AI8051U_b",
            "AM32_C": "AM32_AI8051U_c",
            "AM32_D": "AM32_AI8051U_d",
            "AM32_E": "AM32_AI8051U_e",
            "AM32_F": "AM32_AI8051U_f",
        }[name]
        if out != expected_output:
            fail("%s: unexpected OutputName %r (flashing the wrong image puts "
                 "two motors on one throttle)" % (where, out))

        # Every board HAL source must be registered in BOTH groups. A file on
        # disk is not a file that gets compiled: an unregistered module fails
        # to link, but the error names an undefined symbol rather than the
        # project file, and only on whichever node was missed -- so the two
        # images would silently stop being the same firmware.
        entries = [(f.findtext("FileName"), f.findtext("FileType"),
                    f.findtext("FilePath")) for f in block.iter("File")]
        registered = {e[0]: e for e in entries}
        for module in BOARD_SOURCES:
            name = module.name
            if name not in registered:
                fail("%s: %s is not registered in the Mcu8051u group -- a file "
                     "that exists on disk is not a file that gets compiled"
                     % (where, name))
            _fn, file_type, path = registered[name]
            if file_type != "1":
                fail("%s: %s has FileType=%r, must be 1 (C source)"
                     % (where, name, file_type))
            expected = ".\\Mcu\\8051u\\Src\\%s" % name
            if path != expected:
                fail("%s: %s FilePath is %r, expected %r"
                     % (where, name, path, expected))
        for name, entry in registered.items():
            if name.startswith("board_") and name not in {
                    m.name for m in BOARD_SOURCES}:
                fail("%s: %s is registered but is not in the ownership table "
                     "-- the gate would not check anything it contains"
                     % (where, name))

    # Targets must never collapse into the same output file.
    outputs = [b.findtext(".//OutputName") for b in blocks]
    if len(set(outputs)) != len(outputs):
        fail("uvproj: both targets write the same OutputName %r" % outputs)
    print("project contract: %s -> %s (MemoryModel=3, Optim=7, "
          "INTVECTOR(0x0000), ReserveString, CLOCK(48000000))"
          % (", ".join(names), ", ".join(outputs)))
    return dict(zip(names, outputs))


# ---------------------------------------------------------------------- image

def parse_map_vectors(text):
    """Map the ?PR?IV?<n> CODE segments to their start addresses.

    Only the memory-map table rows are read: they are the ones anchored by
    'FFFFFFH ... <n> bytes'. The L30 warning blocks repeat the same segment
    names as 'SEG:  ?PR?IV?<n>' / 'FROM:' rows, which would double-count.
    """
    vectors = {}
    row = re.compile(
        r"^([0-9A-F]{6})H\s+([0-9A-F]{6})H\s+([0-9A-F]{6})H\s+\S+\s+\S+\s+"
        r"CODE\s+\?PR\?IV\?(\d+)\s*$")
    for line in text.splitlines():
        match = row.match(line.strip())
        if not match:
            continue
        start, end, size, number = (int(match.group(1), 16),
                                    int(match.group(2), 16),
                                    int(match.group(3), 16),
                                    int(match.group(4)))
        if number in vectors:
            fail("map: vector %d listed more than once" % number)
        vectors[number] = (start, end, size)
    return vectors


def parse_hex(path):
    """Return {offset: byte} for a 0x0000-relative Intel HEX image."""
    mem = {}
    for line in read_text(path).splitlines():
        line = line.strip()
        if not line.startswith(":"):
            continue
        try:
            raw = bytes.fromhex(line[1:])
        except ValueError:
            fail("%s: malformed HEX record" % path.relative_to(ROOT))
        count, offset, kind = raw[0], (raw[1] << 8) | raw[2], raw[3]
        if len(raw) != count + 5:
            fail("%s: HEX record length mismatch" % path.relative_to(ROOT))
        if kind == 0x01:      # EOF -- the only non-data record this image uses
            continue
        if kind != 0x00:
            # Accepted record types are exactly 0x00 (data) and 0x01 (EOF).
            # flash-app.sh silently skips every other type, which would let a
            # stray extended-address record (0x02/0x04) shift the whole image
            # without anybody noticing, and a start-address record (0x03/0x05)
            # would be equally meaningless here: there is no bootloader, BSL
            # adds the 0x%06X base to everything.
            fail("%s: HEX record type 0x%02X (record address 0x%04X): the image "
                 "must be 0x0000-relative, BSL adds the 0x%06X base"
                 % (path.relative_to(ROOT), kind, offset, VECTOR_BASE))
        for i, value in enumerate(raw[4:4 + count]):
            mem[offset + i] = value
    if not mem:
        fail("%s: no data records" % path.relative_to(ROOT))
    return mem


def check_image(target, map_path, hex_path):
    map_text = read_text(map_path)
    vectors = parse_map_vectors(map_text)

    if sorted(vectors) != sorted(EXPECTED_VECTORS):
        fail("%s: ISR vector set is %r, expected %r"
             % (map_path.name, sorted(vectors), sorted(EXPECTED_VECTORS)))
    for number, expected in sorted(EXPECTED_VECTORS.items()):
        start, end, size = vectors[number]
        formula = (VECTOR_BASE + VECTOR_STRIDE * number + VECTOR_ENTRY_OFFSET)
        if formula != expected:
            fail("table bug: vector %d expected 0x%06X, formula gives 0x%06X"
                 % (number, expected, formula))
        if start != expected:
            fail("%s: vector %d at 0x%06X, expected 0x%06X"
                 % (map_path.name, number, start, expected))
        # The linker reserves an 8-byte slot per vector; LJMP occupies 3.
        if size != 3 or end != start + 2:
            fail("%s: vector %d is %d bytes (0x%06X-0x%06X), expected a 3-byte "
                 "LJMP in an 8-byte slot" % (map_path.name, number, size, start,
                                             end))
        if start + VECTOR_STRIDE > VECTOR_BASE + PROGRAM_REGION_BYTES:
            fail("%s: the 8-byte slot for vector %d does not fit in the program "
                 "region" % (map_path.name, number))

    errors = re.search(r"RUN COMPLETE\.\s+(\d+) WARNING\(S\),\s+(\d+) ERROR\(S\)",
                       map_text)
    if not errors:
        fail("%s: no 'RUN COMPLETE' summary line (linker output is truncated?)"
             % map_path.name)
    if errors.group(2) != "0":
        fail("%s: linker reports %s error(s)" % (map_path.name, errors.group(2)))
    warnings = int(errors.group(1))

    size = re.search(r"^Program Size:.*$", map_text, re.M)
    if not size:
        fail("%s: no 'Program Size' line" % map_path.name)
    program_size = size.group(0).strip()

    # Final CODE address and the code-class byte total (must equal the code=
    # field of Program Size) -- the comparison point for later image work.
    code_end = 0
    code_bytes = 0
    code_start = None
    row = re.compile(
        r"^([0-9A-F]{6})H\s+([0-9A-F]{6})H\s+([0-9A-F]{6})H\s+\S+\s+\S+\s+CODE\b")
    for line in map_text.splitlines():
        match = row.match(line.strip())
        if not match:
            continue
        start, end, count = (int(match.group(1), 16), int(match.group(2), 16),
                             int(match.group(3), 16))
        if start < VECTOR_BASE:
            continue
        code_start = start if code_start is None else min(code_start, start)
        code_end = max(code_end, end)
        code_bytes += count
    if code_start != VECTOR_BASE:
        fail("%s: first CODE segment is at 0x%06X, not the program base 0x%06X "
             "(the reset vector must sit at 0xFF0000)"
             % (map_path.name, code_start if code_start is not None else 0,
                VECTOR_BASE))
    code_field = re.search(r"code=(\d+)", program_size)
    if not code_field or int(code_field.group(1)) != code_bytes:
        fail("%s: CODE segments total %d bytes but Program Size reports "
             "code=%s" % (map_path.name, code_bytes,
                          code_field.group(1) if code_field else "?"))
    if code_end >= VECTOR_BASE + PROGRAM_REGION_BYTES:
        fail("%s: final CODE address 0x%06X leaves no room in the 34 KB "
             "program region" % (map_path.name, code_end))

    # HEX cross-check: the only 8-byte vector slots holding an LJMP must be the
    # five declared ISRs, and every expected slot must hold one.
    mem = parse_hex(hex_path)
    low, high = min(mem), max(mem)
    if low != 0:
        fail("%s: image starts at 0x%04X, not 0x0000 (bootloader-era layout?)"
             % (hex_path.name, low))
    if high >= PROGRAM_REGION_BYTES:
        fail("%s: image reaches 0x%04X, past the 34 KB program region "
             "(0x0000-0x%04X)" % (hex_path.name, high,
                                  PROGRAM_REGION_BYTES - 1))
    if mem.get(0) != 0x02:
        fail("%s: the reset vector at 0x0000 is 0x%02X, not an LJMP opcode "
             "(0x02) - nothing would ever leave the reset state"
             % (hex_path.name, mem.get(0, 0xFF)))
    found = set()
    for number in range(32):
        entry = VECTOR_ENTRY_OFFSET + VECTOR_STRIDE * number
        if mem.get(entry) == 0x02:
            found.add(number)
    if found != set(EXPECTED_VECTORS):
        fail("%s: slots carrying an LJMP are %r, expected %r"
             % (hex_path.name, sorted(found), sorted(EXPECTED_VECTORS)))
    for number, expected in sorted(EXPECTED_VECTORS.items()):
        entry = expected - VECTOR_BASE
        if mem.get(entry) != 0x02:
            fail("%s: vector %d slot at 0x%04X does not start with LJMP (0x%02X)"
                 % (hex_path.name, number, entry, mem.get(entry, 0xFF)))
        # Slot tail must stay erased: the linker reserves 8 bytes per vector but
        # LJMP is only 3, and the L30 overlap warnings are exactly those holes.
        slot_start = entry - VECTOR_ENTRY_OFFSET
        ljmp_end = VECTOR_ENTRY_OFFSET + 3  # 0x02 + 16-bit target
        tail = [mem.get(slot_start + k, 0xFF)
                for k in range(ljmp_end, VECTOR_STRIDE)]
        if any(value != 0xFF for value in tail):
            fail("%s: vector %d slot tail is not erased: %r"
                 % (hex_path.name, number, tail))

    used = high + 1
    print("%-7s %s" % (target, program_size))
    print("        vectors %s"
          % " ".join("v%d=%06X" % (n, a) for n, a in sorted(EXPECTED_VECTORS.items())))
    print("        code_end=%06X  code_bytes=%d  warnings=%d  "
          "image=%d bytes  program_region=%d bytes (%.0f%% used, %d free)"
          % (code_end, code_bytes, warnings, used, PROGRAM_REGION_BYTES,
             100.0 * used / PROGRAM_REGION_BYTES, PROGRAM_REGION_BYTES - used))
    return {"target": target, "program_size": program_size,
            "code_end": "%06X" % code_end, "code_bytes": code_bytes,
            "warnings": warnings, "image_bytes": used}


# ------------------------------------------------------------------ build log

def check_build_log(path, target=None):
    text = read_text(path)
    if "0 Error(s)" not in text:
        fail("%s: build log has no '0 Error(s)'" % path)
    match = re.search(r'"\.\\Objects\\([^"]+)"\s*-\s*0 Error\(s\),'
                      r'\s*(\d+) Warning\(s\)', text)
    if not match:
        fail("%s: cannot parse the target summary line" % path)
    built = match.group(1)
    if target is not None:
        expected = {
            "AM32": "AM32_AI8051U",
            "AM32_B": "AM32_AI8051U_b",
            "AM32_C": "AM32_AI8051U_c",
            "AM32_D": "AM32_AI8051U_d",
            "AM32_E": "AM32_AI8051U_e",
            "AM32_F": "AM32_AI8051U_f",
        }[target]
        if built != expected:
            fail("%s: labelled as target %s but the log builds %s - gating the "
                 "wrong image" % (path, target, built))
    # Compile-time (C###) warnings must be zero. The L16/L30 linker warnings
    # are expected and documented in AGENTS.md; they are reported, not gated.
    compile_warnings = re.findall(r"[Ww]arning C\d+", text)
    if compile_warnings:
        fail("%s: %d compile-time warning(s), e.g. %r"
             % (path, len(compile_warnings), sorted(set(compile_warnings))[:4]))
    l16 = len(re.findall(r"WARNING L16", text))
    l30 = len(re.findall(r"WARNING L30", text))
    if l16 + l30 != int(match.group(2)):
        others = int(match.group(2)) - l16 - l30
        fail("%s: %d warning(s) are neither L16 (uncalled segment) nor L30 "
             "(expected vector-slot overlap) - review them and update the "
             "baseline before proceeding" % (path, others))
    size = re.search(r"^Program Size:.*$", text, re.M)
    print("build log %-28s target=%-28s compile_warnings=0  L16=%d L30=%d"
          % (path.name, built, l16, l30))
    if size:
        print("        %s" % size.group(0).strip())
    return {"log": path.name, "target": built, "l16": l16, "l30": l30,
            "program_size": size.group(0).strip() if size else None}


def resolve_logs(args):
    specs = list(args.build_log)
    stale_env = None
    if not specs and not args.source_only:
        env = os.environ.get("AM32_BUILD_LOG")
        if env:
            if Path(env).exists():
                specs.append(env)
            else:
                # Do not let a stale export quietly downgrade the gate: say so.
                stale_env = env
    resolved = []
    for spec in specs:
        # Accept `TARGET=PATH` so one --build-log flag can name multiple targets.
        # Only split on the first `=` when the left side is a known target name:
        # a plain log path may legitimately contain `=` itself, and splitting
        # blindly would silently gate the wrong file (or report a bogus label).
        label = None
        path_text = spec
        head, sep, tail = spec.partition("=")
        if sep and head in KNOWN_TARGETS:
            label, path_text = head, tail
        resolved.append((label, Path(path_text)))
    return resolved, stale_env


# ------------------------------------------------------------------------ main

def main():
    parser = argparse.ArgumentParser(
        description="Verify the AM32 AI8051U hardware and image build contract.")
    parser.add_argument("--source-only", action="store_true",
                        help="skip the generated map/HEX checks")
    parser.add_argument("--build-log", action="append", default=[],
                        metavar="[TARGET=]PATH",
                        help="uVision -o log to also gate compile warnings "
                             "(repeatable)")
    parser.add_argument("--selftest", action="store_true",
                        help="prove the production-profile gate rejects a "
                             "factory image that switched a diagnostic on")
    args = parser.parse_args()

    if args.selftest:
        selftest()
        print("esc-build contract checks: PASS (profile selftest only)")
        return

    check_source()
    check_project()

    logs, stale_env = resolve_logs(args)
    for _target, path in logs:
        if not path.exists():
            fail("build log not found: %s" % path)

    if not args.source_only:
        for target in IMAGES:
            check_image(target, *IMAGES[target])
    if not logs:
        if stale_env:
            print("NOTE: $AM32_BUILD_LOG=%s does not exist, so the "
                  "compiler-warning gate did NOT run" % stale_env)
        else:
            print("no build log given: compiler-warning gate not run "
                  "(pass --build-log PATH, or set $AM32_BUILD_LOG)")
    for target, path in logs:
        check_build_log(path, target)

    print("esc-build contract checks: PASS")


if __name__ == "__main__":
    try:
        main()
    except AssertionError as exc:
        print("esc-build contract checks: FAIL: %s" % exc, file=sys.stderr)
        raise SystemExit(1)
