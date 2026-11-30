#!/usr/bin/env python3
"""Prove the hard-coded copies of each layout contract still agree.

Two contracts live in this tree, and they no longer share an origin:

**The archived update contract** -- where the retired loader accepted an
update, how big that image may be, where its identity record and manifest sit,
and which image ABI those bytes declare.  It is still referenced by the
mirrored protocol document and by the flight controller and uploader
repositories, so its copies must not drift apart:

    firmware/Inc/escupdate_protocol.h          the authority: the protocol header
    firmware/Bootloader/Inc/bootloader_layout.inc  the loader's LJMP operands
    <flight controller>/libraries/AP_ESCBase/ESCBase_UpdateSession.h
    <uploader>/tools/escupdate/upload_serial_control.py

**The deployed application image** -- the whole firmware, linked at the code
bank with the reset vector at its first byte and the settings page as its upper
bound.  Its copies are:

    firmware/DirectApp/tools/image_manifest.py the authority: the HEX validator
    firmware/BootApp/START251.A51              the application reset vector
    firmware/BootApp/bootapp_vectors.a51       the interrupt table base

The interrupt table used to be declared by the C251 ``INTVECTOR`` control in
``firmware/BootApp/AI8051U_BootApp.uvproj``.  The table is now an assembly file
(``bootapp_vectors.a51``) and the project carries ``NOINTVECTOR`` instead, so
``LAY-10`` reads the base out of the file that actually places the slots: slot
0 sits at ``0xFF0003``, and that operand minus the three reset bytes and the
code bank is the application origin as a bank offset -- the same number the
control used to carry.

A change that moves the origin in one copy but not in, say, the A251 include
still links, and the resulting image is wrong in a way no compiler diagnoses.
This checker is the missing diagnosis.

Why the two groups are separate
-------------------------------
The 0xFF5000 layout put the application behind a loader in a 20,480-byte
window that this part does not have with a 44 K data area, so the loader-based
delivery was retired and the application became the whole firmware.  The
application origin is therefore the code-bank base, not the header's
``ESCUPDATE_APP_ORIGIN``: a header move must fail the loader copies (LAY-08) and
the partner repositories (LAY-11, LAY-15) but leave the deployed image's copies
alone, and an application-window move must fail LAY-06/07/09/10 instead.

How it stays a single source and not a second one
------------------------------------------------
No contract *value* is written here.  Each group is read from its own authority
-- the header for the update contract, ``image_manifest.py`` for the deployed
image -- and every other copy in that group is compared against it, so this
tool never becomes a place to change a layout.  The only absolute it knows is
the 64 KiB code-bank base ``0xFF0000``, a property of the chip that appears in
every linked map of this tree, and the relations the header documents itself
(``MAX_IMAGE_BYTES`` is the window, ``IMAGE_MIN_BYTES`` is the identity record
end).  The settings page is not an absolute: it is read from
``firmware/Inc/targets.h``.

Every comparison is fail-closed: a missing file, an unparsable constant or an
irreducible expression is a failure with the reason, never a skip.

Host-only validator.  It builds nothing, opens no port and writes no file.

usage:
    python3 -B tools/escupdate/check_layout_constants.py \\
        --fc /path/to/ardupilot-escbus \\
        --uploader /path/to/escupdate-tools
"""

from __future__ import annotations

import argparse
import ast
from dataclasses import dataclass
from pathlib import Path
import re
import sys

REPO = Path(__file__).resolve().parents[2]

PROTOCOL_HEADER = Path("firmware/Inc/escupdate_protocol.h")
MANIFEST_TOOL = Path("firmware/DirectApp/tools/image_manifest.py")
SETTINGS_HEADER = Path("firmware/Inc/targets.h")
LAYOUT_INCLUDE = Path("firmware/Bootloader/Inc/bootloader_layout.inc")
BOOTAPP_STARTUP = Path("firmware/BootApp/START251.A51")
BOOTAPP_VECTORS = Path("firmware/BootApp/bootapp_vectors.a51")
FC_UPDATE_SESSION = Path("libraries/AP_ESCBase/ESCBase_UpdateSession.h")
UPLOADER_SCRIPT = Path("tools/escupdate/upload_serial_control.py")

