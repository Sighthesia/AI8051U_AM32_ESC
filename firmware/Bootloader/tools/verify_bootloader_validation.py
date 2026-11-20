#!/usr/bin/env python3
"""Static evidence checks for the non-deployable C251 bootloader validation build.

This tool never builds, flashes, opens a port or runs a debugger.  It has two
independent jobs:

* ``check_project`` inspects ``AI8051U_Bootloader.uvproj`` and the Bootloader
  source tree.  It proves that the target uses the toolchain default startup at
  ``0xFF0000``, reserves everything from ``0xFF1000`` upward, links only the
  four expected sources, and contains no transport, IAP, GPIO/PWM/UART, reset
  or jump path.  It also ties the 1 us timer assumption to the product's
  ``CPU_FREQUENCY_MHZ``/``TMR0_Init()`` configuration and to
  ``bootloader_validation.h``.
* ``check_artifacts`` parses the optional HEX/map pair from the documented UV4
  build.  Intel HEX records are decoded with the existing Task 2a
  ``image_manifest._parse_record`` (this module does not add a second HEX
  parser).  Every data byte must stay inside ``[0xFF0000, 0xFF1000)``; the
  reset LJMP must land on the linked ``?C_C51STARTUP``; and the map must show
  exactly the expected modules.  The app, manifest and settings ranges are
  therefore absent from both artifacts by construction.

Passing either half is not an authorization to flash or deploy the image.
"""

from __future__ import annotations

from dataclasses import dataclass
import hashlib
import os
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

HERE = os.path.dirname(os.path.abspath(__file__))
FW = os.path.dirname(os.path.dirname(HERE))       # firmware/
REPO = os.path.dirname(FW)                        # repository root

BOOTLOADER_DIR = os.path.join(FW, "Bootloader")
PROJECT = os.path.join(BOOTLOADER_DIR, "AI8051U_Bootloader.uvproj")
HEX = os.path.join(BOOTLOADER_DIR, "Objects", "Bootloader",
                   "AI8051U_Bootloader.hex")
MAP = os.path.join(BOOTLOADER_DIR, "Listings", "Bootloader",
                   "AI8051U_Bootloader.map")
LISTING = os.path.join(BOOTLOADER_DIR, "Listings", "Bootloader",
                       "bootloader_validation.lst")
TARGETS_H = os.path.join(FW, "Inc", "targets.h")
PERIPHERALS_C = os.path.join(FW, "Mcu", "8051u", "Src", "peripherals.c")

BOOT_ORIGIN = 0x00FF0000
BOOT_LIMIT = 0x00FF1000
APP_ORIGIN = 0x00FF1000
APP_LIMIT = 0x00FFF600
MANIFEST_START = 0x00FFF600
SETTINGS_START = 0x00FFF800
FLASH_END = 0x01000000

EXPECTED_SOURCES = {
    "Src\\bootloader_main.c",
    "Src\\bootloader_validation.c",
    "Src\\boot_window.c",
    "..\\Src\\escupdate_protocol.c",
}
EXPECTED_OBJECTS = {
    "bootloader_main.obj",
    "bootloader_validation.obj",
    "boot_window.obj",
    "escupdate_protocol.obj",
}
EXPECTED_LIBRARIES = {"c2sxs.lib"}

# Identifiers that would mean this validation loop had grown a feature it is
# not allowed to contain.  Comments are stripped before the scan.  The pure
# policy is allowed to define the typed session entry point; the validation
# loop and its hardware helpers must not call or expose it.
FORBIDDEN_IDENTIFIERS = (
    "IAP_CONTR", "IAP_DATA", "IAP_ADDRL", "IAP_ADDRH", "IAP_ADDRE",
    "IAP_TRIG", "IAP_TPS", "RSTFLAG", "SWRST",
    "UART1_Init", "UN_UART_Init", "telem_UART_Init",
    "PWMA", "PWMB", "gpio_mode_set", "GPIO_Init",
    "DRV_ENABLE", "DRV_NFAULT", "CHIPID",
)
FORBIDDEN_TRANSPORT = (
    "escupdate_session_accept", "boot_window_accept_message",
)

