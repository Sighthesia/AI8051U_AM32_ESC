#!/usr/bin/env python3
"""Static checks for the separate BootApp Keil profile and its build evidence.

This is a host-only validator.  It never builds, flashes or opens a port.  The
BootApp profile is experimental and non-deployable while the Task 1 settings
gate is open; passing these checks is not an authorization to install it.

The checks cover two different questions:

* ``validate_projects`` reads the BootApp and DirectApp ``.uvproj`` files and
  proves that the configurations are separate: BootApp links the local
  ``START251.A51`` and ``bootapp_vectors.a51``, compiles with ``NOINTVECTOR``
  (the C251 compiler emits no vector of its own) and keeps no ``INTVECTOR``
  control at all, while DirectApp keeps the toolchain default startup.  Both
  keep the ``0xFF0000`` origin and the ``0xFFF800-0xFFFFFF`` settings-page
  reserve.  ``BP-21`` reads the table source and proves it places exactly one
  eight-byte slot per interrupt at ``0xFF0003 + 8n``, ending below the identity
  record.
* ``validate_artifacts`` reads an optional BootApp HEX/map pair produced by the
  documented no-flash UV4 build.  The HEX is parsed by the existing Task 2a
  ``image_manifest.validate_bootapp_hex``; this module does not implement a
  second Intel HEX parser.

The map checks require the reset section at ``0xFF0000``, one ``BYTE AT..``
``?PR?IV?n`` section of eight bytes per slot at ``APP_ORIGIN + 3 + 8n``, and the
application below the settings page.  A CODE section outside the application
window is a failure.  A three-byte ``OFFS..`` vector row is the shape the
compiler emits without ``NOINTVECTOR``, so it fails even though it sits at the
right address.

The maintenance-boundary checks (``BP-16`` .. ``BP-19``, ``BH-08``) prove that
the C251 compile input is exactly the non-host source set the host-tested
loader transaction composes: the legacy parser, the typed maintenance adapter
and gate, the protocol layer and the boot window.  They reject the DirectApp
motor sources, the host RAM IAP model and the host-only loader transaction,
and they reject any bench/motor define.  ``BH-08`` repeats the same set check
against the linked map when a build exists.

The identity-record checks (``BH-09`` .. ``BH-13``) validate one linked map+HEX
pair of *any* origin against the G8/G9 marker contract: the ``?PR?BOOTAPPID``
record must be its own absolute ``BYTE AT..`` CODE section at
``APP_ORIGIN + 0x200``, the ``?CO?START251?4`` reset section must be the
relocated startup at ``APP_ORIGIN``, the link must carry no ``WARNING L30`` and
no ``*** OVERLAP ***``, the record must stay outside the interrupt-vector window
at the code base and below the settings page, and the HEX must contain all 16
of those bytes explicitly.  They are not part of the default run: the
maintenance-only BootApp profile carries no identity record.
``--identity-map``/``--identity-hex`` runs them against a measured pair, and
``build_release_images.py`` runs them on every image it emits.

The vector-table checks (``BH-14`` .. ``BH-17``) are what the deployed image
needs and the archived loader used to provide: every slot at
``APP_ORIGIN + 3 + 8n`` up to vector 62 begins with an ``LJMP`` or a ``RETI``,
an ``LJMP`` lands on image data inside the window, the reset ``LJMP`` still
points into the image, the 16 identity-record bytes are unchanged, and every
interrupt this port enables holds an ``LJMP`` to its handler instead of a
``RETI`` stub.  ``--vector-hex``/``--vector-origin`` runs them on any image;
``build_release_images.py`` runs them, with the map, on every image it emits,
so a slot the linker filled with ordinary code cannot be released.

The capacity checks (``BC-01`` .. ``BC-08``) answer one further, historical
question: did the fixed loader window ``[0xFF0000, 0xFF5000)`` hold that
boundary?  The loader is archived and the deployed image is the whole firmware,
so ``LOADER_APP_ORIGIN`` -- not ``APP_ORIGIN`` -- is the bound they measure.
They measure the loader's own no-flash image and the BootApp maintenance image from
their maps, prove the BootApp measurement excludes the loader-only sources and
both hardware drivers, and then require the measured boundary to fit the whole
window.  The verdict is fail-closed in both directions: missing or inconsistent
evidence fails, and so does a boundary larger than the window.  The window was
``0xFF1000`` wide (4,096 B) and this check refused it; the measured complete
loader (19,072 B, ``FULL_TARGET_MEASUREMENT.md``) is what moved the origin to
``0xFF5000`` and turned the same arithmetic into a fit.  They are kept as the
measurement that bounded the retired layout; the deployed image no longer sits
behind a loader window.  These checks never change ``ESCUPDATE_APP_ORIGIN``,
the settings page or any project file.
"""

from __future__ import annotations

from dataclasses import dataclass
import os
import re
import sys
import xml.etree.ElementTree as ET
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
FW = os.path.dirname(os.path.dirname(HERE))       # firmware/
REPO = os.path.dirname(FW)                        # repository root

BOOTAPP_DIR = os.path.join(FW, "BootApp")
BOOTAPP_PROJ = os.path.join(BOOTAPP_DIR, "AI8051U_BootApp.uvproj")
BOOTAPP_STARTUP = os.path.join(BOOTAPP_DIR, "START251.A51")
BOOTAPP_HEX = os.path.join(BOOTAPP_DIR, "Objects", "BootApp", "AI8051U_BootApp.hex")
BOOTAPP_MAP = os.path.join(BOOTAPP_DIR, "Listings", "BootApp", "AI8051U_BootApp.map")
DIRECTAPP_PROJ = os.path.join(FW, "DirectApp", "AI8051U_DirectApp.uvproj")
LOADER_PROJ = os.path.join(FW, "Bootloader", "AI8051U_Bootloader.uvproj")
LOADER_MAP = os.path.join(FW, "Bootloader", "Listings", "Bootloader",
                          "AI8051U_Bootloader.map")
PROTOCOL_HEADER = os.path.join(FW, "Inc", "escupdate_protocol.h")
BOOTLOADER_IAP_SOURCE = os.path.join(FW, "Bootloader", "Src", "bootloader_iap.c")

# The fixed layout the capacity verdict is about.  ``LOADER_ORIGIN`` is the
# 24-bit code-flash base, so the loader window is everything below the
# application origin.  Neither value is a knob: BC-01 proves the projects and
# the shared protocol header still say exactly this.
LOADER_ORIGIN = 0x00FF0000
IAP_PAGE_BYTES = 512

# Sources the loader needs that the BootApp measurement deliberately lacks, so
# the measured boundary is a lower bound rather than the merged loader size.
LOADER_ONLY_SOURCES = ("bootloader_main.c", "bootloader_validation.c",
                       "bootloader_iap.c")
# Flash and UART drivers of the product.  Neither loader profile links them, so
# their cost is outside every measurement below.
UNLINKED_DRIVER_SOURCES = ("bootloader_iap.c", "uart.c", "eeprom.c")