# The 24-bit base of the C251 CODE class.  Every linked map in this tree places
# the app's absolute addresses here, so an A251 ``CSEG AT`` operand and a C251
# ``INTVECTOR`` operand are this base subtracted from APP_ORIGIN.
CODE_BANK = 0x00FF0000

# Macros the header must define.  They are the ones every other file compares
# against; a rename or a deletion is reported by LAY-01 instead of turning into
# a confusing mismatch later.
HEADER_CONSTANTS = (
    "ESCUPDATE_APP_ORIGIN",
    "ESCUPDATE_APP_LIMIT",
    "ESCUPDATE_MAX_IMAGE_BYTES",
    "ESCUPDATE_IMAGE_MIN_BYTES",
    "ESCUPDATE_IMAGE_ABI",
    "ESCUPDATE_MANIFEST_ABI",
    "ESCUPDATE_MANIFEST_LEN",
    "ESCUPDATE_MANIFEST_COMMIT_OFFSET",
    "ESCUPDATE_MANIFEST_COMMIT_BYTES",
    "ESCUPDATE_IDENTITY_OFFSET",
    "ESCUPDATE_IDENTITY_LEN",
)


class LayoutConstantError(Exception):
    """Raised when a constant cannot be read, parsed or evaluated."""


@dataclass(frozen=True)
class Check:
    """One named result.  ``ok`` is False only for a real contract failure."""

    check_id: str
    description: str
    ok: bool
    detail: str = ""

    @property
    def status(self) -> str:
        return "PASS" if self.ok else "FAIL"


@dataclass(frozen=True)
class Comparison:
    """One file's constant that must agree with another file's constant.

    ``expected`` names the authority: ``("header", NAME)`` for the archived
    update contract, ``("targets", NAME)`` for a chip/firmware property,
    ``("manifest", NAME)`` for the deployed image window, or ``("bank", "")``
    for the code-bank base itself.  ``relative_to_bank`` compares against
    ``value - CODE_BANK``, which is the form A251 ``CSEG AT`` and C251
    ``INTVECTOR`` take.
    """

    check_id: str
    description: str
    source: str
    constant: str
    expected: tuple
    relative_to_bank: bool = False