sys.path.insert(0, os.path.join(FW, "DirectApp", "tools"))
from image_manifest import ImageValidationError, _parse_record  # noqa: E402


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


def _normalise_path(value: str) -> str:
    return value.strip().replace("/", "\\")


def _parse_ranges(value: str) -> list[tuple[int, int]]:
    ranges: list[tuple[int, int]] = []
    for part in value.split(","):
        piece = part.strip().upper().replace(" ", "")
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


def _strip_c_comments(text: str) -> str:
    """Remove // and /* */ comments so a documentation mention is not code."""
    result: list[str] = []
    index = 0
    length = len(text)
    while index < length:
        if text.startswith("/*", index):
            end = text.find("*/", index + 2)
            index = length if end < 0 else end + 2
            result.append(" ")
        elif text.startswith("//", index):
            end = text.find("\n", index + 2)
            index = length if end < 0 else end + 2
            result.append(" ")
        elif text[index] == '"':
            result.append(text[index])
            index += 1
            while index < length:
                result.append(text[index])
                if text[index] == "\\" and index + 1 < length:
                    index += 1
                    result.append(text[index])
                elif text[index] == '"':
                    index += 1
                    break
                index += 1
        else:
            result.append(text[index])
            index += 1
    return "".join(result)


def _bootloader_sources() -> list[str]:
    paths: list[str] = []
    for directory in ("Src", "Inc"):
        full = os.path.join(BOOTLOADER_DIR, directory)
        paths.extend(
            os.path.join(full, name)
            for name in sorted(os.listdir(full))
            if name.endswith((".c", ".h"))
        )
    return paths


def _validation_sources() -> list[str]:
    """Sources authored for this increment; the pure policy is shared code."""
    return [
        os.path.join(BOOTLOADER_DIR, "Src", "bootloader_main.c"),
        os.path.join(BOOTLOADER_DIR, "Src", "bootloader_validation.c"),
        os.path.join(BOOTLOADER_DIR, "Inc", "bootloader_validation.h"),
    ]


