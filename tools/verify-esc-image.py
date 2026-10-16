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

   usage:  python3 tools/verify-esc-image.py --target AM32 <image.hex> <image.map>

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
  7. HEX  and MAP belong to the same build.  `tools/build-profile.sh` copies
           the profile HEX aside and then rebuilds the factory image, so only
           one .map survives and pairing a HEX against a stale one is easy to
           do by accident.  The MAP's own `Program Size:` line gives `code`
           (used CODE class) and `const` (HCONST); both live in the 0xFF0000
           space the HEX is generated from, so `code + const` is exactly the
           number of data bytes that image's HEX must hold.  Comparing that
           against the parsed count ties the two files together by content
           rather than by timestamp.
   8. The MAP's debug-console symbol verifies the production/service-console
            capability. It does not identify every distinct non-production
            profile. No node identity marker is embedded in the HEX.
  9. The *source* selector is on the expected profile, and that profile's
           switches resolve to the documented values, using the preprocessor
           evaluator from tools/verify-image-profile.py rather than grepping
           the header.

Every failure names the exact vector, byte offset, switch or size mismatch.

Target identity is mandatory: the expected target is checked against the MAP
linker output and canonical HEX/MAP filenames. Source selector/profile checks
are independent of the HEX bytes; the HEX itself is checked for content,
addresses, reset and vectors, not node identity. `--expect-profile` runs the same structural checks for
those images and enforces their switch contract instead.  Only profiles whose
mapping is pinned by tools/verify-image-profile.py are accepted.  Power stage,
motor test and telemetry must be off in every case.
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

# The interrupt vectors installed by the full AM32 image.  Keil's INTVECTOR(0x0000)
# places vector n at base + 8*n + 3; app/Inc/esc_image_profile.h and AGENTS.md
# both record that layout, and the vendor header's annotations
# (INT0_VECTOR 0 //0003H, DMA_ADC_VECTOR 48 //0183H) are consistent with it.
#
#   1  TMR0   commutation timer      4  UART1  KISS + console
#   5  ADC    current/voltage        20 TMR4   20kHz main loop
#   21 CMP    BEMF zero crossing
EXPECTED_VECTORS = {1: 0xFF000B, 4: 0xFF0023, 5: 0xFF002B,
                    20: 0xFF00A3, 21: 0xFF00AB}
MINIMAL_ENGINE_VECTORS = {1: 0xFF000B, 20: 0xFF00A3, 21: 0xFF00AB}


def expected_vectors_for_profile(profile):
    return (MINIMAL_ENGINE_VECTORS if profile == "production"
            else EXPECTED_VECTORS)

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