COMPARISONS = (
    # The deployed application image: the code bank below the settings page.
    Comparison("LAY-06", "image_manifest.py APP_ORIGIN is the code bank",
               "manifest", "APP_ORIGIN", ("bank", "")),
    Comparison("LAY-07", "image_manifest.py APP_LIMIT is the settings page "
               "(EEPROM_START_ADD)", "manifest", "APP_LIMIT",
               ("targets", "EEPROM_START_ADD")),
    # The archived update contract: the loader's application origin.
    Comparison("LAY-08", "bootloader_layout.inc APP_ORIGIN_OFFSET is the "
               "ESCUPDATE_APP_ORIGIN bank offset", "layout",
               "APP_ORIGIN_OFFSET", ("header", "ESCUPDATE_APP_ORIGIN"),
               relative_to_bank=True),
    Comparison("LAY-09", "BootApp START251.A51 reset CSEG AT is the "
               "application origin bank offset", "startup", "CSEG_AT",
               ("manifest", "APP_ORIGIN"), relative_to_bank=True),
    Comparison("LAY-10", "bootapp_vectors.a51 interrupt table base is the "
               "application origin bank offset", "vectors", "VECTOR_BASE",
               ("manifest", "APP_ORIGIN"), relative_to_bank=True),
    Comparison("LAY-11", "FC UPDATE_APP_ORIGIN equals ESCUPDATE_APP_ORIGIN",
               "fc", "UPDATE_APP_ORIGIN", ("header", "ESCUPDATE_APP_ORIGIN")),
    Comparison("LAY-12", "FC UPDATE_MAX_IMAGE_LENGTH equals "
               "ESCUPDATE_MAX_IMAGE_BYTES", "fc", "UPDATE_MAX_IMAGE_LENGTH",
               ("header", "ESCUPDATE_MAX_IMAGE_BYTES")),
    Comparison("LAY-13", "FC UPDATE_MIN_IMAGE_LENGTH equals "
               "ESCUPDATE_IMAGE_MIN_BYTES", "fc", "UPDATE_MIN_IMAGE_LENGTH",
               ("header", "ESCUPDATE_IMAGE_MIN_BYTES")),
    Comparison("LAY-14", "FC UPDATE_IMAGE_ABI equals ESCUPDATE_IMAGE_ABI",
               "fc", "UPDATE_IMAGE_ABI", ("header", "ESCUPDATE_IMAGE_ABI")),
    Comparison("LAY-15", "uploader IMAGE_ORIGIN equals ESCUPDATE_APP_ORIGIN",
               "uploader", "IMAGE_ORIGIN", ("header", "ESCUPDATE_APP_ORIGIN")),
    Comparison("LAY-16", "uploader UPDATE_MAX_IMAGE_LENGTH equals "
               "ESCUPDATE_MAX_IMAGE_BYTES", "uploader",
               "UPDATE_MAX_IMAGE_LENGTH", ("header",
                                           "ESCUPDATE_MAX_IMAGE_BYTES")),
    Comparison("LAY-17", "uploader IMAGE_LENGTH_FLOOR equals "
               "ESCUPDATE_IMAGE_MIN_BYTES", "uploader", "IMAGE_LENGTH_FLOOR",
               ("header", "ESCUPDATE_IMAGE_MIN_BYTES")),
    Comparison("LAY-18", "uploader IDENTITY_OFFSET equals "
               "ESCUPDATE_IDENTITY_OFFSET", "uploader", "IDENTITY_OFFSET",
               ("header", "ESCUPDATE_IDENTITY_OFFSET")),
    Comparison("LAY-19", "uploader IDENTITY_RECORD_LEN equals "
               "ESCUPDATE_IDENTITY_LEN", "uploader", "IDENTITY_RECORD_LEN",
               ("header", "ESCUPDATE_IDENTITY_LEN")),
    Comparison("LAY-20", "uploader IMAGE_ABI equals ESCUPDATE_IMAGE_ABI",
               "uploader", "IMAGE_ABI", ("header", "ESCUPDATE_IMAGE_ABI")),
)


def _read(path: Path) -> str:
    try:
        with open(path, encoding="utf-8", errors="replace") as handle:
            return handle.read()
    except OSError as error:
        raise LayoutConstantError("cannot read %s: %s" % (path, error)) from error


def _strip_c_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


_IDENTIFIER_RE = re.compile(r"(?<![0-9A-Za-z_])[A-Za-z_]\w*")
# C integer suffixes (``0x00FF1000ul``) are not part of the value; they are
# removed before the identifier walk so a hex literal is never read as a name.
_C_INTEGER_RE = re.compile(r"(0[xX][0-9A-Fa-f]+|\d+)(?:[uUlL]+)\b")
# C casts are not part of the value either.  ``firmware/Inc/targets.h`` writes
# ``EEPROM_START_ADD`` as ``(uint32_t)0xFFF800``, and the type name would
# otherwise be read as an undefined constant.
_C_CAST_RE = re.compile(
    r"\(\s*(?:const\s+)?(?:unsigned\s+)?"
    r"(?:u?int(?:8|16|32)_t|uint|uchar|char|int|long|ulong|size_t)\s*\)")


