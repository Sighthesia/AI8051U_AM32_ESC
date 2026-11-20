#!/usr/bin/env python3
"""Static checks for the separate BootApp Keil profile and its build evidence.

This is a host-only validator.  It never builds, flashes or opens a port.  The
BootApp profile is experimental and non-deployable while the Task 1 settings
gate is open; passing these checks is not an authorization to install it.

The checks cover two different questions:

* ``validate_projects`` reads the BootApp and DirectApp ``.uvproj`` files and
  proves that the configurations are separate: BootApp uses ``INTVECTOR`` and
  the app code base, DirectApp keeps its original ``0xFF0000`` origin and
  ``0xFFF800-0xFFFFFF`` reserve.  It also requires the BootApp-local
  ``START251.A51`` assembly source (reset at ``CSEG AT 1000H``) instead of the
  toolchain library startup.
* ``validate_artifacts`` reads an optional BootApp HEX/map pair produced by the
  documented no-flash UV4 build.  The HEX is parsed by the existing Task 2a
  ``image_manifest.validate_bootapp_hex``; this module does not implement a
  second Intel HEX parser.

The map checks require the reset section at ``0xFF1000``, the relocated
interrupt vectors at ``0xFF100B`` and above, and the application below the
manifest page.  A stale reset section below ``0xFF1000`` is a failure.
"""

from __future__ import annotations

from dataclasses import dataclass
import os
import re
import sys
import xml.etree.ElementTree as ET

HERE = os.path.dirname(os.path.abspath(__file__))
FW = os.path.dirname(os.path.dirname(HERE))       # firmware/
REPO = os.path.dirname(FW)                        # repository root

BOOTAPP_DIR = os.path.join(FW, "BootApp")
BOOTAPP_PROJ = os.path.join(BOOTAPP_DIR, "AI8051U_BootApp.uvproj")
BOOTAPP_STARTUP = os.path.join(BOOTAPP_DIR, "START251.A51")
BOOTAPP_HEX = os.path.join(BOOTAPP_DIR, "Objects", "BootApp", "AI8051U_BootApp.hex")
BOOTAPP_MAP = os.path.join(BOOTAPP_DIR, "Listings", "BootApp", "AI8051U_BootApp.map")
DIRECTAPP_PROJ = os.path.join(FW, "DirectApp", "AI8051U_DirectApp.uvproj")

APP_ORIGIN = 0x00FF1000
APP_LIMIT = 0x00FFF600
PROTECTED_ORIGIN = 0x00FFF600
PROTECTED_LIMIT = 0x01000000
VECTOR_OFFSET = 0x1000
VECTOR_INTERVAL = 8

sys.path.insert(0, os.path.join(FW, "DirectApp", "tools"))
from image_manifest import ImageValidationError, validate_bootapp_hex  # noqa: E402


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


def _read(path: str) -> str:
    with open(path, encoding="utf-8", errors="replace") as handle:
        return handle.read()


def _parse(path: str) -> ET.Element:
    return ET.parse(path).getroot()


def _text(node: ET.Element, tag: str) -> str:
    found = node.find(".//" + tag)
    return (found.text or "").strip() if found is not None else ""


def _single_target(root: ET.Element) -> ET.Element | None:
    targets = root.findall("Targets/Target")
    return targets[0] if len(targets) == 1 else None


def _normalise_hex(value: str) -> str:
    return value.strip().upper().replace(" ", "")


def _parse_ranges(value: str) -> list[tuple[int, int]]:
    """Parse an L251 RESERVE string such as ``0xFFF600-0xFFFFFF``."""
    ranges: list[tuple[int, int]] = []
    for part in value.split(","):
        piece = _normalise_hex(part)
        if not piece:
            continue
        match = re.fullmatch(r"0X([0-9A-F]+)-0X([0-9A-F]+)", piece)
        if not match:
            raise ValueError("unsupported reserve range %r" % part.strip())
        start = int(match.group(1), 16)
        end = int(match.group(2), 16)
        if start > end:
            raise ValueError("reversed reserve range %r" % part.strip())
        ranges.append((start, end))
    return ranges