# Which switches each profile must compile off.
#
# The safety-critical four (power stage, motor test, telemetry, and the
# console for the factory image) are held off in *every* profile this gate
# accepts, because they are the ones that can spin a motor or corrupt the
# shared bus.  The remaining switches only differ where a diagnostic image
# deliberately turns them on.
#
# Only profiles whose mapping is pinned by tools/verify-image-profile.py are
# listed.  A profile absent from this table cannot be named on the command
# line, so the gate can never be pointed at an image whose contract nobody has
# written down.
PROFILE_EXPECTATIONS = {
    # The factory image: standalone sensorless motor engine, nothing else.
    "production": {
        "on": ("ESC_MINIMAL_ENGINE",),
        "off": (
            "ESC_POWER_STAGE_ENABLE",
            "ESC_MOTOR_TEST_ENABLE",
            "ESC_SERIAL_TELEMETRY_ENABLE",
            "ESC_DEBUG_UART_ENABLE",
            "ESC_BRINGUP_LED",
            "ESC_RESET_DIAG_ENABLE",
            "ESC_BOOT_TRACE",
            "ESC_RUNTIME_CONFIG_ENABLE",
            "ESC_IMAGE_ISOLATED_UART_LOOP",
            "ESC_UART_BRINGUP",
            "ESC_UART_BRINGUP_P1",
            "ESC_UART_RAW_RX_ACK",
            "ESC_UART_RX_PROBE",
            "ESC_ISR_TIMING_PROBE",
        ),
    },
    # 20kHz ISR load probe on P3.0.  The console stays off on purpose: the
    # probe measures how much of the 50us window the ISR consumes, and any
    # traffic on the shared UART would perturb that measurement.
    "timing": {
        "on": ("ESC_ISR_TIMING_PROBE", "ESC_BRINGUP_LED"),
        "off": (
            "ESC_POWER_STAGE_ENABLE",
            "ESC_MOTOR_TEST_ENABLE",
            "ESC_SERIAL_TELEMETRY_ENABLE",
            "ESC_DEBUG_UART_ENABLE",
            "ESC_RESET_DIAG_ENABLE",
            "ESC_BOOT_TRACE",
            "ESC_RUNTIME_CONFIG_ENABLE",
            "ESC_IMAGE_ISOLATED_UART_LOOP",
            "ESC_UART_BRINGUP",
            "ESC_UART_BRINGUP_P1",
            "ESC_UART_RAW_RX_ACK",
            "ESC_UART_RX_PROBE",
        ),
    },
    # Boot beacon + console + the two RAM diagnostics the console reads back
    # (`rst=`, `trace=`), used to prove the firmware runs at all.  Power stage,
    # motor test and telemetry stay off.
    "full-bringup": {
        "on": ("ESC_BRINGUP_LED", "ESC_DEBUG_UART_ENABLE",
               "ESC_RUNTIME_CONFIG_ENABLE", "ESC_RESET_DIAG_ENABLE",
               "ESC_BOOT_TRACE"),
        "off": (
            "ESC_POWER_STAGE_ENABLE",
            "ESC_MOTOR_TEST_ENABLE",
            "ESC_SERIAL_TELEMETRY_ENABLE",
            "ESC_IMAGE_ISOLATED_UART_LOOP",
            "ESC_UART_BRINGUP",
            "ESC_UART_BRINGUP_P1",
            "ESC_UART_RAW_RX_ACK",
            "ESC_UART_RX_PROBE",
            "ESC_ISR_TIMING_PROBE",
        ),
    },
}

DEFAULT_PROFILE = "production"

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

# `Program Size: data=.. edata+hdata=.. xdata=.. const=.. code=..`, emitted by
# the linker near the end of the MAP.  `code` is the used CODE class and
# `const` is HCONST, which is also placed in the 0xFF0000 CODE space, so the
# two together are exactly what the HEX carries.
SEGMENT_ROW_RE = re.compile(
    r"^(?P<start>[0-9A-F]{6})H\s+"
    r"(?P<end>[0-9A-F]{6})H\s+"
    r"(?P<size>[0-9A-F]{6})H\s+\S+\s+\S+\s+"
    r"(?P<class>CODE|HCONST)\s+(?P<name>\S+)$")
PROGRAM_SIZE_RE = re.compile(r"^Program Size:.*?\bcode=(?P<code>\d+)\s*$")
CONST_RE = re.compile(r"\bconst=(?P<const>\d+)")

# Map symbols that must be present iff the corresponding switch is on.
#
# The profile half of this gate reads the *source* selector, which says what
# the tree is set to -- not what the bytes in front of it were built from.  A
# console image left at the default paths while the tree sits on PRODUCTION
# would pass a selector-only check.  These symbols are linked in only when the
# console is compiled, so their presence in the MAP is direct evidence of what
# this particular image contains.
CONSOLE_SYMBOL = "debugUartPoll"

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

        if count == 0:
            fail("%s:%d: zero-length data records are not valid image payload"
                 % (path.name, lineno))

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


def check_vector_table(mem, vectors, map_name, expected_vectors):
    """Every expected vector, its slot, and no stray vector, all in the HEX."""
    for index in sorted(vectors):
        if index not in expected_vectors:
            fail("%s declares vector %d, which is not one of the %d this "
                 "firmware installs (%s)"
                  % (map_name, index, len(expected_vectors),
                     ", ".join(str(n) for n in sorted(expected_vectors))))
        if index > MAX_VECTOR:
            fail("%s declares vector %d above %d; C251 rejects it (error C168) "
                 "and this project uses no .asm trampoline"
                 % (map_name, index, MAX_VECTOR))

    missing = sorted(set(expected_vectors) - set(vectors))
    if missing:
        fail("%s does not declare vector(s) %s; expected all of %s"
             % (map_name, ", ".join(map(str, missing)),
                 ", ".join(str(n) for n in sorted(expected_vectors))))
    for index in sorted(expected_vectors):
        expected_address = expected_vectors[index]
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
    declared = {expected_vectors[n] - BASE for n in expected_vectors}
    for index in range(MAX_VECTOR + 1):
        offset = SLOT_STRIDE * index + LJMP_OFFSET_IN_SLOT
        if offset in declared:
            continue
        if mem.get(offset) == OPCODE_LJMP:
            fail("offset 0x%04X (address 0x%06X) holds an LJMP in vector slot "
                 "%d, which %s does not declare. The image has a vector this "
                 "gate does not know about."
                 % (offset, BASE + offset, index, map_name))