def _evaluate(expression: str, values: dict[str, str],
              seen: tuple[str, ...] = ()) -> int:
    """Evaluate one constant expression against the other constants.

    Only integer literals, casts, parentheses and ``+ - * / << >> & |`` are
    accepted, so a file cannot smuggle an arbitrary expression past the
    checker.
    """
    def substitute(match: re.Match[str]) -> str:
        name = match.group(0)
        if name in seen:
            raise LayoutConstantError("%s refers to itself" % name)
        if name not in values:
            raise LayoutConstantError("%s is not a constant in this file" % name)
        return "(%d)" % _evaluate(values[name], values, seen + (name,))

    resolved = _C_CAST_RE.sub("", expression)
    resolved = _C_INTEGER_RE.sub(r"\1", resolved)
    resolved = _IDENTIFIER_RE.sub(substitute, resolved)
    try:
        tree = ast.parse(resolved.strip(), mode="eval")
    except SyntaxError as error:
        raise LayoutConstantError(
            "cannot parse %r: %s" % (expression.strip(), error)) from error
    return _evaluate_node(tree.body, expression)


def _evaluate_node(node: ast.AST, expression: str) -> int:
    if isinstance(node, ast.Constant) and isinstance(node.value, int):
        return node.value
    if isinstance(node, ast.UnaryOp) and isinstance(node.op, ast.USub):
        return -_evaluate_node(node.operand, expression)
    if isinstance(node, ast.UnaryOp) and isinstance(node.op, ast.UAdd):
        return _evaluate_node(node.operand, expression)
    if isinstance(node, ast.BinOp):
        left = _evaluate_node(node.left, expression)
        right = _evaluate_node(node.right, expression)
        binary = {
            ast.Add: lambda: left + right,
            ast.Sub: lambda: left - right,
            ast.Mult: lambda: left * right,
            ast.FloorDiv: lambda: left // right,
            ast.LShift: lambda: left << right,
            ast.RShift: lambda: left >> right,
            ast.BitAnd: lambda: left & right,
            ast.BitOr: lambda: left | right,
        }.get(type(node.op))
        if binary is not None:
            return binary()
    raise LayoutConstantError(
        "unsupported expression %r" % expression.strip())


_C_DEFINE_RE = re.compile(
    r"^[ \t]*#[ \t]*define[ \t]+([A-Za-z_]\w*)[ \t]+(.+?)[ \t]*$", re.M)
_C_CONSTEXPR_RE = re.compile(
    r"\bconstexpr\s+[A-Za-z_][\w:]*\s+([A-Za-z_]\w*)\s*=\s*([^;]+);")
_PY_ASSIGN_RE = re.compile(
    r"^([A-Z][A-Z0-9_]*)[ \t]*=[ \t]*([^\n#]+?)[ \t]*$", re.M)
_A251_EQU_RE = re.compile(
    r"^[ \t]*([A-Za-z_]\w*)[ \t]+EQU[ \t]+([0-9A-Fa-f]+)H[ \t]*$", re.M | re.I)
_A251_CSEG_RE = re.compile(
    r"^[ \t]*CSEG[ \t]+AT[ \t]+([0-9A-Fa-f]+)H[ \t]*$", re.M | re.I)
_A251_VECTOR_RE = re.compile(
    r"^[ \t]*\?PR\?IV\?(\d+)[ \t]+SEGMENT[ \t]+CODE[ \t]+AT[ \t]+"
    r"([0-9A-Fa-f]+)H[ \t]*$", re.M | re.I)
# The hardware spacing of the interrupt slots: vector n at CODE_BANK + 3 + 8n.
VECTOR_STRIDE = 8


def _c_defines(path: Path) -> dict[str, str]:
    text = _strip_c_comments(_read(path)).replace("\\\n", " ")
    return {match.group(1): match.group(2)
            for match in _C_DEFINE_RE.finditer(text)}


def _c_constexpr(path: Path) -> dict[str, str]:
    text = _strip_c_comments(_read(path))
    return {match.group(1): match.group(2) for match in
            _C_CONSTEXPR_RE.finditer(text)}