def _covers(ranges: list[tuple[int, int]], start: int, end: int) -> bool:
    """Return True when the inclusive ranges cover every byte in [start, end)."""
    cursor = start
    for range_start, range_end in sorted(ranges):
        if range_end < cursor:
            continue
        if range_start > cursor:
            return False
        cursor = max(cursor, range_end + 1)
        if cursor >= end:
            return True
    return cursor >= end


def _c251_controls(target: ET.Element) -> list[str]:
    return [node.text or "" for node in target.iter("MiscControls")]


def _all_user_program_fields(target: ET.Element) -> list[tuple[str, str]]:
    fields: list[tuple[str, str]] = []
    for section in ("BeforeCompile", "BeforeMake", "AfterMake"):
        node = target.find(".//" + section)
        if node is None:
            continue
        for child in node:
            fields.append((section + "/" + child.tag, (child.text or "").strip()))
    return fields


def check_bootapp_project(path: str = BOOTAPP_PROJ,
                          startup_path: str = BOOTAPP_STARTUP) -> list[Check]:
    """Check the BootApp profile alone; ``path`` may point to a temp copy."""
    results: list[Check] = []
    if not os.path.isfile(path):
        return [Check("BP-01", "BootApp project present", False, path)]

    try:
        root = _parse(path)
    except ET.ParseError as error:
        return [Check("BP-01", "BootApp project is valid XML", False, str(error))]
    results.append(Check("BP-01", "BootApp project is valid XML", True,
                         os.path.relpath(path, REPO)))

    target = _single_target(root)
    if target is None:
        return results + [Check("BP-02", "exactly one BootApp target", False,
                                "expected one Target element")]
    name = _text(target, "TargetName")
    results.append(Check("BP-02", "target is named BootApp", name == "BootApp", name))

    cpu = _text(target, "Cpu")
    results.append(Check(
        "BP-03",
        "IROM origin remains 0xFF0000 and clock remains 40 MHz",
        "IROM(0xFF0000-0xFFFFFF)" in cpu and "CLOCK(40000000)" in cpu,
        cpu or "missing <Cpu>",
    ))

    create_hex = _text(target, "CreateHexFile")
    hex_format = _text(target, "HexFormatSelection")
    output_name = _text(target, "OutputName")
    results.append(Check(
        "BP-04",
        "HEX-386 generation is enabled with the BootApp output name",
        create_hex == "1" and hex_format == "0" and output_name == "AI8051U_BootApp",
        "CreateHexFile=%s HexFormatSelection=%s OutputName=%s"
        % (create_hex, hex_format, output_name),
    ))

    controls = " ".join(_c251_controls(target))
    results.append(Check(
        "BP-05",
        "C251 INTVECTOR(0x1000) relocates the interrupt table",
        re.search(r"\bINTVECTOR\s*\(\s*0x1000\s*\)", controls, re.I) is not None,
        controls or "no C251 MiscControls",
    ))

    code_base = _normalise_hex(_text(target, "CodeBaseAddress"))
    results.append(Check(
        "BP-06",
        "C251 application code base is 0xFF1000",
        code_base == "0XFF1000",
        code_base or "missing <CodeBaseAddress>",
    ))

    reserve_text = _text(target, "ReserveString")
    try:
        ranges = _parse_ranges(reserve_text)
        reserve_ok = (
            _covers(ranges, 0x00FF0000, APP_ORIGIN)
            and _covers(ranges, PROTECTED_ORIGIN, PROTECTED_LIMIT)
        )
        reserve_detail = reserve_text
    except ValueError as error:
        reserve_ok = False
        reserve_detail = "%s: %s" % (reserve_text or "missing", error)
    results.append(Check(
        "BP-07",
        "L251 reserve covers [0xFF0000,0xFF1000) and [0xFFF600,0x1000000)",
        reserve_ok,
        reserve_detail,
    ))

    output_dir = _text(target, "OutputDirectory")
    listing_dir = _text(target, "ListingPath")
    results.append(Check(
        "BP-08",
        "output and listings stay in BootApp-specific directories",
        output_dir.replace("/", "\\").lower() == ".\\objects\\bootapp\\"
        and listing_dir.replace("/", "\\").lower() == ".\\listings\\bootapp\\",
        "OutputDirectory=%s ListingPath=%s" % (output_dir, listing_dir),
    ))

    paths = [(node.text or "").strip() for node in target.iter("FilePath")]
    missing = []
    outside = []
    for item in paths:
        if not item:
            continue
        resolved = os.path.normpath(os.path.join(BOOTAPP_DIR, item.replace("\\", os.sep)))
        if not os.path.isfile(resolved):
            missing.append(item)
        elif os.path.commonpath([FW, resolved]) != FW:
            outside.append(item)
    results.append(Check(
        "BP-09",
        "every referenced source/library exists below firmware/",
        not missing and not outside,
        ("missing: %s; " % "; ".join(missing[:5]) if missing else "")
        + ("outside: %s" % "; ".join(outside[:5]) if outside else "")
        or "%d files" % len(paths),
    ))

    # The profile must not contain a BootApp runtime that does not exist yet.
    # Referencing only existing application sources keeps the profile honest
    # about the fact that the current application still inherits DirectApp.
    bootapp_sources = [p for p in paths if "bootapp" in p.lower()]
    results.append(Check(
        "BP-10",
        "no missing BootApp-specific source is referenced",
        not bootapp_sources,
        "; ".join(bootapp_sources),
    ))

    user_fields = _all_user_program_fields(target)
    bad_fields = [name for name, value in user_fields if value not in ("", "0")]
    results.append(Check(
        "BP-11",
        "pre-build, pre-make and after-make user programs are disabled",
        not bad_fields,
        "; ".join(bad_fields),
    ))

    flash_spec = _text(target, "FlashUtilSpec")
    flash_dll = _text(target, "FlashDriverDll")
    use_external = _text(target, "UseExternalTool")
    run_independent = _text(target, "RunIndependent")
    results.append(Check(
        "BP-12",
        "no flash driver or external programming tool is configured",
        not flash_spec and not flash_dll
        and use_external == "0" and run_independent == "0",
        "FlashUtilSpec=%r FlashDriverDll=%r UseExternalTool=%s RunIndependent=%s"
        % (flash_spec, flash_dll, use_external, run_independent),
    ))

    use_target = _text(target, "UseTarget")
    update_flash = _text(target, "UpdateFlashBeforeDebugging")
    results.append(Check(
        "BP-13",
        "target debug hardware and flash-before-debugging are disabled",
        use_target == "0" and update_flash == "0",
        "UseTarget=%s UpdateFlashBeforeDebugging=%s" % (use_target, update_flash),
    ))

    startup_files = []
    for file_node in target.iter("File"):
        file_path = _text(file_node, "FilePath")
        if os.path.basename(file_path.replace("\\", "/")).upper() != "START251.A51":
            continue
        startup_files.append((file_path, _text(file_node, "FileType")))
    startup_reference_ok = False
    startup_detail = "no START251.A51 file entry"
    if len(startup_files) == 1:
        file_path, file_type = startup_files[0]
        resolved = os.path.normpath(
            os.path.join(BOOTAPP_DIR, file_path.replace("\\", os.sep))
        )
        startup_reference_ok = (
            file_path.replace("\\", "/") == "START251.A51"
            and file_type == "2"
            and resolved == BOOTAPP_STARTUP
        )
        startup_detail = "FilePath=%s FileType=%s resolved=%s" % (
            file_path, file_type, os.path.relpath(resolved, REPO))
    elif startup_files:
        startup_detail = "duplicate entries: %s" % "; ".join(
            "%s (type %s)" % item for item in startup_files)
    results.append(Check(
        "BP-14",
        "project references the BootApp-local START251.A51 as an assembly source",
        startup_reference_ok,
        startup_detail,
    ))

    if not os.path.isfile(startup_path):
        results.append(Check(
            "BP-15",
            "local START251.A51 keeps the Keil provenance and reset at 1000H",
            False,
            "missing %s" % os.path.relpath(startup_path, REPO),
        ))
    else:
        startup_text = _read(startup_path)
        cseg_at = [
            match.group(1).upper()
            for match in re.finditer(
                r"^[ \t]*CSEG[ \t]+AT[ \t]+([0-9A-F]+)H[ \t]*$",
                startup_text,
                re.M | re.I,
            )
        ]
        provenance_ok = (
            "C251 Compiler package" in startup_text
            and "Copyright KEIL ELEKTRONIK" in startup_text
            and "not copied from ref/" in startup_text
        )
        reset_ok = cseg_at.count("1000") == 1 and "0" not in cseg_at
        results.append(Check(
            "BP-15",
            "local START251.A51 keeps the Keil provenance and reset at 1000H",
            provenance_ok and reset_ok,
            "CSEG AT=%s provenance=%s"
            % (", ".join("0x%s" % value for value in cseg_at) or "none",
               "ok" if provenance_ok else "missing template header note"),
        ))
    return results