def parse_program_size(path):
    """(code, const) from the MAP's `Program Size:` summary line."""
    if not path.is_file():
        fail("MAP file not found: %s" % path)
    for line in path.read_text(encoding="ascii", errors="replace").splitlines():
        match = PROGRAM_SIZE_RE.match(line.strip())
        if not match:
            continue
        const = CONST_RE.search(line)
        if not const:
            fail("%s: `Program Size` line has no const= field: %r"
                 % (path.name, line.strip()))
        return int(match.group("code")), int(const.group("const"))
    fail("%s: no `Program Size:` summary line found. The pairing check needs "
         "the linker's own size accounting to tell whether this MAP belongs to "
         "this HEX." % path.name)


def parse_map_load_segments(path):
    """Return absolute addresses emitted by loadable CODE/HCONST MAP segments."""
    if not path.is_file():
        fail("MAP file not found: %s" % path)
    addresses = set()
    totals = {"CODE": 0, "HCONST": 0}
    segments = {"CODE": 0, "HCONST": 0}
    for lineno, line in enumerate(path.read_text(encoding="ascii", errors="replace").splitlines(), 1):
        match = SEGMENT_ROW_RE.match(line.strip())
        if not match:
            continue
        start, end, size = (int(match.group("start"), 16),
                            int(match.group("end"), 16),
                            int(match.group("size"), 16))
        kind = match.group("class")
        if size == 0 or end - start + 1 != size:
            fail("%s:%d: %s segment %s has invalid address/size range"
                 % (path.name, lineno, kind, match.group("name")))
        if start < BASE or end >= BASE + IROM_BYTES:
            fail("%s:%d: %s segment %s lies outside 34KB IROM"
                 % (path.name, lineno, kind, match.group("name")))
        part = set(range(start, end + 1))
        overlap = addresses.intersection(part)
        if overlap:
            fail("%s:%d: loadable MAP segments overlap at 0x%06X"
                 % (path.name, lineno, min(overlap)))
        addresses.update(part)
        totals[kind] += size
        segments[kind] += 1
    if not segments["CODE"] or not segments["HCONST"]:
        fail("%s: expected loadable CODE and HCONST segment rows, found %d/%d"
             % (path.name, segments["CODE"], segments["HCONST"]))
    code, const = parse_program_size(path)
    if totals["CODE"] != code or totals["HCONST"] != const:
        fail("%s: parsed MAP segment totals CODE=%d/HCONST=%d disagree with "
             "Program Size code=%d/const=%d"
             % (path.name, totals["CODE"], totals["HCONST"], code, const))
    return addresses, totals


def check_hex_map_pairing(mem, hex_path, map_path):
    """The MAP must be the one that produced this HEX.

    Only one `app/Listings/AM32_AI8051U.map` survives a profile build, so
    gating a HEX against a stale MAP is easy to do by accident: the vector
    cross-check would catch a *structural* mismatch, but an image rebuilt with
    different code and the same five vectors would pass every vector check
    while describing none of the bytes actually in the file.

    The rule is content-based rather than timestamp-based on purpose.  mtime
    is unreliable here: the build helper copies the HEX out and then rebuilds
    the factory image, so a legitimately-produced pair can have a MAP that is
    newer than the HEX it belongs to (the production rebuild rewrites both),
    and a filesystem copy or a restored tree can invert it arbitrarily.

    What *is* robust is the linker's own accounting.  `code` counts the used
    CODE class and `const` counts HCONST, and both live in the 0xFF0000 space
    the HEX is generated from -- so `code + const` is exactly the number of
    data bytes a HEX of that image must contain, holes and all.  Comparing
    that against the parsed byte count ties the two files together by content.
    """
    expected_absolute, totals = parse_map_load_segments(map_path)
    expected = {address - BASE for address in expected_absolute}
    actual = set(mem)
    missing = sorted(expected - actual)
    extra = sorted(actual - expected)
    if missing or extra:
        where = "missing HEX offset 0x%04X" % missing[0] if missing else \
                "unexpected HEX offset 0x%04X" % extra[0]
        fail("this HEX and this MAP do not describe the same loaded bytes: %s; "
             "MAP CODE=%d HCONST=%d (%d addresses), HEX has %d addresses"
             % (where, totals["CODE"], totals["HCONST"], len(expected), len(actual)))


