#!/usr/bin/env python3
"""Strict image gate for an AI8051U AM32 ESC firmware image.

tools/verify-esc-build-contract.py guards the *hardware* contract in the
source (PWM mux, dead time, COM vs UG, the three-line UART pin contract,
MemoryModel/Optim, ...).  tools/verify-image-profile.py guards the *profile*
contract in app/Inc/esc_image_profile.h.  Neither looks at a built image.

This script is the third layer and the only one that reads the artefacts a
flashing step would actually consume: the Intel HEX and the Keil MAP.  It
answers one question -- "is this byte stream the factory image, laid out the
way the linker contract says?" -- and it answers it by parsing the bytes, not
by matching text in the MAP.

  usage:  python3 tools/verify-esc-image.py <image.hex> <image.map>

Checks, all of which must pass:

  1. HEX  parses as well-formed Intel HEX: `:` records, correct declared
           length, correct two's-complement checksum, no duplicate address.
  2. HEX  contains only record types 00 (data) and 01 (EOF).  Type 02/03/04/05
           would move the base address or land the image somewhere other than
           0xFF0000, which the BSL in app/AM32_AI8051U.uvproj does not expect.
  3. HEX  fits the 34KB IROM window (offsets 0x0000..0x87FF).
  4. HEX  starts with an LJMP (opcode 0x02) at offset 0 -- the reset entry.
  5. MAP  declares exactly the five vectors this project uses, each 3 bytes
           long, each at base + 8*n + 3 per INTVECTOR(0x0000).
  6. HEX  agrees with the MAP: each expected vector slot holds an LJMP at
           base + 8*n + 3, the five bytes the LJMP does not use in the 8-byte
           slot are erased (0xFF), and no *other* slot in 0..31 starts with
           an LJMP.  (This is what makes "no vector outside 0..31" a real
           check rather than an assumption: a stray vector would show up as an
           LJMP in a slot nobody declared.)
  7. The *source* profile is PRODUCTION with power stage, motor test,
           telemetry and the debug console compiled off, resolved by
           evaluating the profile header the way the preprocessor does
           (imported from tools/verify-image-profile.py) rather than by
           grepping it.

Every failure names the exact vector, byte offset or switch that failed.

⚠ This gate validates the production image.  Diagnostic profiles
  (service / bench / full-bringup / timing / uart-bringup) legitimately
  compile extra code in, so running it on one of those must fail on check 7
  -- that failure is the intended answer, not a bug.  Build a profile with
  tools/build-profile.sh, which restores PRODUCTION afterwards.
"""
import argparse
import importlib.util
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# The image is linked for 0xFF0000 and the BSL adds that base to every
# 0x0000-relative offset in the HEX.  IROM is 34KB on this part.
BASE = 0xFF0000
IROM_BYTES = 34 * 1024

# The five interrupt vectors this firmware installs.  Keil's INTVECTOR(0x0000)
# places vector n at base + 8*n + 3; app/Inc/esc_image_profile.h and AGENTS.md
# both record that layout, and the vendor header's annotations
# (INT0_VECTOR 0 //0003H, DMA_ADC_VECTOR 48 //0183H) are consistent with it.
#
#   1  TMR0   commutation timer      4  UART1  KISS + console
#   5  ADC    current/voltage        20 TMR4   20kHz main loop
#   21 CMP    BEMF zero crossing
EXPECTED_VECTORS = {1: 0xFF000B, 4: 0xFF0023, 5: 0xFF002B,
                    20: 0xFF00A3, 21: 0xFF00AB}

# C251 accepts `interrupt 0..31`; anything above needs a hand-written .asm
# trampoline, which would break the "no vector outside 0..31" contract.
MAX_VECTOR = 31

# Slot geometry.  The linker reserves 8 bytes per vector but LJMP is 3, and
# the jump lands on offset +3 within the slot -- so bytes 0..2 and 6..7 are
# the padding and are never emitted.
SLOT_STRIDE = 8
LJMP_LEN = 3
LJMP_OFFSET_IN_SLOT = 3
SLOT_PADDING = (0, 1, 2, 6, 7)

