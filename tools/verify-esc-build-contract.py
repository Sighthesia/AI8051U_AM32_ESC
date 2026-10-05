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
  in peripherals.c is hand-tuned and must not be load-bearing).
* The PWM event registers get a **uniform-value** assertion on top of the
  fragment one, because "the fragment appears somewhere" is not the contract:
  the contract is that *every* commutation issues COMG and the init path
  issues only UG. A single stray `EGR = 0x01` in phaseouts.c satisfies a
  substring check and still mis-times the three-phase bridge.
* Map assertions cross-check the HEX: the set of 8-byte vector slots holding an
  `LJMP` (opcode 0x02) must be exactly the five declared ISRs. A sixth ISR
  cannot be added silently, and a missing one is caught in both artefacts.
"""

from pathlib import Path
import argparse
import os
import re
import sys
import xml.etree.ElementTree as ET


ROOT = Path(__file__).resolve().parents[1]

TARGETS_H = ROOT / "app" / "Inc" / "targets.h"
EEPROM_C = ROOT / "app" / "Mcu" / "8051u" / "Src" / "eeprom.c"
UVPROJ = ROOT / "app" / "AM32_AI8051U.uvproj"
PERIPHERALS_C = ROOT / "app" / "Mcu" / "8051u" / "Src" / "peripherals.c"
PHASEOUTS_C = ROOT / "app" / "Mcu" / "8051u" / "Src" / "phaseouts.c"
UART_C = ROOT / "app" / "Mcu" / "8051u" / "Src" / "uart.c"

# Per-target generated artefacts: target name -> (map, hex).
IMAGES = {
    "AM32": (ROOT / "app" / "Listings" / "AM32_AI8051U.map",
             ROOT / "app" / "Objects" / "AM32_AI8051U.hex"),
    "AM32_B": (ROOT / "app" / "Listings" / "AM32_AI8051U_b.map",
               ROOT / "app" / "Objects" / "AM32_AI8051U_b.hex"),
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

# 0 = a diagnostic / bench-only switch that must stay off in the factory image.
FACTORY_FLAGS_OFF = (
    "ESC_POWER_STAGE_ENABLE",
    "ESC_MOTOR_TEST_ENABLE",
    "ESC_BRINGUP_LED",
    "ESC_UART_BRINGUP",
    "ESC_UART_BRINGUP_P1",
    "ESC_UART_RAW_RX_ACK",
    "ESC_UART_RX_PROBE",
    "ESC_UART_SOFT_TEST",
)
# 1 = part of the factory image's observable behaviour; must not silently drop.
FACTORY_FLAGS_ON = (
    "ESC_DEBUG_UART_ENABLE",
    "ESC_RESET_DIAG_ENABLE",
    "ESC_BOOT_TRACE",
)

# label -> (source file, code fragment). Comment-stripped, whitespace-tolerant.
REQUIRED_FRAGMENTS = (
    # PWMA is the only timer with all six gate-drive outputs on P0.0-P0.5.
    ("PWMA pin mux", PERIPHERALS_C, "PWMA_PS   = 0x55"),
    # CR2.CCPC = 1 turns CCER into a preload register, so CCER writes only take
    # effect on the next COM event. Getting 0x20 here silently breaks phase
    # enable/disable.
    ("PWM control preload", PERIPHERALS_C, "PWMA->CR2 = 0x21"),
    # Dead time is inserted by the hardware (DTR), not by software.
    ("PWM dead time", PERIPHERALS_C, "PWMA->DTR  = DEAD_TIME"),
    # Every commutation must issue a COM event (EGR.COMG) so the preloaded
    # CCER bits take effect. EGR = 0x01 is UG and means something else.
    ("COM update", PHASEOUTS_C, "PWMA->EGR   = 0x20"),
    ("timer update", PERIPHERALS_C, "PWMA->EGR = 0x01"),
    # S1_S = 0b10 selects UART1 on P1.6/P1.7 (not P3.0/P3.1, and P_SW2 is
    # wrong for this port).
    ("UART mux", UART_C,
     "P_SW1 = (unsigned char)((P_SW1 & 0x3F) | 0x80)"),
    # The three-line control-bus port contract. All three are required: a
    # quasi-bidirectional P1.6 loads the shared bus with a ~4K pull-up, and
    # P1SR/P1DR reset to 1111,1111 -- 0 is the fast/strong setting, so setting
    # only P1M1/P1M0 leaves TX on the same footing as a quasi-bidirectional
    # port and the host reads illegal bit patterns.
    ("UART RX high impedance", PERIPHERALS_C, "P1_MODE_IN_HIZ(GPIO_ModePin_6)"),
    ("UART RX pull-up off", PERIPHERALS_C, "P1_PULL_UP_DISABLE(GPIO_ModePin_6)"),
    ("UART RX pull-down off", PERIPHERALS_C, "P1_PULL_DOWN_DISABLE(GPIO_ModePin_6)"),
    ("UART TX push-pull", PERIPHERALS_C, "P1_MODE_OUT_PP(GPIO_ModePin_7)"),
    ("UART TX fast edges", PERIPHERALS_C, "P1_SPEED_HIGH(GPIO_ModePin_7)"),
    ("UART TX enhanced drive", PERIPHERALS_C, "P1_DRIVE_HIGH(GPIO_ModePin_7)"),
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
    (PERIPHERALS_C, "UG events only", r"PWMA->EGR\s*=\s*(0x[0-9A-Fa-f]+)", "0x01",
     "the PWM init path only ever issues an update event (EGR.UG)"),
    (PERIPHERALS_C, "one pin mux", r"PWMA_PS\s*=\s*(0x[0-9A-Fa-f]+)", "0x55",
     "the six gate-drive outputs stay on P0.0-P0.5"),
    (PERIPHERALS_C, "one dead time", r"PWMA->DTR\s*=\s*([A-Za-z_]\w*)",
     "DEAD_TIME", "dead time stays the single hardware constant"),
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


# --------------------------------------------------------------------- source

def check_source():
    targets = read_text(TARGETS_H)
    peripherals = read_text(PERIPHERALS_C)
    phaseouts = read_text(PHASEOUTS_C)
    uart = read_text(UART_C)
    eeprom = read_text(EEPROM_C)

    by_name = {"targets.h": targets, "eeprom.c": eeprom,
               "peripherals.c": peripherals, "phaseouts.c": phaseouts,
               "uart.c": uart}
    for path in (TARGETS_H, PERIPHERALS_C, PHASEOUTS_C, UART_C, EEPROM_C):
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

    for path, name, value in REQUIRED_DEFINES:
        require_define(targets, path, name, value)

    # Factory image profile. A non-zero bench/diagnostic switch silently turns
    # the "production" image into a different firmware; that must be a
    # deliberate, reviewed act, never a leftover.
    for name in FACTORY_FLAGS_OFF:
        require_define(targets, TARGETS_H, name, "0")
    for name in FACTORY_FLAGS_ON:
        require_define(targets, TARGETS_H, name, "1")

    # Telemetry is the only remaining unsolicited transmitter. Both nodes share
    # one diode-OR'd wire, so a non-zero interval means two overlapping frames.
    # The table documents each entry as `/* <index> */ <value>, /* <name> ... */`,
    # so locate the entry by name and read the value that precedes it.
    telemetry_index = None
    for line in eeprom.splitlines():
        if "telemetry_on_interval" not in line:
            continue
        match = re.match(
            r"\s*/\*\s*(\d+)\s*\*/\s*([0-9]+)\s*,", line)
        if not match:
            fail("eeprom.c: telemetry_on_interval entry has an unexpected "
                 "shape: %r" % line.strip())
        telemetry_index, value = int(match.group(1)), match.group(2)
        if value != "0":
            fail("eeprom.c: telemetry_on_interval defaults to %s, must be 0 "
                 "(both nodes share one diode-OR'd bus)" % value)
        break
    if telemetry_index is None:
        fail("eeprom.c: no telemetry_on_interval entry in default_settings[]")

    print("source contract: %d hardware fragments, %d uniform writes, "
          "%d profile flags, telemetry_on_interval[index %d] = 0"
          % (len(REQUIRED_FRAGMENTS), len(UNIFORM_WRITES),
             len(FACTORY_FLAGS_OFF) + len(FACTORY_FLAGS_ON), telemetry_index))
    for label, path, _fragment in REQUIRED_FRAGMENTS:
        print("    %-24s %s:%d" % (label, path.name, hits[label]))
    for path, label, assignment, value, meaning in UNIFORM_WRITES:
        print("    %-24s %s: %d write(s), all == %s"
              % (label, path.name, uniform[label], value))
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
        if "CLOCK(40000000)" not in cpu:
            fail("%s: Cpu must declare CLOCK(40000000), got %r" % (where, cpu))
        # Node addressing rides on the IncludePath head, because C251 rejects
        # -D on the command line. If this drifts, both nodes report node 1.
        include = field("C251/VariousControls/IncludePath") or ""
        head = include.split(";")[0]
        expected_head = ".\\target\\A" if name == "AM32" else ".\\target\\B"
        if head != expected_head:
            fail("%s: IncludePath head must be %r, got %r"
                 % (where, expected_head, head))
        out = field("TargetCommonOption/OutputName")
        if out not in ("AM32_AI8051U", "AM32_AI8051U_b"):
            fail("%s: unexpected OutputName %r (flashing the wrong image puts "
                 "two motors on one throttle)" % (where, out))

    # A/B must never collapse into the same output file.
    outputs = [b.findtext(".//OutputName") for b in blocks]
    if len(set(outputs)) != len(outputs):
        fail("uvproj: both targets write the same OutputName %r" % outputs)
    print("project contract: %s -> %s (MemoryModel=3, Optim=7, "
          "INTVECTOR(0x0000), ReserveString, CLOCK(40000000))"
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
        expected = "AM32_AI8051U_b" if target == "AM32_B" else "AM32_AI8051U"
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
        # Accept `TARGET=PATH` so one --build-log flag can name both targets.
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
    args = parser.parse_args()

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