def _python_constants(path: Path) -> dict[str, str]:
    return {match.group(1): match.group(2)
            for match in _PY_ASSIGN_RE.finditer(_read(path))}


def _a251_equates(path: Path) -> dict[str, str]:
    return {match.group(1).upper(): "0x" + match.group(2)
            for match in _A251_EQU_RE.finditer(_read(path))}


def _a251_reset_offset(path: Path) -> dict[str, str]:
    """Return the offset of the ``CSEG AT`` that owns the ``?C?STARTUP`` label.

    START251.A51 also carries a ``CSEG AT 0FFF8H`` for the off-chip config
    bytes, guarded by ``CONFIGB`` and never assembled in this tree.  Anchoring
    on the label below the directive is what distinguishes the reset vector from
    that inactive block without re-implementing the assembler's conditionals.
    """
    lines = _read(path).splitlines()
    found: list[int] = []
    for index, line in enumerate(lines):
        match = _A251_CSEG_RE.match(line)
        if match is None:
            continue
        following = "\n".join(lines[index + 1:index + 3])
        if "?C?STARTUP" in following:
            found.append(int(match.group(1), 16))
    if len(found) != 1:
        raise LayoutConstantError(
            "%s has %d CSEG AT directives above ?C?STARTUP, expected exactly 1"
            % (path, len(found)))
    return {"CSEG_AT": "0x%X" % found[0]}


def _a251_vector_base(path: Path) -> dict[str, str]:
    """Return the bank offset of slot 0 of the interrupt vector table.

    ``bootapp_vectors.a51`` declares every slot as ``?PR?IV?<n> SEGMENT CODE AT
    <address>H``, and the hardware fetches slot n at ``APP_ORIGIN + 3 + 8n``.
    The operand of slot 0 minus its three-byte LJMP slot and the code bank is
    therefore the application origin as a bank offset.  The numbering and the
    stride are checked as well: a table with a hole, or with one moved slot, has
    no base that means anything.
    """
    slots = [(int(match.group(1)), int(match.group(2), 16))
             for match in _A251_VECTOR_RE.finditer(_read(path))]
    if not slots:
        raise LayoutConstantError(
            "%s declares no ?PR?IV?n SEGMENT CODE AT slot" % path)
    numbers = [number for number, _address in slots]
    if numbers != list(range(len(numbers))):
        raise LayoutConstantError(
            "%s declares slots %s, expected 0..%d with no gap"
            % (path, numbers, len(numbers) - 1))
    base = slots[0][1] - 3 - CODE_BANK
    for number, address in slots:
        expected = CODE_BANK + 3 + base + VECTOR_STRIDE * number
        if address != expected:
            raise LayoutConstantError(
                "slot %d at 0x%06X, expected 0x%06X (%d-byte stride from "
                "0x%06X)" % (number, address, expected, VECTOR_STRIDE,
                             CODE_BANK + 3 + base))
    return {"VECTOR_BASE": "0x%X" % base}


def _load(reader, path: Path, source: str) -> tuple[dict[str, str], str]:
    """Read one constant source; a failure is recorded, never raised."""
    try:
        return reader(path), ""
    except LayoutConstantError as error:
        return {}, "%s: %s" % (source, error)


def _value(values: dict[str, str], error: str, path: Path,
           name: str) -> int:
    if error:
        raise LayoutConstantError(error)
    if name not in values:
        raise LayoutConstantError("%s does not define %s" % (path, name))
    return _evaluate(values[name], values)