def check_project(path: str = PROJECT) -> list[Check]:
    results: list[Check] = []
    if not os.path.isfile(path):
        return [Check("BL-01", "Bootloader project present", False, path)]

    try:
        root = _parse(path)
    except ET.ParseError as error:
        return [Check("BL-01", "Bootloader project is valid XML", False, str(error))]
    results.append(Check("BL-01", "Bootloader project is valid XML", True,
                         os.path.relpath(path, REPO)))

    target = _single_target(root)
    if target is None:
        return results + [Check("BL-02", "exactly one validation target",
                                False, "expected one Target element")]
    name = _text(target, "TargetName")
    results.append(Check("BL-02", "target is named BootloaderValidation",
                         name == "BootloaderValidation", name))

    cpu = _text(target, "Cpu")
    results.append(Check(
        "BL-03",
        "IROM origin is 0xFF0000 with the product's 40 MHz clock setting",
        "IROM(0xFF0000-0xFFFFFF)" in cpu and "CLOCK(40000000)" in cpu,
        cpu or "missing <Cpu>",
    ))

    paths = [_normalise_path(node.text or "") for node in target.iter("FilePath")]
    startup_file = _text(target, "StartupFile")
    asm_paths = [item for item in paths if item.upper().endswith((".A51", ".ASM"))]
    results.append(Check(
        "BL-04",
        "uses the toolchain default startup and links no local startup source",
        "STARTUP251.ASM" in startup_file.upper() and not asm_paths,
        "StartupFile=%r assembly=%s" % (startup_file, asm_paths or "none"),
    ))

    controls = " ".join(node.text or "" for node in target.iter("MiscControls"))
    code_base = _text(target, "CodeBaseAddress")
    banking = _text(target, "Use_Code_Banking")
    results.append(Check(
        "BL-05",
        "no INTVECTOR/relocated code base and no code banking",
        "INTVECTOR" not in controls.upper() and not code_base
        and banking == "0",
        "MiscControls=%r CodeBaseAddress=%r Use_Code_Banking=%s"
        % (controls, code_base, banking),
    ))
    results.append(Check(
        "BL-06",
        "C251 assembly listing is enabled for the far-read evidence",
        re.search(r"\bCODE\b", controls) is not None,
        controls or "no C251 MiscControls",
    ))

    reserve_text = _text(target, "ReserveString")
    try:
        ranges = _parse_ranges(reserve_text)
        reserve_ok = _covers(ranges, APP_ORIGIN, FLASH_END)
        reserve_detail = reserve_text
    except ValueError as error:
        reserve_ok = False
        reserve_detail = "%s: %s" % (reserve_text or "missing", error)
    results.append(Check(
        "BL-07",
        "L251 reserve covers the app, manifest and settings tail",
        reserve_ok,
        reserve_detail,
    ))

    output_name = _text(target, "OutputName")
    create_hex = _text(target, "CreateHexFile")
    hex_format = _text(target, "HexFormatSelection")
    output_dir = _text(target, "OutputDirectory")
    listing_dir = _text(target, "ListingPath")
    results.append(Check(
        "BL-08",
        "HEX output and object/listing directories are validation-specific",
        output_name == "AI8051U_Bootloader" and create_hex == "1"
        and hex_format == "0"
        and output_dir.replace("/", "\\").lower() == ".\\objects\\bootloader\\"
        and listing_dir.replace("/", "\\").lower() == ".\\listings\\bootloader\\",
        "OutputName=%s CreateHexFile=%s HexFormatSelection=%s dirs=%r/%r"
        % (output_name, create_hex, hex_format, output_dir, listing_dir),
    ))

    source_set = set(paths)
    missing = []
    outside = []
    for item in paths:
        if not item:
            continue
        resolved = os.path.normpath(
            os.path.join(BOOTLOADER_DIR, item.replace("\\", os.sep)))
        if not os.path.isfile(resolved):
            missing.append(item)
        elif os.path.commonpath([FW, resolved]) != FW:
            outside.append(item)
    results.append(Check(
        "BL-09",
        "project references exactly the four expected existing sources",
        source_set == EXPECTED_SOURCES and not missing and not outside,
        "extra=%s missing=%s outside=%s"
        % (sorted(source_set - EXPECTED_SOURCES) or "none",
           missing or "none", outside or "none"),
    ))

    user_fields: list[str] = []
    for section in ("BeforeCompile", "BeforeMake", "AfterMake"):
        node = target.find(".//" + section)
        if node is None:
            continue
        for child in node:
            value = (child.text or "").strip()
            if value not in ("", "0"):
                user_fields.append(section + "/" + child.tag)
    use_target = _text(target, "UseTarget")
    use_simulator = _text(target, "UseSimulator")
    update_flash = _text(target, "UpdateFlashBeforeDebugging")
    run_debug = _text(target, "RunDebugAfterBuild")
    flash_spec = _text(target, "FlashUtilSpec")
    flash_driver = _text(target, "FlashDriverDll")
    use_external = _text(target, "UseExternalTool")
    run_independent = _text(target, "RunIndependent")
    results.append(Check(
        "BL-10",
        "no target debug, flash-on-debug, external programmer or user program",
        use_target == "0" and use_simulator == "0"
        and update_flash == "0" and run_debug == "0"
        and not flash_spec and not flash_driver and use_external == "0"
        and run_independent == "0" and not user_fields,
        "UseTarget=%s UseSimulator=%s UpdateFlashBeforeDebugging=%s "
        "RunDebugAfterBuild=%s FlashUtilSpec=%r FlashDriverDll=%r "
        "UseExternalTool=%s RunIndependent=%s user_programs=%s"
        % (use_target, use_simulator, update_flash, run_debug, flash_spec,
           flash_driver, use_external, run_independent,
           user_fields or "none"),
    ))

    source_text = "\n".join(_read(item) for item in _bootloader_sources())
    code_text = _strip_c_comments(source_text)
    validation_text = "\n".join(_read(item) for item in _validation_sources())
    validation_code = _strip_c_comments(validation_text)
    found = [name for name in FORBIDDEN_IDENTIFIERS
             if re.search(r"\b" + re.escape(name) + r"\b", code_text)]
    found_transport = [name for name in FORBIDDEN_TRANSPORT
                       if re.search(r"\b" + re.escape(name) + r"\b",
                                    validation_code)]
    results.append(Check(
        "BL-11",
        "Bootloader sources contain no IAP, UART, PWM/GPIO or transport path",
        not found and not found_transport
        and re.search(r"\binterrupt\s+\d", code_text) is None
        and re.search(r"\bEA\s*=\s*1\b", code_text) is None,
        "hardware=%s transport=%s"
        % (found or "none", found_transport or "none"),
    ))

    header = _read(os.path.join(BOOTLOADER_DIR, "Inc",
                                "bootloader_validation.h"))
    header_hz = re.search(
        r"#define\s+BOOTLOADER_CPU_FREQUENCY_MHZ\s+(\d+)u", header)
    targets = _read(TARGETS_H)
    target_hz = re.search(r"#define\s+CPU_FREQUENCY_MHZ\s+(\d+)", targets)
    periph = _read(PERIPHERALS_C)
    prescaler = re.search(r"TM0PS\s*=\s*CPU_FREQUENCY_MHZ\s*-\s*1\s*;",
                          periph)
    source_prescaler = re.search(
        r"TM0PS\s*=\s*\(uint8_t\)BOOTLOADER_TIMER_PRESCALER\s*;",
        _strip_c_comments(_read(os.path.join(BOOTLOADER_DIR, "Src",
                                             "bootloader_validation.c"))))
    results.append(Check(
        "BL-12",
        "1 us tick assumption matches the product TMR0 configuration",
        bool(header_hz) and bool(target_hz) and bool(prescaler)
        and bool(source_prescaler)
        and header_hz.group(1) == target_hz.group(1) == "40",
        "header=%s targets=%s peripherals=%s source=%s"
        % (header_hz.group(1) if header_hz else "missing",
           target_hz.group(1) if target_hz else "missing",
           "found" if prescaler else "missing",
           "found" if source_prescaler else "missing"),
    ))

    main_code = _strip_c_comments(_read(os.path.join(BOOTLOADER_DIR, "Src",
                                                     "bootloader_main.c")))
    results.append(Check(
        "BL-13",
        "main polls the policy with a bounded diagnostic loop only",
        "boot_window_init" in main_code and "boot_window_poll" in main_code
        and "BOOTLOADER_POLL_SAMPLE_LIMIT" in main_code
        and "bootloader_flash_read" in main_code
        and "boot_window_accept_message" not in main_code
        and "for (;;)" in main_code,
        "init/poll/read/bound/terminal-loop must all be present",
    ))
    return results