# A production image must leave the motor off and stay silent on the bus.
# Order is the order failures get reported in.
PRODUCTION_MUST_BE_OFF = (
    "ESC_POWER_STAGE_ENABLE",        # never auto-enable the gate drivers
    "ESC_MOTOR_TEST_ENABLE",         # no fixed-duty spin-up command
    "ESC_SERIAL_TELEMETRY_ENABLE",   # periodic TX would collide two nodes
    "ESC_DEBUG_UART_ENABLE",         # no console on the shared KISS bus
    "ESC_BRINGUP_LED",               # no P3.0/P3.1 / P4.1 beacon
    "ESC_RESET_DIAG_ENABLE",
    "ESC_BOOT_TRACE",
    "ESC_RUNTIME_CONFIG_ENABLE",     # no Flash writes
    "ESC_IMAGE_ISOLATED_UART_LOOP",
    "ESC_UART_BRINGUP",
    "ESC_UART_BRINGUP_P1",
    "ESC_UART_RAW_RX_ACK",
    "ESC_UART_RX_PROBE",
    "ESC_UART_SOFT_TEST",
    "ESC_ISR_TIMING_PROBE",
)

# MAP row for an interrupt vector, e.g.
#   FF000BH   FF000DH   000003H   ---    OFFS..   CODE   ?PR?IV?1
# The module/symbol columns are `---` and `OFFS..` here; matching on the three
# addresses + CODE + the ?PR?IV?n segment name keeps this from picking up
# ordinary code rows.
VECTOR_ROW_RE = re.compile(
    r"^(?P<start>[0-9A-F]{6})H\s+"
    r"(?P<end>[0-9A-F]{6})H\s+"
    r"(?P<size>[0-9A-F]{6})H\s+"
    r"\S+\s+\S+\s+CODE\s+"
    r"\?PR\?IV\?(?P<index>\d+)\s*$"
)

ERASED = 0xFF
OPCODE_LJMP = 0x02


class ImageError(Exception):
    """A gate failure.  The message always names the offending thing."""


def fail(message):
    raise ImageError(message)


def read_hex(path):
    """Parse Intel HEX into {offset: byte}.  Strict: no silent tolerance.

    Duplicates are rejected rather than overwritten: two records claiming the
    same offset mean the image is ambiguous, and picking either one would make
    the rest of the gate depend on record order.
    """
    if not path.is_file():
        fail("HEX file not found: %s" % path)
    text = path.read_text(encoding="ascii", errors="replace")

    mem = {}
    seen_eof = False

    for lineno, raw_line in enumerate(text.splitlines(), 1):
        line = raw_line.strip()
        if not line:
            continue
        if not line.startswith(":"):
            fail("%s:%d: record does not start with ':': %r"
                 % (path.name, lineno, line[:40]))
        body = line[1:]
        if len(body) % 2 or not body:
            fail("%s:%d: record has an odd number of hex digits"
                 % (path.name, lineno))
        try:
            record = bytes.fromhex(body)
        except ValueError:
            fail("%s:%d: record is not valid hex: %r" % (path.name, lineno, body))
        if len(record) < 5:
            fail("%s:%d: record is %d bytes, too short for count/addr/type/checksum"
                 % (path.name, lineno, len(record)))
        if len(record) != record[0] + 5:
            fail("%s:%d: record declares %d data bytes but carries %d"
                 % (path.name, lineno, record[0], len(record) - 5))
        if sum(record) & 0xFF:
            fail("%s:%d: checksum 0x%02X makes the record sum non-zero"
                 % (path.name, lineno, record[-1]))

        count, offset, kind = record[0], (record[1] << 8) | record[2], record[3]

        if kind == 0x01:                       # EOF
            if count or offset:
                fail("%s:%d: EOF record must have length 0 and offset 0x0000"
                     % (path.name, lineno))
            if seen_eof:
                fail("%s:%d: second EOF record" % (path.name, lineno))
            seen_eof = True
            continue

        if kind != 0x00:
            fail("%s:%d: record type 0x%02X; only 00 (data) and 01 (EOF) are "
                 "allowed, a type 02/03/04/05 record would move the image off "
                 "the 0xFF0000 base the BSL expects" % (path.name, lineno, kind))

        if seen_eof:
            fail("%s:%d: data record after the EOF record" % (path.name, lineno))

        for i in range(count):
            address = offset + i
            if address in mem:
                fail("%s:%d: offset 0x%04X is already defined earlier in the "
                     "file; the image is ambiguous"
                     % (path.name, lineno, address))
            mem[address] = record[4 + i]

    if not seen_eof:
        fail("%s: no EOF (:00000001FF) record" % path.name)
    if not mem:
        fail("%s: contains no data records" % path.name)
    return mem