def check_layout_constants(repo: str | Path = REPO,
                           fc: str | Path | None = None,
                           uploader: str | Path | None = None,
                           bootapp_vectors: str | Path | None = None,
                           bootapp_startup: str | Path | None = None,
                           layout_include: str | Path | None = None,
                           manifest_tool: str | Path | None = None,
                           protocol_header: str | Path | None = None,
                           settings_header: str | Path | None = None
                           ) -> list[Check]:
    """Compare every hard-coded copy of the layout against the header.

    The optional ``bootapp_vectors``, ``bootapp_startup``, ``layout_include``,
    ``manifest_tool``, ``protocol_header`` and ``settings_header`` arguments
    exist so the negative tests can point one source at a mutated copy; the
    partner repositories are read through ``fc`` and ``uploader``, which are
    repository roots.
    """
    root = Path(repo)
    paths = {
        "header": Path(protocol_header) if protocol_header
        else root / PROTOCOL_HEADER,
        "manifest": Path(manifest_tool) if manifest_tool
        else root / MANIFEST_TOOL,
        "targets": Path(settings_header) if settings_header
        else root / SETTINGS_HEADER,
        "layout": Path(layout_include) if layout_include
        else root / LAYOUT_INCLUDE,
        "startup": Path(bootapp_startup) if bootapp_startup
        else root / BOOTAPP_STARTUP,
        "vectors": Path(bootapp_vectors) if bootapp_vectors
        else root / BOOTAPP_VECTORS,
    }
    if fc is not None:
        paths["fc"] = Path(fc) / FC_UPDATE_SESSION
    if uploader is not None:
        paths["uploader"] = Path(uploader) / UPLOADER_SCRIPT

    readers = {
        "header": _c_defines,
        "manifest": _python_constants,
        "targets": _c_defines,
        "layout": _a251_equates,
        "startup": _a251_reset_offset,
        "vectors": _a251_vector_base,
        "fc": _c_constexpr,
        "uploader": _python_constants,
    }
    loaded = {name: _load(readers[name], path, name)
              for name, path in paths.items()}
    values = {name: loaded[name][0] for name in loaded}
    errors = {name: loaded[name][1] for name in loaded}

    def header(name: str) -> int:
        return _value(values["header"], errors["header"], paths["header"], name)

    results: list[Check] = []

    def record(check_id: str, description: str, run) -> None:
        try:
            detail = run()
            results.append(Check(check_id, description, True, detail))
        except LayoutConstantError as error:
            results.append(Check(check_id, description, False, str(error)))

    def required_constants() -> str:
        missing = []
        for name in HEADER_CONSTANTS:
            try:
                header(name)
            except LayoutConstantError as error:
                missing.append(str(error))
        if missing:
            raise LayoutConstantError("; ".join(missing))
        return "%d constants readable (origin=0x%06X limit=0x%06X)" % (
            len(HEADER_CONSTANTS), header("ESCUPDATE_APP_ORIGIN"),
            header("ESCUPDATE_APP_LIMIT"))

    def window_is_derived() -> str:
        origin = header("ESCUPDATE_APP_ORIGIN")
        limit = header("ESCUPDATE_APP_LIMIT")
        declared = header("ESCUPDATE_MAX_IMAGE_BYTES")
        if declared != limit - origin:
            raise LayoutConstantError(
                "ESCUPDATE_MAX_IMAGE_BYTES is 0x%X but limit - origin is 0x%X"
                % (declared, limit - origin))
        return "0x%X == 0x%06X - 0x%06X" % (declared, limit, origin)

    def floor_is_identity_end() -> str:
        offset = header("ESCUPDATE_IDENTITY_OFFSET")
        length = header("ESCUPDATE_IDENTITY_LEN")
        declared = header("ESCUPDATE_IMAGE_MIN_BYTES")
        if declared != offset + length:
            raise LayoutConstantError(
                "ESCUPDATE_IMAGE_MIN_BYTES is 0x%X but identity end is 0x%X"
                % (declared, offset + length))
        return "0x%X == 0x%X + 0x%X" % (declared, offset, length)

    def manifest_commit_is_last() -> str:
        length = header("ESCUPDATE_MANIFEST_LEN")
        offset = header("ESCUPDATE_MANIFEST_COMMIT_OFFSET")
        width = header("ESCUPDATE_MANIFEST_COMMIT_BYTES")
        if offset + width != length:
            raise LayoutConstantError(
                "manifest commit field ends at 0x%X but ESCUPDATE_MANIFEST_LEN "
                "is 0x%X" % (offset + width, length))
        return "commit 0x%X+0x%X == len 0x%X" % (offset, width, length)

    def abis_are_distinct() -> str:
        manifest_abi = header("ESCUPDATE_MANIFEST_ABI")
        image_abi = header("ESCUPDATE_IMAGE_ABI")
        if manifest_abi == image_abi:
            raise LayoutConstantError(
                "ESCUPDATE_MANIFEST_ABI and ESCUPDATE_IMAGE_ABI are both %d, but "
                "they are separate contracts: a 16-byte identity record and a "
                "24-byte manifest would share a version" % manifest_abi)
        return "manifest ABI %d != image ABI %d" % (manifest_abi, image_abi)

    record("LAY-01",
           "the protocol header defines every layout constant",
           required_constants)
    record("LAY-02",
           "ESCUPDATE_MAX_IMAGE_BYTES is the APP_ORIGIN..APP_LIMIT window",
           window_is_derived)
    record("LAY-03",
           "ESCUPDATE_IMAGE_MIN_BYTES is the end of the identity record",
           floor_is_identity_end)
    record("LAY-04",
           "ESCUPDATE_MANIFEST_LEN covers the commit field",
           manifest_commit_is_last)
    record("LAY-05",
           "manifest ABI and image ABI stay separate contract versions",
           abis_are_distinct)

    for comparison in COMPARISONS:
        source = comparison.source
        if source not in paths:
            continue
        record(
            comparison.check_id,
            comparison.description,
            _comparison_check(comparison, values, errors, paths, header))

    return results