def check_profile_symbols(profile, map_path):
    """The image must contain what the profile says it contains.

    The source selector is a statement about the tree; the MAP is a statement
    about the image.  This check ties the two together for the one switch that
    matters most -- the debug console -- so a console image cannot be passed off
    as the factory image just because the tree happens to sit on PRODUCTION
    while it is being checked.
    """
    text = map_path.read_text(encoding="ascii", errors="replace")
    has_console = CONSOLE_SYMBOL in text
    wants_console = "ESC_DEBUG_UART_ENABLE" in PROFILE_EXPECTATIONS[profile]["on"]

    if has_console and not wants_console:
        fail("%s contains %s, so this image has the debug console compiled in, "
             "but the %s profile must not have it. This is not the image the "
             "profile describes."
             % (map_path.name, CONSOLE_SYMBOL, profile))
    if wants_console and not has_console:
        fail("%s does not contain %s, so this image has no debug console, but "
             "the %s profile requires it. This is not the image the profile "
             "describes." % (map_path.name, CONSOLE_SYMBOL, profile))

    # This symbol establishes console capability only. Other profile switches
    # are verified from the source selector, not inferred from the MAP marker.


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


def load_profile_evaluator():
    """Import tools/verify-image-profile.py so this gate cannot drift from it.

    Its `resolve()` walks app/Inc/esc_image_profile.h the way the preprocessor
    does, so reading the resolved values (rather than the header text) means a
    switch commented out or moved into a branch that does not apply is caught
    here too, and there is exactly one copy of the contract.
    """
    path = ROOT / "tools" / "verify-image-profile.py"
    if not path.is_file():
        fail("cannot load the profile evaluator: %s is missing" % path)
    spec = importlib.util.spec_from_file_location("verify_image_profile", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def profile_name_to_const(module, profile):
    """'timing' -> 'ESC_IMAGE_PROFILE_TIMING', validated against the header."""
    const = "ESC_IMAGE_PROFILE_" + profile.upper().replace("-", "_")
    if const not in module.parse_constants(
            module.join_continuations(
                module.strip_c_comments(module.read(module.PROFILE_H)).splitlines())):
        fail("unknown profile %r; app/Inc/esc_image_profile.h does not define %s"
             % (profile, const))
    return const


def check_source_profile(profile, module):
    """The source selector must match `profile`, with that profile's switches.

    Structural HEX/MAP checks do not depend on this: they run for every
    profile.  This is the half that asks "is the source tree actually set to
    the profile whose safety contract is about to be enforced?", which is a
    different question and can fail on its own.
    """
    expected_const = profile_name_to_const(module, profile)
    lines = module.join_continuations(
        module.strip_c_comments(module.read(module.PROFILE_H)).splitlines())
    _selector_line, selector = module.active_selector(lines)
    if selector != expected_const:
        fail("the source tree is on %s, not %s (app/Inc/esc_image_profile.h). "
             "The image you are gating was not built from the profile whose "
             "contract is about to be checked. tools/build-profile.sh <profile> "
             "switches the selector and restores PRODUCTION afterwards."
             % (selector, expected_const))

    consts = module.parse_constants(lines)
    defines, errors = module.resolve(expected_const, consts)
    if errors:
        fail("%s trips its own #error guard at esc_image_profile.h:%d: %s"
             % (profile, errors[0][0], errors[0][1]))

    wants = PROFILE_EXPECTATIONS[profile]
    for switch in wants["on"]:
        value = defines.get(switch)
        if value != "1":
            fail("profile %s must compile %s to 1, got %r. That switch is part "
                 "of what this image is for." % (profile, switch, value))
    for switch in wants["off"]:
        value = defines.get(switch)
        if value is None:
            fail("profile %s does not define %s at all; it would silently fall "
                 "back to the `#ifndef` guard in app/Inc/targets.h"
                 % (profile, switch))
        if not re.fullmatch(r"\d+", value) or int(value) != 0:
            fail("profile %s compiles %s=%s; it must be 0. Power stage, motor "
                 "test and telemetry stay off in every profile this gate "
                 "accepts." % (profile, switch, value))


def main():
    parser = argparse.ArgumentParser(
        description="Validate an AI8051U AM32 ESC image against its Intel HEX "
                    "and Keil MAP.",
        epilog="Target identity is verified from --target, canonical HEX/MAP "
               "filenames, and the MAP linker output. The HEX has no embedded "
               "node marker; HEX checks cover its contents and layout. The MAP "
               "console symbol indicates production/service-console capability "
               "only, not a unique non-production profile.")
    parser.add_argument("hex", type=Path, help="the Intel HEX image")
    parser.add_argument("map", type=Path, help="the matching Keil .map file")
    parser.add_argument(
        "--target", choices=sorted(("AM32", "AM32_B")), required=True,
        help="required target identity; validates canonical filenames and MAP linker output")
    parser.add_argument(
        "--expect-profile", default=DEFAULT_PROFILE,
        choices=sorted(PROFILE_EXPECTATIONS),
        help="profile the source selector must be on, and whose switch "
             "contract is enforced (default: %s). HEX framing, IROM bounds, "
             "reset entry and the vector table are checked for every profile; "
             "only the switch expectations differ." % DEFAULT_PROFILE)
    args = parser.parse_args()

    expected_hex, expected_map = {
        "AM32": ("AM32_AI8051U.hex", "AM32_AI8051U.map"),
        "AM32_B": ("AM32_AI8051U_b.hex", "AM32_AI8051U_b.map"),
    }[args.target]
    if args.hex.name != expected_hex or args.map.name != expected_map:
        fail("target %s requires %s paired with %s, got %s and %s"
             % (args.target, expected_hex, expected_map,
                args.hex.name, args.map.name))
    map_text = args.map.read_text(encoding="ascii", errors="replace")
    output_stem = expected_map[:-4]
    if not re.search(r"\\Objects\\" + re.escape(output_stem) + r"\b", map_text, re.I):
        fail("MAP %s does not identify linker output target %s"
             % (args.map.name, output_stem))

    # Order matters for the failure message: the structural checks run first so
    # that a bad image is reported as a bad image, not as a profile mismatch.
    mem = read_hex(args.hex)
    lowest, highest = check_placement(mem, args.hex.name)
    vectors = parse_map_vectors(args.map)
    expected_vectors = expected_vectors_for_profile(args.expect_profile)
    check_vector_table(mem, vectors, args.map.name, expected_vectors)
    check_hex_map_pairing(mem, args.hex, args.map)
    check_profile_symbols(args.expect_profile, args.map)
    check_source_profile(args.expect_profile, load_profile_evaluator())

    wants = PROFILE_EXPECTATIONS[args.expect_profile]
    print("image gate: PASS %s" % args.hex)
    print("  bytes        %d, offsets 0x%04X..0x%04X (IROM 0x%04X, %d%% used)"
          % (len(mem), lowest, highest, IROM_BYTES - 1,
             (highest + 1) * 100 // IROM_BYTES))
    print("  reset        LJMP at offset 0 -> 0x%06X"
          % (BASE + ((mem[1] << 8) | mem[2])))
    for index in sorted(expected_vectors):
        address = expected_vectors[index]
        print("  vector %-2d    0x%06X (slot 0x%04X), %d bytes"
              % (index, address, address - BASE - LJMP_OFFSET_IN_SLOT,
                 vectors[index][2]))
    print("  stray vectors none in slots 0..%d" % MAX_VECTOR)
    print("  pairing      %s accounts for exactly this HEX" % args.map.name)
    print("  identity     target %s via MAP linker output and canonical filenames; HEX has no node marker"
          % args.target)
    print("  image        %s"
          % ("contains the debug console"
             if CONSOLE_SYMBOL in args.map.read_text(encoding="ascii",
                                                      errors="replace")
             else "no debug console"))
    print("  profile      %s (selector verified, %d switches on, %d off)"
          % (args.expect_profile, len(wants["on"]), len(wants["off"])))


if __name__ == "__main__":
    try:
        main()
    except ImageError as exc:
        print("image gate: FAIL: %s" % exc, file=sys.stderr)
        raise SystemExit(1)