def check_directapp_project(path: str = DIRECTAPP_PROJ) -> list[Check]:
    """Prove the original DirectApp profile was not turned into a BootApp."""
    results: list[Check] = []
    if not os.path.isfile(path):
        return [Check("DP-01", "DirectApp project present", False, path)]
    try:
        root = _parse(path)
    except ET.ParseError as error:
        return [Check("DP-01", "DirectApp project is valid XML", False, str(error))]
    results.append(Check("DP-01", "DirectApp project is valid XML", True,
                         os.path.relpath(path, REPO)))

    targets = root.findall("Targets/Target")
    cpu = " ".join(_text(target, "Cpu") for target in targets)
    results.append(Check(
        "DP-02",
        "DirectApp IROM still starts at 0xFF0000",
        "IROM(0xFF0000-0xFFFFFF)" in cpu,
        cpu or "missing <Cpu>",
    ))

    raw = _read(path)
    results.append(Check(
        "DP-03",
        "DirectApp has no INTVECTOR or 0xFF1000 relocation",
        "INTVECTOR" not in raw.upper() and "0XFF1000" not in raw.upper(),
        "found INTVECTOR or 0xFF1000" if "INTVECTOR" in raw.upper()
        or "0XFF1000" in raw.upper() else "",
    ))

    reserves = [_normalise_hex(_text(target, "ReserveString")) for target in targets]
    results.append(Check(
        "DP-04",
        "DirectApp keeps its original 0xFFF800-0xFFFFFF reserve",
        bool(reserves) and all(value == "0XFFF800-0XFFFFFF" for value in reserves),
        ", ".join(reserves) or "missing <ReserveString>",
    ))
    return results