def parse_map_vectors(path):
    """Vector rows from the MAP: {index: (start, end, size)} in absolute form."""
    if not path.is_file():
        fail("MAP file not found: %s" % path)
    vectors = {}
    for line in path.read_text(encoding="ascii", errors="replace").splitlines():
        match = VECTOR_ROW_RE.match(line.strip())
        if not match:
            continue
        index = int(match.group("index"))
        if index in vectors:
            fail("%s: vector %d is declared more than once" % (path.name, index))
        vectors[index] = (int(match.group("start"), 16),
                          int(match.group("end"), 16),
                          int(match.group("size"), 16))
    if not vectors:
        fail("%s: no ?PR?IV? vector rows found; the MAP is not the linker "
             "output this gate expects" % path.name)
    return vectors


def check_vector_table(mem, vectors, map_name):
    """Every expected vector, its slot, and no stray vector, all in the HEX."""
    for index in sorted(vectors):
        if index not in EXPECTED_VECTORS:
            fail("%s declares vector %d, which is not one of the %d this "
                 "firmware installs (%s)"
                 % (map_name, index, len(EXPECTED_VECTORS),
                    ", ".join(str(n) for n in sorted(EXPECTED_VECTORS))))
        if index > MAX_VECTOR:
            fail("%s declares vector %d above %d; C251 rejects it (error C168) "
                 "and this project uses no .asm trampoline"
                 % (map_name, index, MAX_VECTOR))

    missing = sorted(set(EXPECTED_VECTORS) - set(vectors))
    if missing:
        fail("%s does not declare vector(s) %s; expected all of %s"
             % (map_name, ", ".join(map(str, missing)),
                ", ".join(str(n) for n in sorted(EXPECTED_VECTORS))))

    for index in sorted(EXPECTED_VECTORS):
        expected_address = EXPECTED_VECTORS[index]
        expected_slot = BASE + SLOT_STRIDE * index

        if expected_address != expected_slot + LJMP_OFFSET_IN_SLOT:
            # Guards the constant table against a future edit that breaks the
            # INTVECTOR(0x0000) invariant it is supposed to encode.
            fail("internal: vector %d is tabulated at 0x%06X but %d*%d+%d is "
                 "0x%06X" % (index, expected_address, BASE, SLOT_STRIDE,
                             LJMP_OFFSET_IN_SLOT, expected_slot
                             + LJMP_OFFSET_IN_SLOT))

        start, end, size = vectors[index]
        if start != expected_address:
            fail("vector %d: MAP places it at 0x%06X, expected 0x%06X "
                 "(base + 8*%d + 3)" % (index, start, expected_address, index))
        if size != LJMP_LEN or end != start + LJMP_LEN - 1:
            fail("vector %d: MAP gives 0x%06X..0x%06X size %d, expected 3 bytes "
                 "ending at 0x%06X"
                 % (index, start, end, size, expected_address + LJMP_LEN - 1))

        # The HEX must agree with the MAP: an LJMP at +3 inside the slot...
        relative = expected_address - BASE
        opcode = mem.get(relative)
        if opcode != OPCODE_LJMP:
            fail("vector %d: HEX has 0x%02X at offset 0x%04X (address 0x%06X), "
                 "expected an LJMP opcode 0x02"
                 % (index, 0xFF if opcode is None else opcode,
                    relative, expected_address))

        # ...and the five bytes the LJMP does not use must still be erased.
        # The linker emits nothing there, so the HEX must not carry them.
        slot_start = relative - LJMP_OFFSET_IN_SLOT
        for byte_in_slot in SLOT_PADDING:
            offset = slot_start + byte_in_slot
            value = mem.get(offset)
            if value is not None and value != ERASED:
                fail("vector %d: slot byte %d of the 8-byte slot is 0x%02X at "
                     "offset 0x%04X, expected 0xFF. The 3-byte LJMP at slot "
                     "+3..+5 should leave the rest erased; code here means "
                     "another vector's trampoline overlaps this slot."
                     % (index, byte_in_slot, value, offset))

    # "No vector outside 0..31" as a statement about the bytes, not a promise:
    # any other slot that opens with an LJMP is a vector the MAP does not own.
    declared = {EXPECTED_VECTORS[n] - BASE for n in EXPECTED_VECTORS}
    for index in range(MAX_VECTOR + 1):
        offset = SLOT_STRIDE * index + LJMP_OFFSET_IN_SLOT
        if offset in declared:
            continue
        if mem.get(offset) == OPCODE_LJMP:
            fail("offset 0x%04X (address 0x%06X) holds an LJMP in vector slot "
                 "%d, which %s does not declare. The image has a vector this "
                 "gate does not know about."
                 % (offset, BASE + offset, index, map_name))