# The BootApp profile is a maintenance compile boundary, not a product image.
# These are the non-host sources the host-tested loader transaction composes:
# the entry, the legacy parser, the protocol layer, the typed maintenance
# adapter/gate and the loader boot window (linked for compile coverage only).
BOOTAPP_EXPECTED_SOURCES = {
    "start251.a51",
    "bootapp_vectors.a51",
    "src/bootapp_main.c",
    "src/bootapp_maintenance.c",
    "../src/escbus.c",
    "../src/escupdate_protocol.c",
    "../src/escupdate_maint.c",
    "../src/escupdate_maint_adapter.c",
    "../bootloader/src/boot_window.c",
}
BOOTAPP_EXPECTED_OBJECTS = {
    "start251",
    "bootapp_vectors",
    "bootapp_main",
    "bootapp_maintenance",
    "escbus",
    "escupdate_protocol",
    "escupdate_maint",
    "escupdate_maint_adapter",
    "boot_window",
}
BOOTAPP_REQUIRED_INCLUDES = {
    "..\\Inc",
    "..\\BootApp\\Inc",
    "..\\Bootloader\\Inc",
}
# Only the legacy parser is enabled.  Compact CTRL, the receive-only routes,
# bench builds and every motor/acknowledgement define stay out of this profile.
BOOTAPP_FORBIDDEN_DEFINE_FRAGMENTS = (
    "DIRECT_APP_", "BENCH", "MOTOR", "COMPACT",
    "ESC_BUS_P16_RX", "ESC_BUS_P17_RX_EXPERIMENT", "USE_MAKE", "HOST_TEST",
)
BOOTAPP_HOST_ONLY_FRAGMENTS = ("loader_transaction", "iap_model",
                              "tools/escupdate", "tools\\escupdate")
# Identifiers that would mean this compile boundary had grown IAP, UART TX,
# reset/jump or output hardware.  Comments are stripped before the scan.
BOOTAPP_FORBIDDEN_IDENTIFIERS = (
    "IAP_CONTR", "IAP_DATA", "IAP_ADDRL", "IAP_ADDRH", "IAP_ADDRE",
    "IAP_TRIG", "IAP_TPS",
    "RSTFLAG", "SWRST", "SWBS",
    "SBUF", "SCON", "UART1_Init", "UN_UART_Init", "telem_UART_Init",
    "printf",
    "PWMA", "PWMB", "gpio_mode_set", "GPIO_Init",
    "DRV_ENABLE", "DRV_NFAULT",
)

sys.path.insert(0, os.path.join(FW, "DirectApp", "tools"))
# ``image_manifest`` is the one validator that accepts an application HEX; its
# window is the deployed layout.  ``_parse_record`` is the Task 2a record-level
# Intel HEX parser (checksum, declared length, hex digits); it is private but it
# is the only parser in this tree, so reusing it keeps this module from growing
# a second one.
import image_manifest  # noqa: E402
from image_manifest import (  # noqa: E402
    ImageValidationError,
    _parse_record,
    validate_bootapp_hex,
)

# The deployed image is the whole firmware: it is linked at the code-bank base
# and ends below the settings page.  The window is not duplicated here -- it is
# read from the one artifact validator that accepts a HEX, so a moved layout
# cannot pass this module while the build refuses the same image.
APP_ORIGIN = image_manifest.APP_ORIGIN
APP_LIMIT = image_manifest.APP_LIMIT
PROTECTED_ORIGIN = APP_LIMIT
PROTECTED_LIMIT = 0x01000000
# The archived loader's application origin: the update window that the
# 0xFF5000 layout put behind a loader.  Only the capacity checks (BC-01..BC-08)
# still measure against it, because they answer a question about that retired
# layout; nothing in the deployed image uses it.
LOADER_APP_ORIGIN = 0x00FF5000
VECTOR_INTERVAL = 8
# The C251 INTVECTOR operand and the local START251 ``CSEG AT`` are bank
# offsets, so both are the application origin relative to the code bank.
VECTOR_OFFSET = APP_ORIGIN - image_manifest.APP_BANK

# The BootApp identity record of the G6 v2 image contract: 16 bytes of "ABIR"
# magic, record format, image ABI, link origin and CRC32 at APP_ORIGIN + 0x200.
# These are ESCUPDATE_IDENTITY_OFFSET / ESCUPDATE_IDENTITY_LEN in
# firmware/Inc/escupdate_protocol.h; tools/escupdate/check_layout_constants.py
# is what keeps that header and this validator on the same numbers.
BOOTAPP_IDENTITY_OFFSET = 0x200
BOOTAPP_IDENTITY_BYTES = 16
BOOTAPP_IDENTITY_SYMBOL = "?PR?BOOTAPPID"
BOOTAPP_STARTUP_SYMBOL = "?CO?START251?4"
RESET_LJMP_BYTES = 3