@dataclass(frozen=True)
class MapSegment:
    start: int
    end: int
    symbol: str


def _parse_map_segments(text: str) -> list[MapSegment]:
    pattern = re.compile(
        r"^\s*([0-9A-F]{6,8})H\s+([0-9A-F]{6,8})H\s+[0-9A-F]+H\s+.*?"
        r"(?:\bCODE\b|\bHCONST\b)\s+(\S+)\s*$"
    )
    segments: list[MapSegment] = []
    for line in text.splitlines():
        if "RESERVED" in line or "**GAP**" in line:
            continue
        match = pattern.match(line)
        if match:
            segments.append(MapSegment(int(match.group(1), 16),
                                       int(match.group(2), 16),
                                       match.group(3)))
    return segments


def _parse_hex(path: str) -> tuple[dict[int, int], str]:
    raw = Path(path).read_bytes()
    digest = hashlib.sha256(raw).hexdigest()
    try:
        text = raw.decode("ascii")
    except UnicodeDecodeError as error:
        raise ImageValidationError("Intel HEX file is not ASCII") from error

    explicit: dict[int, int] = {}
    base: int | None = None
    saw_eof = False
    for line_number, line in enumerate(text.splitlines(), 1):
        if saw_eof:
            raise ImageValidationError("line %d: record after EOF" % line_number)
        offset, record_type, data = _parse_record(line, line_number)
        if record_type == 0x04:
            if len(data) != 2:
                raise ImageValidationError(
                    "line %d: type-04 record must carry two bytes" % line_number)
            new_base = (data[0] << 8) | data[1]
            if new_base != APP_LIMIT >> 16:
                raise ImageValidationError(
                    "line %d: unexpected base 0x%04X (only 0x%04X is inside "
                    "the bootloader window)" % (line_number, new_base,
                                                APP_LIMIT >> 16))
            base = new_base
        elif record_type == 0x00:
            if base is None:
                raise ImageValidationError(
                    "line %d: data record before a type-04 base" % line_number)
            for index, value in enumerate(data):
                address = (base << 16) + offset + index
                if not BOOT_ORIGIN <= address < BOOT_LIMIT:
                    raise ImageValidationError(
                        "line %d: data byte at 0x%06X is outside "
                        "[0x%06X, 0x%06X)" % (line_number, address,
                                               BOOT_ORIGIN, BOOT_LIMIT))
                if address in explicit:
                    raise ImageValidationError(
                        "line %d: overlapping data at 0x%06X"
                        % (line_number, address))
                explicit[address] = value
        elif record_type == 0x01:
            saw_eof = True
        else:
            raise ImageValidationError(
                "line %d: unsupported record type 0x%02X"
                % (line_number, record_type))
    if not explicit:
        raise ImageValidationError("no data records in Intel HEX file")
    if not saw_eof:
        raise ImageValidationError("missing EOF record")
    return explicit, digest