def check_placement(mem, hex_name):
    """IROM window and the reset entry."""
    lowest, highest = min(mem), max(mem)
    if highest >= IROM_BYTES:
        fail("%s reaches offset 0x%04X (address 0x%06X) but IROM is 34KB, "
             "0x0000..0x%04X. The image would overwrite whatever follows it."
             % (hex_name, highest, BASE + highest, IROM_BYTES - 1))
    if lowest != 0:
        fail("%s starts at offset 0x%04X; the reset entry must be at offset 0"
             % (hex_name, lowest))
    if mem.get(0) != OPCODE_LJMP:
        fail("%s: reset byte at offset 0 is 0x%02X, expected LJMP opcode 0x02"
             % (hex_name, 0xFF if mem.get(0) is None else mem.get(0)))

    target = (mem.get(1, 0) << 8) | mem.get(2, 0)
    if target > highest:
        fail("%s: the reset LJMP targets 0x%06X, past the last loaded byte "
             "0x%06X" % (hex_name, BASE + target, BASE + highest))
    return lowest, highest


def check_production_source_profile():
    """The source selector must be PRODUCTION with every risky switch off.

    Imports tools/verify-image-profile.py and calls its `resolve()`, which
    walks the header the way the preprocessor does.  Reusing that evaluator
    means this gate cannot drift from the profile contract, and reading the
    resolved values (rather than the header text) means a switch commented
    out or moved into a branch that does not apply is caught here too.
    """
    path = ROOT / "tools" / "verify-image-profile.py"
    if not path.is_file():
        fail("cannot load the profile evaluator: %s is missing" % path)
    spec = importlib.util.spec_from_file_location("verify_image_profile", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)

    lines = module.join_continuations(
        module.strip_c_comments(module.read(module.PROFILE_H)).splitlines())
    _selector_line, selector = module.active_selector(lines)
    if selector != "ESC_IMAGE_PROFILE_PRODUCTION":
        fail("the source tree is on %s, not PRODUCTION (app/Inc/"
             "esc_image_profile.h). The image you are gating is not the factory "
             "image. Build a diagnostic image with tools/build-profile.sh "
             "<profile>, which restores PRODUCTION afterwards." % selector)

    consts = module.parse_constants(lines)
    defines, errors = module.resolve("ESC_IMAGE_PROFILE_PRODUCTION", consts)
    if errors:
        fail("production trips its own #error guard at esc_image_profile.h:%d: %s"
             % (errors[0][0], errors[0][1]))

    for switch in PRODUCTION_MUST_BE_OFF:
        value = defines.get(switch)
        if value is None:
            fail("production does not define %s at all; it would silently fall "
                 "back to the `#ifndef` guard in app/Inc/targets.h" % switch)
        if not re.fullmatch(r"\d+", value) or int(value) != 0:
            fail("production compiles %s=%s; the factory image must have it 0 "
                 "(power stage, motor test, telemetry and the debug console "
                 "all stay off)" % (switch, value))


def main():
    parser = argparse.ArgumentParser(
        description="Validate an AI8051U AM32 ESC production image against its "
                    "Intel HEX and Keil MAP.")
    parser.add_argument("hex", type=Path, help="the Intel HEX image")
    parser.add_argument("map", type=Path, help="the matching Keil .map file")
    args = parser.parse_args()

    mem = read_hex(args.hex)
    lowest, highest = check_placement(mem, args.hex.name)
    vectors = parse_map_vectors(args.map)
    check_vector_table(mem, vectors, args.map.name)
    check_production_source_profile()

    print("image gate: PASS %s" % args.hex)
    print("  bytes        %d, offsets 0x%04X..0x%04X (IROM 0x%04X, %d%% used)"
          % (len(mem), lowest, highest, IROM_BYTES - 1,
             (highest + 1) * 100 // IROM_BYTES))
    print("  reset        LJMP at offset 0 -> 0x%06X"
          % (BASE + ((mem[1] << 8) | mem[2])))
    for index in sorted(EXPECTED_VECTORS):
        address = EXPECTED_VECTORS[index]
        print("  vector %-2d    0x%06X (slot 0x%04X), %d bytes"
              % (index, address, address - BASE - LJMP_OFFSET_IN_SLOT,
                 vectors[index][2]))
    print("  stray vectors none in slots 0..%d" % MAX_VECTOR)
    print("  profile      PRODUCTION, %d switches off"
          % len(PRODUCTION_MUST_BE_OFF))


if __name__ == "__main__":
    try:
        main()
    except ImageError as exc:
        print("image gate: FAIL: %s" % exc, file=sys.stderr)
        raise SystemExit(1)