def _comparison_check(comparison: Comparison, values, errors, paths, header):
    """Build the closure that compares one file's constant with its authority."""
    def expectation() -> tuple[int, str]:
        source, name = comparison.expected
        if source == "bank":
            return CODE_BANK, "the code bank"
        return (_value(values[source], errors[source], paths[source], name),
                "%s %s" % (source, name))

    def run() -> str:
        expected, authority = expectation()
        relative = comparison.relative_to_bank
        if relative:
            expected -= CODE_BANK
        actual = _value(values[comparison.source], errors[comparison.source],
                        paths[comparison.source], comparison.constant)
        if actual != expected:
            raise LayoutConstantError(
                "%s 0x%X but %s is 0x%X%s"
                % (comparison.constant, actual, authority, expected,
                   " (application origin - 0xFF0000)" if relative else ""))
        return "%s 0x%X == %s 0x%X%s" % (
            comparison.constant, actual, authority, expected,
            " (bank offset)" if relative else "")
    return run


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--fc", help="flight-controller repository root "
                                     "(enables the LAY-11..LAY-14 checks)")
    parser.add_argument("--uploader", help="uploader repository root "
                                           "(enables the LAY-15..LAY-20 checks)")
    args = parser.parse_args(argv)

    results = check_layout_constants(fc=args.fc, uploader=args.uploader)
    width = max(len(item.check_id) for item in results)
    for item in results:
        print("%-*s  %-4s  %s" % (width, item.check_id, item.status,
                                  item.description))
        if item.detail:
            print("%s  %s" % (" " * width, item.detail))

    if args.fc is None:
        print("\nFC checks LAY-11..LAY-14 skipped: pass --fc <ardupilot root>.")
    if args.uploader is None:
        print("Uploader checks LAY-15..LAY-20 skipped: pass --uploader <root>.")

    failures = sum(1 for item in results if not item.ok)
    expected = len(COMPARISONS) + 5
    print("\n%d/%d checks run, %d failure(s)"
          % (len(results), expected, failures))
    print("Static layout evidence only; no build, flash or hardware action.")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