def check_artifacts(hex_path: str = HEX, map_path: str = MAP) -> list[Check]:
    results: list[Check] = []
    if not os.path.isfile(hex_path):
        results.append(Check("BL-20", "Bootloader HEX artifact present", False,
                             "no %s; run the documented UV4 build"
                             % os.path.relpath(hex_path, REPO)))
        return results

    try:
        explicit, digest = _parse_hex(hex_path)
    except (ImageValidationError, OSError) as error:
        results.append(Check("BL-20", "Bootloader HEX stays in its window",
                             False, str(error)))
        return results

    low = min(explicit)
    high = max(explicit)
    results.append(Check(
        "BL-20",
        "every HEX data byte is inside [0xFF0000, 0xFF1000)",
        low >= BOOT_ORIGIN and high < BOOT_LIMIT,
        "range=0x%06X..0x%06X bytes=%d sha256=%s"
        % (low, high, len(explicit), digest),
    ))

    reset = [explicit.get(BOOT_ORIGIN + index) for index in range(3)]
    # An 8051 LJMP carries a 16-bit offset inside the current 64 KiB code
    # bank; this image lives in bank 0x00FF0000.
    target = BOOT_ORIGIN + (((reset[1] or 0) << 8) | (reset[2] or 0))
    results.append(Check(
        "BL-21",
        "reset vector is LJMP inside the bootloader window",
        None not in reset and reset[0] == 0x02
        and BOOT_ORIGIN <= target < BOOT_LIMIT and target in explicit,
        "bytes=%s target=0x%06X" % (reset, target),
    ))

    if not os.path.isfile(map_path):
        results.append(Check("BL-22", "Bootloader map artifact present", False,
                             "no %s" % os.path.relpath(map_path, REPO)))
        return results

    text = _read(map_path)
    segments = _parse_map_segments(text)
    results.append(Check("BL-22", "map contains code/constant sections",
                         bool(segments), "%d sections" % len(segments)))

    outside = [item for item in segments
               if item.start < BOOT_ORIGIN or item.end >= BOOT_LIMIT
               or item.end < item.start]
    highest_map = max((item.end for item in segments), default=0)
    map_bytes = sum(item.end - item.start + 1 for item in segments)
    results.append(Check(
        "BL-23",
        "all linked code/constants fit below 0xFF1000 and match the HEX",
        bool(segments) and not outside and highest_map == high
        and map_bytes == len(explicit),
        "highest_map=0x%06X highest_hex=0x%06X map_bytes=%d hex_bytes=%d "
        "outside=%s"
        % (highest_map, high, map_bytes, len(explicit),
           "; ".join("0x%06X %s" % (item.start, item.symbol)
                     for item in outside) or "none"),
    ))

    startup = [item for item in segments
               if "?CO?START251" in item.symbol.upper()]
    c_startup = [item for item in segments
                 if item.symbol.upper() == "?C_C51STARTUP"]
    library_startup = re.search(r"C2SXS\.LIB\s+\(\?C_START\)", text, re.I)
    local_startup = re.search(r"START251\.OBJ\s+\(\?C_START\)", text, re.I)
    results.append(Check(
        "BL-24",
        "toolchain C2SXS startup is linked at 0xFF0000",
        len(startup) == 1 and startup[0].start == BOOT_ORIGIN
        and startup[0].end == BOOT_ORIGIN + 2
        and len(c_startup) == 1 and bool(library_startup)
        and not local_startup and target == c_startup[0].start,
        "startup=%s cstartup=%s library=%s local=%s reset_target=0x%06X"
        % (startup[0] if startup else "missing",
           "0x%06X" % c_startup[0].start if c_startup else "missing",
           "yes" if library_startup else "no",
           "yes" if local_startup else "no", target),
    ))

    modules = [
        (os.path.basename(path.replace("\\", "/")).lower(),
         symbol.strip().lower())
        for path, symbol in re.findall(
            r"^\s+(\S+\.(?:obj|lib))\s+\(([^)]+)\)", text, re.I | re.M)
    ]
    objects = {name for name, _ in modules if name.endswith(".obj")}
    libraries = {name for name, _ in modules if name.endswith(".lib")}
    results.append(Check(
        "BL-25",
        "map links only the four sources and the C251 support library",
        objects == EXPECTED_OBJECTS and libraries == EXPECTED_LIBRARIES,
        "objects=%s libraries=%s"
        % (sorted(objects), sorted(libraries)),
    ))

    vectors = [item for item in segments
               if re.search(r"\?PR\?IV\?\d+", item.symbol, re.I)]
    results.append(Check(
        "BL-26",
        "validation build contains no interrupt-vector section",
        not vectors,
        ", ".join("0x%06X %s" % (item.start, item.symbol)
                  for item in vectors) or "no ?PR?IV? sections",
    ))

    free = BOOT_LIMIT - (high + 1)
    results.append(Check(
        "BL-27",
        "HEX fits the bootloader window with room left",
        free > 0,
        "range=0x%06X..0x%06X used=%d free=%d (map used code=0x%X)"
        % (low, high, high - low + 1, free,
           sum(item.end - item.start + 1 for item in segments)),
    ))

    if not os.path.isfile(LISTING):
        results.append(Check("BL-28", "C251 assembly listing present", False,
                             "no %s" % os.path.relpath(LISTING, REPO)))
        return results

    listing = _read(LISTING)
    block = re.search(
        r";\s+FUNCTION bootloader_flash_read\?_\s+\(BEGIN\)"
        r"(.*?)"
        r";\s+FUNCTION bootloader_flash_read\?_\s+\(END\)",
        listing, re.S)
    body = block.group(1) if block else ""
    wide_copy = re.search(r"MOV\s+DR\d+,\s*DR\d+", body)
    far_load = re.search(r"MOV\s+R\d+,\s*@DR\d+", body)
    far_store = re.search(r"MOV\s+@DR\d+,\s*R\d+", body)
    results.append(Check(
        "BL-28",
        "C251 listing shows the 32-bit far code-read pointer and byte load",
        bool(block) and bool(wide_copy) and bool(far_load) and bool(far_store),
        "function=%s wide_copy=%s far_load=%s far_store=%s"
        % ("found" if block else "missing",
           "found" if wide_copy else "missing",
           "found" if far_load else "missing",
           "found" if far_store else "missing"),
    ))
    return results


def main(argv: list[str] | None = None) -> int:
    import argparse

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--static-only", action="store_true",
                        help="skip the optional HEX/map artifact checks")
    args = parser.parse_args(argv)

    results = check_project()
    if not args.static_only:
        results += check_artifacts()

    width = max(len(item.check_id) for item in results)
    for item in results:
        line = "%-*s  %-4s  %s" % (width, item.check_id, item.status,
                                   item.description)
        if item.detail:
            line += "\n%s  %s" % (" " * width, item.detail)
        print(line)

    failures = sum(1 for item in results if not item.ok)
    print("\n%d checks, %d failure(s)" % (len(results), failures))
    print("Static profile/artifact evidence only; no build, flash or hardware action.")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