# The interrupt vector table is ``firmware/BootApp/bootapp_vectors.a51``: one
# absolute CODE section per slot, named ``?PR?IV?<n>``, at APP_ORIGIN + 3 + 8n.
# Slot n spans eight bytes, so slot 62 ends at APP_ORIGIN + 0x1FA and slot 63
# would start at APP_ORIGIN + 0x1FB and run over the identity record at
# APP_ORIGIN + 0x200; the table therefore stops at vector 62.  The C251
# ``INTVECTOR`` control is gone: the compiler's vector generation is off
# (``NOINTVECTOR``) and this file owns every slot, which is why the slot count
# is derived from the record offset rather than from C251's 0..31 range.
BOOTAPP_VECTOR_SLOTS = ((BOOTAPP_IDENTITY_OFFSET - RESET_LJMP_BYTES)
                        // VECTOR_INTERVAL)
LJMP_OPCODE = image_manifest.RESET_OPCODE
RETI_OPCODE = 0x32
# The four interrupts the deployed application image enables, with the C251
# public symbol each handler is published under (a mixed-case C name carries a
# ``?_`` suffix) and what the interrupt does.  bootapp_vectors.a51 must LJMP to
# every one of them: a handler vector that still holds its RETI stub would
# silently drop the UART receive path, the 10 kHz loop or the zero cross.
BOOTAPP_ENABLED_VECTOR_HANDLERS = {
    1: ("TMR0_ISR", "timer 0, PeriodElapsedCallback"),
    4: ("ESCBUSUARTISR", "UART1, escbusUartISR (ESC Bus receive)"),
    20: ("TMR4_ISR", "TMR4, the 10 kHz control loop"),
    21: ("CMP_ISR", "the comparator zero cross"),
}
BOOTAPP_VECTORS = os.path.join(BOOTAPP_DIR, "bootapp_vectors.a51")
_VECTOR_SEGMENT_RE = re.compile(
    r"^[ \t]*\?PR\?IV\?(\d+)[ \t]+SEGMENT[ \t]+CODE[ \t]+AT[ \t]+"
    r"([0-9A-F]+)H[ \t]*$", re.M | re.I)



@dataclass(frozen=True)
class Check:
    """One named result.  ``ok`` is False only for a real contract failure.

    ``always_detail`` keeps the measured numbers on screen when the check
    passes; the capacity checks use it because their detail is the evidence
    record, not only a failure explanation.
    """

    check_id: str
    description: str
    ok: bool
    detail: str = ""
    always_detail: bool = False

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


def _covers_exactly(ranges: list[tuple[int, int]], start: int,
                    end: int) -> bool:
    """Return True when the ranges cover [start, end) and no byte outside it.

    ``_covers`` answers "is the tail protected?", which also accepts a reserve
    that starts below ``start`` and therefore swallows the window it is meant
    to leave free.  The loader reserve must be exactly the application tail.
    """
    merged: list[tuple[int, int]] = []
    for range_start, range_end in sorted(ranges):
        if merged and range_start <= merged[-1][1] + 1:
            merged[-1] = (merged[-1][0], max(merged[-1][1], range_end))
        else:
            merged.append((range_start, range_end))
    return merged == [(start, end - 1)]


def _c251_controls(target: ET.Element) -> list[str]:
    return [node.text or "" for node in target.iter("MiscControls")]


def _c251_text(target: ET.Element, tag: str) -> str:
    node = target.find("TargetOption/Target251/C251/VariousControls/" + tag)
    return (node.text or "").strip() if node is not None else ""


def _normalise_project_path(value: str) -> str:
    path = value.replace("\\", "/").strip().lower()
    while path.startswith("./"):
        path = path[2:]
    return path


def _strip_c_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    return re.sub(r"//[^\n]*", " ", text)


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
    nointvector = re.search(r"\bNOINTVECTOR\b|\bNOIV\b", controls, re.I)
    # C251 refuses INTVECTOR together with NOINTVECTOR ("RESPECIFIED OR
    # CONFLICTING CONTROL") and with vector generation off it would place
    # nothing, so any INTVECTOR control left in this target is either a build
    # error or a lie about who owns the table.
    stale_intvector = re.search(r"\bINTVECTOR\s*\(", " ".join(
        node.text or "" for node in target.iter("MiscControls")), re.I)
    results.append(Check(
        "BP-05",
        "C251 vector generation is NOINTVECTOR and no INTVECTOR control remains",
        nointvector is not None and stale_intvector is None,
        "controls=%r stale_intvector=%s"
        % (controls or "no C251 MiscControls",
           "yes" if stale_intvector else "no"),
    ))

    code_base = _normalise_hex(_text(target, "CodeBaseAddress"))
    results.append(Check(
        "BP-06",
        "C251 application code base is 0xFF0000",
        code_base == "0XFF0000",
        code_base or "missing <CodeBaseAddress>",
    ))

    reserve_text = _text(target, "ReserveString")
    try:
        ranges = _parse_ranges(reserve_text)
        reserve_ok = _covers_exactly(ranges, PROTECTED_ORIGIN, PROTECTED_LIMIT)
        reserve_detail = reserve_text
    except ValueError as error:
        reserve_ok = False
        reserve_detail = "%s: %s" % (reserve_text or "missing", error)
    results.append(Check(
        "BP-07",
        "L251 reserve is exactly [0x%06X,0x1000000), the settings page and tail"
        % PROTECTED_ORIGIN,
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

    # The compile input must be exactly the maintenance boundary.  Listing the
    # DirectApp motor sources here would make this profile a relocated motor
    # application again; listing the host model or loader transaction would
    # pull host-only code into C251.
    source_paths = [p for p in paths if p.lower().endswith((".c", ".a51"))]
    normalised_sources = [_normalise_project_path(item) for item in source_paths]
    found = set(normalised_sources)
    duplicates = sorted({item for item in normalised_sources
                         if normalised_sources.count(item) > 1})
    missing_sources = sorted(BOOTAPP_EXPECTED_SOURCES - found)
    extra_sources = sorted(found - BOOTAPP_EXPECTED_SOURCES)
    results.append(Check(
        "BP-10",
        "compile input is exactly the maintenance source set",
        not missing_sources and not extra_sources and not duplicates,
        "missing=%s extra=%s duplicate=%s"
        % (missing_sources or "none", extra_sources or "none",
           duplicates or "none"),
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
            "local START251.A51 keeps the Keil provenance and reset at the "
            "application origin",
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
        reset_ok = cseg_at.count("0000") == 1
        results.append(Check(
            "BP-15",
            "local START251.A51 keeps the Keil provenance and reset at the "
            "application origin",
            provenance_ok and reset_ok,
            "CSEG AT=%s provenance=%s"
            % (", ".join("0x%s" % value for value in cseg_at) or "none",
               "ok" if provenance_ok else "missing template header note"),
        ))
    define_text = _c251_text(target, "Define")
    define_tokens = [token for token in re.split(r"[,;\s]+", define_text)
                     if token]
    forbidden_defines = [token for token in define_tokens
                         if any(fragment in token.upper()
                                for fragment in BOOTAPP_FORBIDDEN_DEFINE_FRAGMENTS)]
    results.append(Check(
        "BP-16",
        "C251 defines enable only the legacy ESC Bus parser",
        define_tokens == ["ESC_BUS_ENABLED=1"] and not forbidden_defines,
        "Define=%r forbidden=%s" % (define_text, forbidden_defines or "none"),
    ))

    include_text = _c251_text(target, "IncludePath")
    include_entries = [item.strip() for item in include_text.split(";")
                       if item.strip()]
    resolved_includes = []
    unresolved_includes = []
    for item in include_entries:
        resolved = os.path.normpath(
            os.path.join(BOOTAPP_DIR, item.replace("\\", os.sep)))
        if (os.path.isdir(resolved)
                and os.path.commonpath([FW, resolved]) == FW):
            resolved_includes.append(item.replace("/", "\\").rstrip("\\"))
        else:
            unresolved_includes.append(item)
    results.append(Check(
        "BP-17",
        "include path covers the shared, BootApp and Bootloader headers",
        BOOTAPP_REQUIRED_INCLUDES <= set(resolved_includes)
        and not unresolved_includes,
        "IncludePath=%r unresolved=%s"
        % (include_text, unresolved_includes or "none"),
    ))

    c_paths = []
    for item in paths:
        if not item.lower().endswith(".c"):
            continue
        resolved = os.path.normpath(
            os.path.join(BOOTAPP_DIR, item.replace("\\", os.sep)))
        # Missing or out-of-tree files are reported by BP-09/BP-19; they are
        # not read here.
        if (os.path.isfile(resolved)
                and os.path.commonpath([FW, resolved]) == FW):
            c_paths.append(resolved)
    code_text = _strip_c_comments("\n".join(_read(item) for item in c_paths))
    found_identifiers = [name for name in BOOTAPP_FORBIDDEN_IDENTIFIERS
                         if re.search(r"\b" + re.escape(name) + r"\b",
                                      code_text)]
    interrupt_use = re.search(r"\binterrupt\s+\d", code_text)
    ea_enable = re.search(r"\bEA\s*=\s*1\b", code_text)
    results.append(Check(
        "BP-18",
        "profile sources contain no IAP, UART, jump/reset or output path",
        not found_identifiers and interrupt_use is None and ea_enable is None,
        "hardware=%s interrupt=%s ea=%s"
        % (found_identifiers or "none",
           "yes" if interrupt_use else "no",
           "yes" if ea_enable else "no"),
    ))

    host_only_paths = [item for item in paths
                       if any(fragment in _normalise_project_path(item)
                              for fragment in BOOTAPP_HOST_ONLY_FRAGMENTS)]
    entry_includes = []
    for item in ("Src\\bootapp_main.c", "Src\\bootapp_maintenance.c"):
        entry_path = os.path.join(BOOTAPP_DIR, item.replace("\\", os.sep))
        if os.path.isfile(entry_path):
            entry_code = _strip_c_comments(_read(entry_path))
            entry_includes += [name for name in ("loader_transaction.h",
                                                 "iap_model.h")
                               if name in entry_code]
    results.append(Check(
        "BP-19",
        "host-only loader transaction and RAM IAP model stay out of C251",
        not host_only_paths and not entry_includes,
        "project=%s includes=%s"
        % (host_only_paths or "none", entry_includes or "none"),
    ))

    # bootapp_vectors.a51 jumps to the handler of every interrupt this image
    # enables.  This maintenance-only profile links no ISR source at all
    # (BP-18 proves it enables no interrupt), so it has to ask the table for
    # the all-RETI form; without the define the link fails on the four
    # undefined handler symbols, which is the point of the switch.
    assembler_controls = " ".join(
        node.text or "" for node in target.iter("MiscControls"))
    stub_table = re.search(
        r"\bDEFINE\s*\(\s*ESC_VECTOR_HANDLERS\s*=\s*0\s*\)",
        assembler_controls, re.I)
    results.append(Check(
        "BP-20",
        "the handler-less maintenance profile assembles the all-RETI table",
        stub_table is not None,
        "A251 controls=%r" % (assembler_controls.strip() or "none"),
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


@dataclass(frozen=True)
class MapRow:
    """One section row of an L251 memory map, with the map's own columns.

    The identity checks need the data-type, relocation and memory-class columns
    that ``_parse_map_segments`` discards: ``AT..`` is what proves a section was
    placed at an absolute address rather than allocated by the linker, and
    ``BYTE`` is what proves the section is a byte record and not a relocation
    stub.
    """

    start: int
    end: int
    length: int
    data_type: str
    relocation: str
    section_class: str
    symbol: str

    @property
    def span(self) -> int:
        return self.end - self.start + 1

    def describe(self) -> str:
        return ("0x%06X-0x%06X len=%d %s %s %s %s"
                % (self.start, self.end, self.length, self.data_type,
                   self.relocation, self.section_class, self.symbol))


_MAP_ROW_RE = re.compile(
    r"^\s*([0-9A-F]{6,8})H\s+([0-9A-F]{6,8})H\s+([0-9A-F]{1,8})H"
    r"\s+(\S+)\s+(\S+)\s+(\S+)\s+(\S+)\s*$"
)


def _parse_map_rows(text: str) -> list[MapRow]:
    """Return every section row of an L251 map; GAP and RESERVED rows are out."""
    rows: list[MapRow] = []
    for line in text.splitlines():
        if "**GAP**" in line or "RESERVED" in line:
            continue
        match = _MAP_ROW_RE.match(line)
        if match is None:
            continue
        rows.append(MapRow(
            start=int(match.group(1), 16),
            end=int(match.group(2), 16),
            length=int(match.group(3), 16),
            data_type=match.group(4),
            relocation=match.group(5),
            section_class=match.group(6),
            symbol=match.group(7),
        ))
    return rows


def _parse_map_segments(text: str) -> list[tuple[int, int, str]]:
    """Return ``(start, end, symbol)`` for code sections in an L251 map."""
    return [(row.start, row.end, row.symbol) for row in _parse_map_rows(text)
            if row.section_class in ("CODE", "HCONST")]


def _map_object_modules(text: str) -> set[str] | None:
    """Return the linked ``.obj`` names from an L251 map, or None."""
    marker = "INPUT MODULES INCLUDED:"
    if marker not in text:
        return None
    section = text.split(marker, 1)[1]
    for stop in ("ACTIVE MEMORY CLASSES", "MEMORY MAP OF MODULE"):
        if stop in section:
            section = section.split(stop, 1)[0]
    return {name.lower() for name in
            re.findall(r"([A-Za-z0-9_]+)\.obj", section, re.I)}


def _vector_slots(table_text: str) -> list[tuple[int, int]]:
    """Return ``(n, address)`` for every slot ``bootapp_vectors.a51`` declares."""
    return [(int(match.group(1)), int(match.group(2), 16))
            for match in _VECTOR_SEGMENT_RE.finditer(table_text)]


def check_bootapp_vector_table(vectors_path: str = BOOTAPP_VECTORS) -> Check:
    """Prove the table source declares the slot window the hardware fetches.

    One question, answered from the source: does ``bootapp_vectors.a51`` place
    exactly one slot per interrupt at ``APP_ORIGIN + 3 + 8n``, with no hole,
    and does the table end below the identity record?  The linked image is
    checked separately (``BH-14``) because a source that reads correctly can
    still be assembled into the wrong place.
    """
    description = ("bootapp_vectors.a51 owns every interrupt slot at "
                   "0xFF0003 + 8n, ending below the identity record")
    if not os.path.isfile(vectors_path):
        return Check("BP-21", description, False,
                     "missing %s" % os.path.relpath(vectors_path, REPO))
    slots = _vector_slots(_read(vectors_path))
    numbers = [number for number, _address in slots]
    expected_numbers = list(range(BOOTAPP_VECTOR_SLOTS))
    expected_addresses = [image_manifest.APP_BANK + RESET_LJMP_BYTES
                          + VECTOR_INTERVAL * number
                          for number in expected_numbers]
    addresses = [address for _number, address in slots]
    duplicates = sorted({number for number in numbers
                         if numbers.count(number) > 1})
    last_byte = (max(addresses) + VECTOR_INTERVAL - 1) if addresses else -1
    record_start = APP_ORIGIN + BOOTAPP_IDENTITY_OFFSET
    ok = (numbers == expected_numbers and addresses == expected_addresses
          and not duplicates and last_byte < record_start)
    detail = ("%d slots from 0x%06X to 0x%06X (stride %d), last byte 0x%06X, "
              "identity record at 0x%06X"
              % (len(slots), addresses[0] if addresses else 0,
                 addresses[-1] if addresses else 0, VECTOR_INTERVAL, last_byte,
                 record_start))
    if numbers != expected_numbers:
        missing = sorted(set(expected_numbers) - set(numbers))
        extra = sorted(set(numbers) - set(expected_numbers))
        detail += "; missing=%s extra=%s" % (missing[:5] or "none",
                                             extra[:5] or "none")
    if addresses != expected_addresses:
        wrong = ["slot %d at 0x%06X, expected 0x%06X" % (number, address,
                                                        expected)
                 for number, address, expected
                 in zip(numbers, addresses, expected_addresses)
                 if address != expected]
        detail += "; %s" % "; ".join(wrong[:5])
    if duplicates:
        detail += "; duplicate=%s" % duplicates[:5]
    if last_byte >= record_start:
        detail += ("; the table runs over the identity record at 0x%06X"
                   % record_start)
    return Check("BP-21", description, ok, detail)


def _identity_record_bytes(app_origin: int) -> bytes:
    """Return the G6 v2 identity record ``escupdate_identity_encode`` produces.

    Magic, format, reserved, image ABI, link origin, then CRC32/ISO-HDLC over
    the first twelve bytes -- the header is the authority for the field layout
    (``firmware/Inc/escupdate_protocol.h``); ``zlib.crc32`` is the same CRC the
    firmware computes.  ``BH-16`` compares this against the image, so a record
    that drifts in any byte fails with the byte named.
    """
    # magic, format 1, reserved 0, image ABI (ESCUPDATE_IMAGE_ABI = 1), origin
    head = (b"ABIR" + bytes([1, 0]) + (1).to_bytes(2, "little")
            + app_origin.to_bytes(4, "little"))
    return head + zlib.crc32(head).to_bytes(4, "little")


def _check_vector_slot(number: int, address: int,
                       explicit: dict) -> str | None:
    """Return None when slot ``number`` is deterministic, else the reason."""
    slot = "slot %d (0x%06X)" % (number, address)
    missing = [address + offset for offset in range(VECTOR_INTERVAL)
               if address + offset not in explicit]
    if missing:
        return "%s is not fully present in the HEX: missing %s" % (
            slot, ", ".join("0x%06X" % item for item in missing[:3]))
    opcode = explicit[address]
    if opcode not in (LJMP_OPCODE, RETI_OPCODE):
        return ("%s starts with 0x%02X, expected 0x%02X LJMP or 0x%02X RETI"
                % (slot, opcode, LJMP_OPCODE, RETI_OPCODE))
    if opcode == LJMP_OPCODE:
        target = image_manifest.APP_BANK | (explicit[address + 1] << 8) \
            | explicit[address + 2]
        if not APP_ORIGIN <= target < APP_LIMIT:
            return ("%s is an LJMP to 0x%06X, outside [0x%06X, 0x%06X)"
                    % (slot, target, APP_ORIGIN, APP_LIMIT))
        if target not in explicit:
            return ("%s is an LJMP to 0x%06X, which is not image data"
                    % (slot, target))
    return None


def check_vector_table(hex_text: str, app_origin: int = APP_ORIGIN,
                       map_text: str = "") -> list[Check]:
    """Prove every interrupt slot of one linked image is deterministic.

    Four questions, all answered from the image itself:

    * ``BH-14`` every slot ``app_origin + 3 + 8n`` for n = 0..62 exists, fills
      its eight bytes and starts with an ``LJMP`` or a ``RETI`` -- never with
      whichever byte the linker happened to place there.  An ``LJMP`` must
      also land on image data inside the window, so a slot cannot point at an
      erased byte.  The detail names the first offending slot.
    * ``BH-15`` the reset vector at ``app_origin`` is still an ``LJMP`` into the
      image (the reset entry the hardware takes).
    * ``BH-16`` the 16 identity-record bytes at ``app_origin + 0x200`` are the
      ones ``escupdate_identity_encode`` produces for that origin.
    * ``BH-17`` every interrupt this port enables holds an ``LJMP``, not a
      ``RETI`` stub, and (when a map is given) that ``LJMP`` targets the
      handler's own section.

    ``map_text`` is optional: without it ``BH-17`` still refuses a stub on an
    enabled vector, it just cannot name the handler's address.
    """
    descriptions = (
        ("BH-14", "every interrupt slot at APP_ORIGIN + 3 + 8n starts with an "
                  "LJMP or a RETI"),
        ("BH-15", "the reset vector at APP_ORIGIN is an LJMP into the image"),
        ("BH-16", "the identity record at APP_ORIGIN + 0x200 is unchanged"),
        ("BH-17", "every enabled interrupt points at a handler, not at a RETI "
                  "stub"),
    )
    try:
        explicit = _hex_explicit_bytes(hex_text)
    except ImageValidationError as error:
        detail = "HEX does not parse: %s" % error
        return [Check(check_id, description, False, detail)
                for check_id, description in descriptions]

    problems = []
    for number in range(BOOTAPP_VECTOR_SLOTS):
        address = app_origin + RESET_LJMP_BYTES + VECTOR_INTERVAL * number
        reason = _check_vector_slot(number, address, explicit)
        if reason is not None:
            problems.append(reason)
    detail = ("; ".join(problems[:5])
              + ("; %d slot(s) wrong" % len(problems) if len(problems) > 5
                 else "")) if problems else (
        "%d slots 0x%06X..0x%06X, all LJMP or RETI"
        % (BOOTAPP_VECTOR_SLOTS, app_origin + RESET_LJMP_BYTES,
           app_origin + RESET_LJMP_BYTES
           + VECTOR_INTERVAL * BOOTAPP_VECTOR_SLOTS - 1))
    results = [Check("BH-14", descriptions[0][1], not problems, detail)]

    reset = "entry byte 0x%06X" % app_origin
    if app_origin not in explicit:
        results.append(Check("BH-15", descriptions[1][1], False,
                             "%s is not present in the HEX" % reset))
    else:
        opcode = explicit[app_origin]
        target = image_manifest.APP_BANK | (explicit.get(app_origin + 1, 0) << 8) \
            | explicit.get(app_origin + 2, 0)
        inside = APP_ORIGIN <= target < APP_LIMIT
        results.append(Check(
            "BH-15", descriptions[1][1],
            opcode == LJMP_OPCODE and inside and target in explicit,
            "%s=0x%02X target=0x%06X inside_window=%s landing_on_image_data=%s"
            % (reset, opcode, target, _yes(inside), _yes(target in explicit)),
        ))

    record_address = app_origin + BOOTAPP_IDENTITY_OFFSET
    expected = _identity_record_bytes(app_origin)
    actual = bytes(explicit.get(record_address + offset, 0xFF)
                   for offset in range(BOOTAPP_IDENTITY_BYTES))
    wrong = ["+0x%02X 0x%02X!=0x%02X" % (offset, actual[offset],
                                         expected[offset])
             for offset in range(BOOTAPP_IDENTITY_BYTES)
             if actual[offset] != expected[offset]]
    results.append(Check(
        "BH-16", descriptions[2][1], not wrong,
        "%s at 0x%06X; %s" % (actual.hex().upper(), record_address,
                              "; ".join(wrong) or "all 16 bytes match"),
    ))

    stub_vectors = []
    wrong_targets = []
    for number, (handler, what) in sorted(
            BOOTAPP_ENABLED_VECTOR_HANDLERS.items()):
        address = app_origin + RESET_LJMP_BYTES + VECTOR_INTERVAL * number
        opcode = explicit.get(address)
        if opcode != LJMP_OPCODE:
            stub_vectors.append(
                "vector %d (%s) holds 0x%02X instead of an LJMP"
                % (number, what, 0xFF if opcode is None else opcode))
            continue
        target = image_manifest.APP_BANK | (explicit.get(address + 1, 0) << 8) \
            | explicit.get(address + 2, 0)
        if not map_text:
            continue
        rows = [row for row in _parse_map_rows(map_text)
                if row.symbol.upper().startswith("?PR?" + handler + "?_?")]
        if not rows:
            wrong_targets.append("vector %d: no ?PR?%s?_ section in the map"
                                 % (number, handler))
        elif rows[0].start != target:
            wrong_targets.append(
                "vector %d (%s) jumps to 0x%06X, handler section starts at "
                "0x%06X" % (number, handler, target, rows[0].start))
    handler_list = ", ".join("%d %s" % (number, handler) for number, (handler, _)
                             in sorted(BOOTAPP_ENABLED_VECTOR_HANDLERS.items()))
    enabled_ok = not stub_vectors and not wrong_targets
    results.append(Check(
        "BH-17", descriptions[3][1], enabled_ok,
        ("%s: %s" % (handler_list,
                     "; ".join(stub_vectors + wrong_targets) or "all LJMP "
                     "and every target is the handler's own section")
         + ("" if map_text else " (no map: target address not compared)")),
    ))
    return results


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
    outside_window = [item for item in segments
                      if item[0] < APP_ORIGIN or item[1] >= APP_LIMIT]
    results.append(Check(
        "BH-03",
        "every code section is inside [0x%06X, 0x%06X)"
        % (APP_ORIGIN, APP_LIMIT),
        bool(startup) and not outside_window,
        "outside=%s; startup=%s"
        % ("; ".join("0x%06X-0x%06X %s" % item for item in outside_window)
           or "none",
           "; ".join("0x%06X-0x%06X %s" % item for item in startup)
           or "no start251 section"),
    ))

    app_sections = [item for item in segments if item[0] >= APP_ORIGIN]
    highest = max((item[1] for item in app_sections), default=0)
    results.append(Check(
        "BH-04",
        "linked application ends below the settings page 0x%06X" % APP_LIMIT,
        bool(app_sections) and highest < APP_LIMIT,
        "highest section end=0x%06X" % highest if highest else "no app section",
    ))

    # The table is the assembly file's, so the map must show one absolute
    # eight-byte ?PR?IV?n section per slot at APP_ORIGIN + 3 + 8n and nothing
    # else in that window.  A section with OFFS.. relocation is the compiler's
    # three-byte entry, which means NOINTVECTOR was not in effect.
    vector_rows = [
        row for row in _parse_map_rows(text)
        if re.search(r"\?PR\?IV\?\d+", row.symbol, re.I)
    ]
    invalid_vectors = []
    for row in vector_rows:
        number = int(re.search(r"\?PR\?IV\?(\d+)", row.symbol, re.I).group(1))
        # All absolute addresses of the image are the 0xFF0000 bank base plus
        # the CODE class offset the table source writes.
        expected = image_manifest.APP_BANK + VECTOR_OFFSET \
            + number * VECTOR_INTERVAL + RESET_LJMP_BYTES
        if (row.start != expected or row.start < APP_ORIGIN
                or row.length != VECTOR_INTERVAL
                or row.data_type.upper() != "BYTE"
                or row.relocation.upper() != "AT.."):
            invalid_vectors.append(
                "%s at 0x%06X len=%d %s (expected 0x%06X len=%d BYTE AT..)"
                % (row.symbol, row.start, row.length, row.relocation, expected,
                   VECTOR_INTERVAL))
    covered = {int(re.search(r"\?PR\?IV\?(\d+)", row.symbol, re.I).group(1))
               for row in vector_rows}
    missing_vectors = sorted(set(range(BOOTAPP_VECTOR_SLOTS)) - covered)
    results.append(Check(
        "BH-05",
        "the map holds one 8-byte AT.. ?PR?IV?n section per slot at "
        "APP_ORIGIN + 3 + 8n",
        not invalid_vectors and not missing_vectors
        and len(vector_rows) == BOOTAPP_VECTOR_SLOTS,
        "; ".join(invalid_vectors)
        or ("%d slots 0x%06X..0x%06X"
            % (len(vector_rows), vector_rows[0].start, vector_rows[-1].end)
            if vector_rows else "no ?PR?IV? sections")
        + ("; missing slots %s" % missing_vectors[:5] if missing_vectors else ""),
    ))

    reset_rows = [
        item for item in startup
        if item[0] == APP_ORIGIN and item[1] == APP_ORIGIN + 2
    ]
    results.append(Check(
        "BH-06",
        "custom START251 reset section is linked at 0x%06X" % APP_ORIGIN,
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

    objects = _map_object_modules(text)
    missing_objects = sorted(BOOTAPP_EXPECTED_OBJECTS - (objects or set()))
    extra_objects = sorted((objects or set()) - BOOTAPP_EXPECTED_OBJECTS)
    results.append(Check(
        "BH-08",
        "map links exactly the maintenance object set",
        objects is not None and not missing_objects and not extra_objects,
        "objects=%s missing=%s extra=%s"
        % (objects if objects is not None else "no INPUT MODULES section",
           missing_objects or "none", extra_objects or "none"),
    ))
    return results


def _hex_explicit_bytes(hex_text: str) -> dict[int, int]:
    """Return ``{absolute address: byte}`` for a HEX file's data records.

    The record-level rules (checksum, declared length, hexadecimal digits) are
    the Task 2a ``image_manifest._parse_record``.  Only the base-address
    folding is local, and it has to be: ``validate_bootapp_hex`` is bound to
    the deployed application window and to its own reset-vector rule, so it
    cannot read a synthetic fixture moved to another origin.
    """
    explicit: dict[int, int] = {}
    base = 0
    for line_number, line in enumerate(hex_text.splitlines(), 1):
        if not line.strip():
            continue
        offset, record_type, data = _parse_record(line, line_number)
        if record_type == 0x00:
            for index, value in enumerate(data):
                explicit[base + offset + index] = value
        elif record_type == 0x02:
            base = int.from_bytes(data, "big") << 4
        elif record_type == 0x04:
            base = int.from_bytes(data, "big") << 16
        elif record_type == 0x01:
            break
    return explicit


def check_bh09_identity_record(
    map_text: str,
    hex_text: str,
    app_origin: int,
    identity_offset: int = BOOTAPP_IDENTITY_OFFSET,
    record_size: int = BOOTAPP_IDENTITY_BYTES,
    link_log: str = "",
) -> list[Check]:
    """Prove one linked BootApp map+HEX pair carries the marker identity record.

    The five questions are the G8/G9 review of one image, and every one of them
    is answered from the artifacts alone:

    * ``BH-09`` the identity record is exactly one absolute ``BYTE AT..`` CODE
      section of ``record_size`` bytes at ``app_origin + identity_offset``;
    * ``BH-10`` the reset section is the relocated local START251 at
      ``app_origin``, with ``OFFS..`` relocation and its three reset bytes;
    * ``BH-11`` the link ran without ``WARNING L30`` and without
      ``*** OVERLAP ***``;
    * ``BH-12`` the record clears the 32-slot interrupt-vector window at the
      code base and ends below the settings page;
    * ``BH-13`` the HEX contains every one of those bytes explicitly, so the
      record is image data and not something the loader could synthesize.

    ``app_origin`` is the caller's expectation, so a stale value fails here:
    that is how a moved layout is caught.  ``link_log`` is the linker's own
    stdout when it is available; the map repeats the same warning lines, so
    both are searched.
    """
    results: list[Check] = []
    identity_address = app_origin + identity_offset
    record_end = identity_address + record_size - 1
    rows = _parse_map_rows(map_text)

    identity_rows = [row for row in rows
                     if row.symbol.upper() == BOOTAPP_IDENTITY_SYMBOL]
    if len(identity_rows) == 1:
        row = identity_rows[0]
        identity_ok = (
            row.start == identity_address
            and row.end == record_end
            and row.length == record_size
            and row.span == record_size
            and row.data_type.upper() == "BYTE"
            and row.relocation.upper() == "AT.."
            and row.section_class.upper() == "CODE"
        )
        identity_detail = "%s; expected 0x%06X-0x%06X len=%d BYTE AT.. CODE" % (
            row.describe(), identity_address, record_end, record_size)
    else:
        identity_ok = False
        identity_detail = "%d %s section(s): %s" % (
            len(identity_rows), BOOTAPP_IDENTITY_SYMBOL,
            "; ".join(row.describe() for row in identity_rows) or "none")
    results.append(Check(
        "BH-09",
        "identity record is one absolute BYTE AT.. CODE section at "
        "APP_ORIGIN + 0x%X" % identity_offset,
        identity_ok,
        identity_detail,
    ))

    startup_rows = [row for row in rows
                    if row.symbol.upper() == BOOTAPP_STARTUP_SYMBOL.upper()]
    reset_end = app_origin + RESET_LJMP_BYTES - 1
    startup_ok = (
        len(startup_rows) == 1
        and startup_rows[0].start == app_origin
        and startup_rows[0].end == reset_end
        and startup_rows[0].relocation.upper() == "OFFS.."
        and startup_rows[0].section_class.upper() == "CODE"
    )
    results.append(Check(
        "BH-10",
        "relocated START251 reset section is at APP_ORIGIN and is OFFS.. CODE",
        startup_ok,
        (startup_rows[0].describe() if len(startup_rows) == 1
         else "%d %s section(s): %s" % (
             len(startup_rows), BOOTAPP_STARTUP_SYMBOL,
             "; ".join(row.describe() for row in startup_rows) or "none"))
        + "; expected 0x%06X-0x%06X OFFS.. CODE" % (app_origin, reset_end),
    ))

    l30_sources = [name for name, source in (("link log", link_log),
                                             ("map", map_text))
                   if "WARNING L30" in source]
    overlap = "*** OVERLAP ***" in map_text
    results.append(Check(
        "BH-11",
        "link ran without WARNING L30 and without *** OVERLAP ***",
        not l30_sources and not overlap,
        "WARNING L30 in %s; overlap=%s"
        % (", ".join(l30_sources) or "neither", _yes(overlap)),
    ))

    vector_window = (app_origin + RESET_LJMP_BYTES,
                     app_origin + RESET_LJMP_BYTES
                     + VECTOR_INTERVAL * BOOTAPP_VECTOR_SLOTS)
    outside_vectors = (record_end < vector_window[0]
                       or identity_address >= vector_window[1])
    below_manifest = record_end < APP_LIMIT
    results.append(Check(
        "BH-12",
        "identity record clears the interrupt vectors and the settings page",
        outside_vectors and below_manifest,
        "record=0x%06X-0x%06X vector_window=0x%06X-0x%06X outside=%s "
        "below_settings_page=0x%06X=%s"
        % (identity_address, record_end, vector_window[0], vector_window[1] - 1,
           _yes(outside_vectors), APP_LIMIT, _yes(below_manifest)),
    ))

    try:
        explicit = _hex_explicit_bytes(hex_text)
    except ImageValidationError as error:
        hex_ok = False
        hex_detail = "HEX does not parse: %s" % error
    else:
        missing = [address for address in range(identity_address, record_end + 1)
                   if address not in explicit]
        hex_ok = not missing
        hex_detail = "%d/%d bytes explicit at 0x%06X" % (
            record_size - len(missing), record_size, identity_address)
        if missing:
            hex_detail += "; missing " + ", ".join("0x%06X" % address
                                                  for address in missing)
    results.append(Check(
        "BH-13",
        "HEX carries every identity-record byte explicitly",
        hex_ok,
        hex_detail,
    ))
    return results


@dataclass(frozen=True)
class ImageMeasure:
    """Measured code/constant extent of one linked C251 image."""

    path: str
    sections: int
    bytes_used: int
    program_code: int
    program_const: int
    lowest: int
    highest: int
    reset_start: int | None
    has_startup: bool
    vectors: int

    @property
    def program_bytes(self) -> int:
        return self.program_code + self.program_const

    def describe(self) -> str:
        return (
            "%s range=0x%06X..0x%06X sections=%d bytes=%d "
            "(program code=%d const=%d) reset=%s startup=%s vectors=%d"
            % (os.path.relpath(self.path, REPO), self.lowest, self.highest,
               self.sections, self.bytes_used, self.program_code,
               self.program_const,
               "0x%06X" % self.reset_start if self.reset_start is not None
               else "missing",
               "yes" if self.has_startup else "no", self.vectors)
        )


_PROGRAM_SIZE_RE = re.compile(r"Program Size:.*?const=(\d+)\s+code=(\d+)")
_APP_ORIGIN_RE = re.compile(
    r"#define\s+ESCUPDATE_APP_ORIGIN\s+0x([0-9A-Fa-f]+)[uUlL]*")


def _program_size(text: str) -> tuple[int, int] | None:
    """Return ``(code, const)`` from an L251 ``Program Size`` line."""
    match = _PROGRAM_SIZE_RE.search(text)
    if match is None:
        return None
    return int(match.group(2)), int(match.group(1))


def _measure_image(map_path: str) -> ImageMeasure | None:
    """Measure one map, or None when it is absent or unparsable."""
    if not os.path.isfile(map_path):
        return None
    text = _read(map_path)
    segments = _parse_map_segments(text)
    program = _program_size(text)
    if not segments or program is None:
        return None
    symbols = [item[2].upper() for item in segments]
    reset_start = next(
        (item[0] for item in segments if "?CO?START251" in item[2].upper()),
        None,
    )
    return ImageMeasure(
        path=map_path,
        sections=len(segments),
        bytes_used=sum(end - start + 1 for start, end, _symbol in segments),
        program_code=program[0],
        program_const=program[1],
        lowest=min(item[0] for item in segments),
        highest=max(item[1] for item in segments),
        reset_start=reset_start,
        has_startup=any(symbol.startswith("?C_C51STARTUP") for symbol in symbols),
        vectors=len([symbol for symbol in symbols
                     if re.search(r"\?PR\?IV\?\d+", symbol)]),
    )


def _project_source_basenames(path: str) -> set[str]:
    """Return the lower-case source file names a project links."""
    if not os.path.isfile(path):
        return set()
    return {
        os.path.basename(value.replace("\\", "/")).lower()
        for value in (node.text or "" for node in _parse(path).iter("FilePath"))
        if value.strip()
    }


def _page_aligned(value: int, page: int = IAP_PAGE_BYTES) -> int:
    return (value + page - 1) // page * page


def _loader_window_layout(project_path: str,
                          header_path: str) -> tuple[int | None, str]:
    """Derive the loader window from the shared header and the loader target.

    Returns ``(app_origin, detail)``.  ``app_origin`` is None unless the header
    parses and the loader target keeps the untouched origin, reserve and
    no-relocation controls, so a caller can never compute a window from a
    layout that already moved.
    """
    notes: list[str] = []
    app_origin: int | None = None

    if os.path.isfile(header_path):
        match = _APP_ORIGIN_RE.search(_read(header_path))
        if match is None:
            notes.append("no ESCUPDATE_APP_ORIGIN define in %s"
                         % os.path.relpath(header_path, REPO))
        else:
            app_origin = int(match.group(1), 16)
            notes.append("ESCUPDATE_APP_ORIGIN=0x%06X" % app_origin)
    else:
        notes.append("missing %s" % os.path.relpath(header_path, REPO))

    if not os.path.isfile(project_path):
        return None, "; ".join(notes + ["missing %s"
                                        % os.path.relpath(project_path, REPO)])
    try:
        target = _single_target(_parse(project_path))
    except ET.ParseError as error:
        return None, "; ".join(notes + ["unparsable project: %s" % error])
    if target is None:
        return None, "; ".join(notes + ["expected exactly one loader target"])

    cpu = _text(target, "Cpu")
    origin_ok = "IROM(0xFF0000-0xFFFFFF)" in cpu
    controls = " ".join(_c251_controls(target)).upper()
    code_base = _normalise_hex(_text(target, "CodeBaseAddress"))
    no_relocation = "INTVECTOR" not in controls and not code_base
    reserve_text = _text(target, "ReserveString")
    reserve_ok = False
    try:
        ranges = _parse_ranges(reserve_text)
    except ValueError as error:
        notes.append("reserve %r: %s" % (reserve_text or "missing", error))
    else:
        if app_origin is not None:
            # The loader may use everything below the application origin, so
            # reserving any of that window (for example 0xFF0000-0xFFFFFF)
            # breaks the layout even though it still covers the app tail.
            reserve_ok = _covers_exactly(ranges, app_origin, PROTECTED_LIMIT)
        notes.append("reserve=%r" % reserve_text)
    notes.append("IROM_origin_ok=%s no_relocation=%s reserve_exact_app_tail=%s"
                 % (_yes(origin_ok), _yes(no_relocation), _yes(reserve_ok)))

    if not (origin_ok and no_relocation and reserve_ok):
        app_origin = None
    return app_origin, "; ".join(notes)


def _yes(value: bool) -> str:
    return "yes" if value else "no"


def check_loader_capacity(loader_proj: str = LOADER_PROJ,
                          loader_map: str = LOADER_MAP,
                          bootapp_proj: str = BOOTAPP_PROJ,
                          bootapp_map: str = BOOTAPP_MAP,
                          header: str = PROTOCOL_HEADER) -> list[Check]:
    """Measure the retired loader window against the maintenance boundary.

    Historical evidence, not a gate on the deployed image: the loader is
    archived, so ``LOADER_APP_ORIGIN`` is the window this measures.
    """
    results: list[Check] = []

    app_origin, layout_detail = _loader_window_layout(loader_proj, header)
    window = app_origin - LOADER_ORIGIN if app_origin is not None else 0
    results.append(Check(
        "BC-01",
        "archived loader window is [0xFF0000, ESCUPDATE_APP_ORIGIN) below "
        "0x%06X" % LOADER_APP_ORIGIN,
        app_origin == LOADER_APP_ORIGIN and window > 0,
        "%s; window=0x%X bytes=%d; expected loader app origin=0x%06X"
        % (layout_detail, window, window, LOADER_APP_ORIGIN),
        always_detail=True,
    ))

    loader = _measure_image(loader_map)
    results.append(Check(
        "BC-02",
        "loader map artifact is present and reports a Program Size",
        loader is not None,
        loader.describe() if loader is not None else
        "no %s; run the documented no-flash UV4 build"
        % os.path.relpath(loader_map, REPO),
        always_detail=True,
    ))

    loader_used = loader.bytes_used if loader is not None else 0
    loader_free = window - loader_used if window > 0 else 0
    loader_inside = (
        loader is not None and loader.lowest >= LOADER_ORIGIN
        and loader.highest < LOADER_ORIGIN + window
    )
    results.append(Check(
        "BC-03",
        "loader image is measured inside its window and matches its own sections",
        loader is not None and loader_inside
        and loader.bytes_used == loader.program_bytes
        and loader.reset_start == LOADER_ORIGIN and loader.has_startup
        and window > 0,
        "%s; inside_window=%s sections_match_program_size=%s used=%d free=%d"
        % (loader.describe() if loader is not None else "no map",
           _yes(loader_inside),
           _yes(loader is not None and loader.bytes_used == loader.program_bytes),
           loader_used, loader_free),
        always_detail=True,
    ))

    bootapp = _measure_image(bootapp_map)
    results.append(Check(
        "BC-04",
        "maintenance-boundary map artifact is present and reports a Program Size",
        bootapp is not None,
        bootapp.describe() if bootapp is not None else
        "no %s; run the documented no-flash UV4 build"
        % os.path.relpath(bootapp_map, REPO),
        always_detail=True,
    ))

    bootapp_inside = (
        bootapp is not None and bootapp.lowest >= APP_ORIGIN
        and bootapp.highest < APP_LIMIT
    )
    required = bootapp.bytes_used if bootapp is not None else 0
    results.append(Check(
        "BC-05",
        "maintenance boundary is measured inside [0x%06X, 0x%06X)"
        % (APP_ORIGIN, APP_LIMIT),
        bootapp is not None and bootapp_inside
        and bootapp.bytes_used == bootapp.program_bytes
        and bootapp.reset_start == APP_ORIGIN and bootapp.has_startup,
        "%s; inside_app_window=%s sections_match_program_size=%s required=%d"
        % (bootapp.describe() if bootapp is not None else "no map",
           _yes(bootapp_inside),
           _yes(bootapp is not None
                and bootapp.bytes_used == bootapp.program_bytes),
           required),
        always_detail=True,
    ))

    bootapp_sources = _project_source_basenames(bootapp_proj)
    bootapp_objects = (_map_object_modules(_read(bootapp_map))
                       if os.path.isfile(bootapp_map) else None)
    in_project = sorted(set(bootapp_sources) & set(LOADER_ONLY_SOURCES))
    # ``_map_object_modules`` strips the ``.obj`` suffix, so a module name is
    # the source basename without its extension.
    in_map = sorted(
        name + ".c" for name in (bootapp_objects or set())
        if name + ".c" in LOADER_ONLY_SOURCES
    ) if bootapp_objects is not None else ["no INPUT MODULES section"]
    results.append(Check(
        "BC-06",
        "the measured boundary excludes the loader-only sources",
        not in_project and not in_map,
        "project=%s map=%s" % (in_project or "no loader-only source",
                               in_map or "no loader-only object"),
        always_detail=True,
    ))

    loader_sources = _project_source_basenames(loader_proj)
    linked_drivers = sorted(
        name for name in UNLINKED_DRIVER_SOURCES
        if name in loader_sources or name in bootapp_sources
    )
    results.append(Check(
        "BC-07",
        "neither loader profile links the flash or UART driver",
        os.path.isfile(BOOTLOADER_IAP_SOURCE) and not linked_drivers,
        "linked=%s; bootloader_iap.c present=%s"
        % (linked_drivers or "none", _yes(os.path.isfile(BOOTLOADER_IAP_SOURCE))),
        always_detail=True,
    ))

    proven = (app_origin == LOADER_APP_ORIGIN and loader is not None
              and bootapp is not None)
    fits = proven and 0 < required <= window
    minimum_origin = _page_aligned(LOADER_ORIGIN + required) if required else 0
    if fits:
        verdict = (
            "FITS: measured maintenance boundary %d B inside the %d B loader "
            "window [0x%06X, 0x%06X) with %d B to spare, kept clear of the "
            "measured loader image's %d B (ends 0x%06X); minimum page-aligned "
            "APP_ORIGIN for this boundary alone would be 0x%06X, and the "
            "adopted 0x%06X leaves %d B for the loader-only glue"
            % (required, window, LOADER_ORIGIN, app_origin, window - required,
               loader_used, loader.highest, minimum_origin, LOADER_APP_ORIGIN,
               LOADER_APP_ORIGIN - LOADER_ORIGIN - loader_used)
        )
    elif proven:
        verdict = (
            "OVERFLOW: measured maintenance boundary %d B > loader window %d B; "
            "shortfall %d B before any loader-only glue, %d B beyond the "
            "current image's %d B free; minimum page-aligned APP_ORIGIN for "
            "this maintenance boundary alone would be 0x%06X against the "
            "implemented 0x%06X"
            % (required, window, required - window, required - loader_free,
               loader_free, minimum_origin, LOADER_APP_ORIGIN)
        )
    else:
        verdict = ("UNPROVEN: layout or map evidence is missing, so no capacity "
                   "claim is made")
    results.append(Check(
        "BC-08",
        "capacity verdict: the loader window holds the measured stack",
        fits,
        verdict,
        always_detail=True,
    ))
    return results


def validate_projects(bootapp_path: str = BOOTAPP_PROJ,
                      directapp_path: str = DIRECTAPP_PROJ,
                      vectors_path: str = BOOTAPP_VECTORS) -> list[Check]:
    return (check_bootapp_project(bootapp_path)
            + check_directapp_project(directapp_path)
            + [check_bootapp_vector_table(vectors_path)])


def main(argv: list[str] | None = None) -> int:
    import argparse

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--static-only", action="store_true",
                        help="skip the optional HEX/map artifact and capacity "
                             "checks")
    parser.add_argument("--identity-map",
                        help="linked BootApp map to check as an identity-record "
                             "carrier (BH-09..BH-13)")
    parser.add_argument("--identity-hex",
                        help="HEX belonging to --identity-map")
    parser.add_argument("--identity-origin", default="0x%06X" % APP_ORIGIN,
                        help="expected BootApp origin for --identity-map "
                             "(default 0x%06X, the application window)"
                             % APP_ORIGIN)
    parser.add_argument("--vector-hex",
                        help="HEX to check as an interrupt-vector-table image "
                             "(BH-14..BH-17)")
    parser.add_argument("--vector-origin", default="0x%06X" % APP_ORIGIN,
                        help="origin of --vector-hex (default 0x%06X)"
                             % APP_ORIGIN)
    args = parser.parse_args(argv)

    results = validate_projects()
    if not args.static_only:
        results += check_bootapp_artifacts()
        results += check_loader_capacity()
    if args.identity_map or args.identity_hex:
        if not (args.identity_map and args.identity_hex):
            parser.error("--identity-map and --identity-hex must be given together")
        try:
            origin = int(args.identity_origin, 0)
        except ValueError:
            parser.error("--identity-origin must be an integer, e.g. 0x%06X"
                         % APP_ORIGIN)
        results += check_bh09_identity_record(
            _read(args.identity_map), _read(args.identity_hex), origin)
    if args.vector_hex:
        try:
            vector_origin = int(args.vector_origin, 0)
        except ValueError:
            parser.error("--vector-origin must be an integer, e.g. 0x%06X"
                         % APP_ORIGIN)
        results += check_vector_table(_read(args.vector_hex), vector_origin)

    width = max(len(item.check_id) for item in results)
    for item in results:
        line = "%-*s  %-4s  %s" % (width, item.check_id, item.status, item.description)
        if item.detail and (item.always_detail or not item.ok):
            line += "\n%s  %s" % (" " * width, item.detail)
        print(line)

    failures = sum(1 for item in results if not item.ok)
    print("\n%d checks, %d failure(s)" % (len(results), failures))
    print("Static profile/artifact evidence only; no build, flash or hardware action.")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