def _parse_map_segments(text: str) -> list[tuple[int, int, str]]:
    """Return ``(start, end, symbol)`` for code sections in an L251 map."""
    segments: list[tuple[int, int, str]] = []
    pattern = re.compile(
        r"^\s*([0-9A-F]{6,8})H\s+([0-9A-F]{6,8})H\s+[0-9A-F]+H\s+.*?"
        r"(?:\bCODE\b|\bHCONST\b)\s+(\S+)\s*$"
    )
    for line in text.splitlines():
        match = pattern.match(line)
        if not match:
            continue
        start = int(match.group(1), 16)
        end = int(match.group(2), 16)
        symbol = match.group(3)
        if "RESERVED" in line or "GAP" in line:
            continue
        segments.append((start, end, symbol))
    return segments


def check_bootapp_artifacts(hex_path: str = BOOTAPP_HEX,
                            map_path: str = BOOTAPP_MAP) -> list[Check]:
    """Validate optional no-flash build evidence with the Task 2a parser."""
    results: list[Check] = []

    if not os.path.isfile(hex_path):
        results.append(Check("BH-01", "BootApp HEX artifact present", False,
                             "no %s; run the documented no-flash UV4 build"
                             % os.path.relpath(hex_path, REPO)))
    else:
        try:
            image = validate_bootapp_hex(hex_path)
            results.append(Check(
                "BH-01",
                "BootApp HEX passes image_manifest.validate_bootapp_hex",
                True,
                "entry=0x%06X bytes=%d sha256=%s"
                % (image.entry_address, len(image.image_bytes), image.raw_sha256),
            ))
        except (ImageValidationError, OSError) as error:
            results.append(Check(
                "BH-01",
                "BootApp HEX passes image_manifest.validate_bootapp_hex",
                False,
                str(error),
            ))

    if not os.path.isfile(map_path):
        results.append(Check("BH-02", "BootApp map artifact present", False,
                             "no %s" % os.path.relpath(map_path, REPO)))
        return results

    text = _read(map_path)
    segments = _parse_map_segments(text)
    results.append(Check("BH-02", "BootApp map contains code sections",
                         bool(segments), "%d sections" % len(segments)))

    startup = [item for item in segments if "?CO?START251" in item[2].upper()]
    startup_below = [item for item in startup if item[0] < APP_ORIGIN]
    results.append(Check(
        "BH-03",
        "reset/startup module is not linked below 0xFF1000",
        bool(startup) and not startup_below,
        "; ".join("0x%06X-0x%06X %s" % item for item in startup) or "no start251 section",
    ))

    app_sections = [item for item in segments if item[0] >= APP_ORIGIN]
    highest = max((item[1] for item in app_sections), default=0)
    results.append(Check(
        "BH-04",
        "linked application ends below the manifest page 0xFFF600",
        bool(app_sections) and highest < APP_LIMIT,
        "highest section end=0x%06X" % highest if highest else "no app section",
    ))

    vector_rows = [
        item for item in segments if re.search(r"\?PR\?IV\?\d+", item[2], re.I)
    ]
    invalid_vectors = []
    for start, _end, symbol in vector_rows:
        number = int(re.search(r"\?PR\?IV\?(\d+)", symbol, re.I).group(1))
        # INTVECTOR(0x1000) is relative to the 0xFF0000 bank base.
        expected = 0x00FF0000 + VECTOR_OFFSET + number * VECTOR_INTERVAL + 3
        if start != expected or start < APP_ORIGIN:
            invalid_vectors.append("%s at 0x%06X (expected 0x%06X)"
                                   % (symbol, start, expected))
    results.append(Check(
        "BH-05",
        "interrupt vectors use INTVECTOR(0x1000), none below 0xFF1000",
        bool(vector_rows) and not invalid_vectors,
        "; ".join(invalid_vectors)
        or ", ".join("0x%06X %s" % (item[0], item[2]) for item in vector_rows)
        or "no ?PR?IV? sections",
    ))

    reset_rows = [
        item for item in startup
        if item[0] == APP_ORIGIN and item[1] == APP_ORIGIN + 2
    ]
    results.append(Check(
        "BH-06",
        "custom START251 reset section is linked at 0xFF1000",
        len(reset_rows) == 1,
        "; ".join("0x%06X-0x%06X %s" % item for item in reset_rows)
        or "; ".join("0x%06X-0x%06X %s" % item for item in startup)
        or "no ?CO?START251 section",
    ))

    local_startup = re.search(r"START251\.OBJ\s+\(\?C_START\)", text, re.I)
    library_startup = re.search(r"C2SXS\.LIB\s+\(\?C_START\)", text, re.I)
    results.append(Check(
        "BH-07",
        "map links the local START251 object, not the C2SXS library startup",
        bool(local_startup) and not library_startup,
        "local=%s library=%s"
        % ("yes" if local_startup else "no",
           "yes" if library_startup else "no"),
    ))
    return results


def validate_projects(bootapp_path: str = BOOTAPP_PROJ,
                      directapp_path: str = DIRECTAPP_PROJ) -> list[Check]:
    return check_bootapp_project(bootapp_path) + check_directapp_project(directapp_path)


def main(argv: list[str] | None = None) -> int:
    import argparse

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--static-only", action="store_true",
                        help="skip the optional BootApp HEX/map artifact checks")
    args = parser.parse_args(argv)

    results = validate_projects()
    if not args.static_only:
        results += check_bootapp_artifacts()

    width = max(len(item.check_id) for item in results)
    for item in results:
        line = "%-*s  %-4s  %s" % (width, item.check_id, item.status, item.description)
        if item.detail and not item.ok:
            line += "\n%s  %s" % (" " * width, item.detail)
        print(line)

    failures = sum(1 for item in results if not item.ok)
    print("\n%d checks, %d failure(s)" % (len(results), failures))
    print("Static profile/artifact evidence only; no build, flash or hardware action.")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
