#!/usr/bin/env python3
"""Build and verify the release images: one standalone application image.

What it produces
----------------
    firmware/BootApp/release/bootapp.hex                  (+ .map)

    with --node N (one directory per node, nothing else is written):
    firmware/release/node<N>/bootapp_node<N>.hex          (+ .map)

Each directory also gets ``SHA256SUMS`` and ``provenance.json``.

The image is the whole firmware.  It is linked at the code-bank base
``0xFF0000`` with the reset ``LJMP`` at ``0xFF0000`` and the C251 interrupt
vectors from ``0xFF0003`` on, and it must end below the AM32 settings page at
``0xFFF800``.  There is no loader in front of it, no boot window, no manifest
page and no merged loader+app install image: the 0xFF5000 layout put the
application in an "EEPROM data area" the part does not have there, so the
application never landed where the loader looked for it.  See
``docs/FLASHING.md``.

Without ``--node`` the image is **universal**: one file, flashed onto every
node, with the address taken from the 16-byte "ESCN" record at ``0x00FFFA00``
(``firmware/Src/esc_node_config.c``), which survives a full-chip ISP of the
program area, so the same HEX turns into node 1..6 through ``PROV_ASSIGN`` on
the bench (``docs/ESC_BUS_PROTOCOL.md`` §6.5).

``--node N`` is the other half of that choice: the application is compiled with
``ESCBUS_FIXED_NODE=N``, so it answers as node N from reset and never reads the
identity page (see ``firmware/Inc/esc_node_config.h``).  One image per node,
selected by the operator, with no provisioning step at all.

What the image contains
-----------------------
The full AM32 application with the ESC Bus parser, the CN3.2 receive route and
the running-application maintenance entry.  The power stage is enabled and
throttle/arming come from the ESC Bus CTRL frame (``firmware/Src/escbus_app.c``).
There is no bench harness in the image -- no ``DIRECT_APP_BENCH_RUN``, no fixed
throttle, no ``BENCH_DUTY_CEILING`` 10 % clamp.  ``DIRECT_APP_MOTOR_ENABLE_ACK=1``
and the four ``*_CLOSED`` declarations are the acknowledgements
``directAppMotorEnablePermitted()`` reads; ``main()`` still forces the disarmed
state first, and ``armed`` is only set after one second of zero throttle from
the bus.

Archived, not built here
------------------------
``make_install_image.py`` and the complete loader in ``firmware/Bootloader``
stay in the tree as archive material (tag ``archive/bootloader-2026-11``).  This
script no longer builds the loader, the diagnostic loader or a merged install
image, and nothing it writes carries one.

Why a /tmp build tree
---------------------
UV4 writes objects, listings and the map next to the project.  The projects
here are generated into a temporary directory that mirrors the repository with
symlinks, so the compiler reads the real sources and writes nothing into
``firmware/``.  The artifacts are copied out afterwards; the temporary tree is
removed unless ``--keep-work`` is given.

Why the logs are sanitized
--------------------------
UV4 can print licence material (support period, CID/PSN, expiry) on stdout and
into the ``-o`` log.  Nothing from that may reach a file in this repository, so
every captured line goes through ``sanitize_log()`` before it is inspected,
printed or recorded.  Only the ``Program Size`` line and warning counts are
recorded in ``provenance.json``; the raw log is never written anywhere.

Usage
-----
    python3 firmware/Bootloader/tools/build_release_images.py
    python3 firmware/Bootloader/tools/build_release_images.py --node 3

Host-only build script: no ISP, no serial port, no hardware and no flashing.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
BOOTLOADER_DIR = os.path.dirname(HERE)
FW = os.path.dirname(BOOTLOADER_DIR)
REPO = os.path.dirname(FW)

APP_RELEASE = os.path.join(FW, "BootApp", "release")
# Per-node images get one directory each, so a --node run can never overwrite a
# universal image or its SHA256SUMS/provenance.json.
NODE_RELEASE_ROOT = os.path.join(FW, "release")

DIRECTAPP_PROJECT = os.path.join(FW, "DirectApp", "AI8051U_DirectApp.uvproj")

WINE_PREFIX = os.path.expanduser("~/.local/share/c251-wine")
UV4 = os.path.join(WINE_PREFIX, "drive_c", "users", "Sighthesia", "AppData",
                   "Local", "Keil_v5", "UV4", "UV4.exe")
# The compiler version this tree is built with.  Recorded in provenance.json so
# an artifact can be traced to a toolchain, not only to a source revision.
TOOLCHAIN = "Keil C251 V5.60 (UV4 via Wine, WINEPREFIX ~/.local/share/c251-wine)"
BUILD_TIMEOUT_S = 900

# ---- the measured layout (checked against the protocol header at run time) ---
# The image is the whole firmware, so it starts at the code-bank base and stops
# below the settings page.  Neither value is a knob: CODE_BASE is the 64 KiB
# code area's first byte and SETTINGS_PAGE is EEPROM_START_ADD from
# firmware/Inc/targets.h.
CODE_BASE = 0x00FF0000
SETTINGS_PAGE = 0x00FFF800
IDENTITY_OFFSET = 0x200
IDENTITY_LEN = 16
RESET_BYTES = 3
# The interrupt table bootapp_vectors.a51 emits: slot n is eight bytes at
# CODE_BASE + 3 + 8n, up to the last slot that fits below the identity record
# (slot 62 ends at +0x1FA, slot 63 would start at +0x1FB and run over it).
VECTOR_INTERVAL = 8
VECTOR_SLOTS = (IDENTITY_OFFSET - RESET_BYTES) // VECTOR_INTERVAL

# One image per run.  The name is the file stem; --node appends the node number.
APP_BASE = "bootapp"

# A pinned build answers as this node and never reads the identity page.  0 is
# the "unassigned" state, never a pin; esc_node_config.h refuses anything
# outside this range at compile time.
NODE_FIRST = 1
NODE_LAST = 6
FIXED_NODE_DEFINE = "ESCBUS_FIXED_NODE"

# Files this script used to emit and no longer does.  Removed before a build so
# a stale loader, a merged install image or a removed BootApp profile cannot be
# mistaken for the single standalone image this script now produces.
OBSOLETE_IMAGE_PATTERNS = re.compile(
    r"^(?:bootloader(?:_node[1-6]|_diag)?"
    r"|install_node[1-6]"
    r"|bootapp_flight(?:_node[1-6])?"
    r"|bootapp_(?:safe|bench)(?:_node[1-6])?)\.(?:hex|map)$")


def node_release_dir(node: int) -> str:
    """Directory holding the image of one pinned node."""
    return os.path.join(NODE_RELEASE_ROOT, "node%d" % node)


def image_base(node) -> str:
    """File stem: universal, or per node with --node."""
    return APP_BASE if node is None else "%s_node%d" % (APP_BASE, node)


# ---- the source set --------------------------------------------------------

# The application target is the DirectApp target's own source list plus the
# running-application maintenance entry, the hand-off mailbox it calls and the
# node identity module, the local reset startup and the interrupt vector table.
#
# The vector table is its own file because the hardware fetches 0xFF0003 + 8n
# for every interrupt and the standalone image has no loader in front of it to
# supply those entries: `bootapp_vectors.a51` owns all of them, which is why
# the C251 control below is NOINTVECTOR and not INTVECTOR.
BOOTAPP_EXTRA_SOURCES = (
    ("bootapp_runtime_maint.c", "1", "..\\BootApp\\Src\\bootapp_runtime_maint.c"),
    ("bootloader_handoff_mailbox.c", "1",
     "..\\Bootloader\\Src\\bootloader_handoff_mailbox.c"),
    ("esc_node_config.c", "1", "..\\Src\\esc_node_config.c"),
    ("START251.A51", "2", "..\\BootApp\\START251.A51"),
    ("bootapp_vectors.a51", "2", "..\\BootApp\\bootapp_vectors.a51"),
)

BOOTAPP_INCLUDES = ("..\\Inc;..\\BootApp\\Inc;..\\Bootloader\\Inc;"
                    "..\\Mcu\\8051u\\Inc;..\\AM32Core\\compat")

# ESC Bus contract for the application, per node.  COMPACT_CTRL stays off so
# the legacy parser (which is what dispatches MAINT requests) is the only
# interpretation of the byte stream.
BOOTAPP_ESC_DEFINES = (
    "ESC_BUS_ENABLED=1",
    "ESC_BUS_P16_RX=1",
    "ESC_BUS_BOOTAPP_MAINT=1",
    # Set to 1 only for a bench image that answers "is the receive path alive"
    # on the lamp; never in a release build.
    "ESC_BUS_RX_DIAG=0",
    # 1 = bench image: CTRL.ARM arms the bridge without the zero-throttle
    # handshake, so a motor test can spin one node at a time. Never in a release.
    "ESCBUS_BENCH_ARM=0",
    "ESCBUS_VALUE_DIAG=0",
    "ESCBUS_BENCH_DRIVE=0",
)

# The motor-path acknowledgements ``directAppMotorEnablePermitted()`` reads.
# These are not bench switches: every one of them must be true for ``main()``
# to leave ``directAppSafeIdleLoop()``, and each is a declaration about the
# image, not a substitute for the runtime gate (the gate still runs).
#   DIRECT_APP_MOTOR_ENABLE_ACK  master acknowledgement; without it the gate
#                                refuses regardless of the four below.
#   DIRECT_APP_B2_CLOCK_CLOSED   the firmware-programmed 40 MHz HIRC is the
#                                clock this image runs on (24 kHz PWM, 500 kbaud
#                                UART1, TMR3 delays).  It is a risk
#                                acknowledgement: the frequency has not been
#                                measured on hardware.
#   DIRECT_APP_B3_INPUT_CLOSED   a throttle input exists.  In this image it is
#                                the ESC Bus CTRL frame on CN3.2, not a PWM
#                                capture pin.
#   DIRECT_APP_B4_CURRENT_CLOSED current sense is not a calibrated protection.
#                                Closing it accepts running without one; the
#                                image does not enable the current limiter.
#   DIRECT_APP_B5_CN3_CLOSED     the shared CN3 control protocol exists.  Here
#                                it is ESC Bus: CTRL on P1.6, maintenance on
#                                P1.7, parsed by ``escbus_app.c``.
# There is deliberately no DIRECT_APP_BENCH_RUN here: that define pulls in
# ``firmware/Src/bench_run.c``, which publishes a fixed throttle and clamps
# the duty cycle to BENCH_DUTY_CEILING.
BOOTAPP_FLIGHT_DEFINES = (
    "DIRECT_APP_MOTOR_ENABLE_ACK=1",
    "DIRECT_APP_B2_CLOCK_CLOSED=1",
    "DIRECT_APP_B3_INPUT_CLOSED=1",
    "DIRECT_APP_B4_CURRENT_CLOSED=1",
    "DIRECT_APP_B5_CN3_CLOSED=1",
)

# Licence material must never be written to a file or echoed.  The patterns are
# deliberately narrow: they only match the shapes a toolchain licence banner
# uses, so an ordinary build line ("0 Error(s)") is never redacted.
_LICENCE_RE = re.compile(
    r"(?i)(licen[cs]e|licen[cs]ing|support\s+period|maintenance\s+period"
    r"|\bpsn\b|\bcid\b|\bserial\s*(?:number|no\.?)|\bsn\s*[:=])")
_REDACTED = "<redacted: toolchain banner>"


class BuildError(RuntimeError):
    """Raised when the image fails to build or fails its layout assertions."""


# --------------------------------------------------------------------------
# log handling
# --------------------------------------------------------------------------
def sanitize_log(text: str) -> str:
    """Return ``text`` with every licence-bearing line replaced.

    Called on the captured UV4 output before anything is inspected, printed or
    recorded, so a licence banner can neither reach the operator's terminal nor
    a file this script writes.
    """
    lines = []
    for line in text.splitlines():
        if _LICENCE_RE.search(line):
            lines.append(_REDACTED)
        else:
            lines.append(line)
    return "\n".join(lines)


def _assert_no_licence_material(text: str, where: str) -> None:
    for line in text.splitlines():
        if _LICENCE_RE.search(line):
            raise BuildError("%s still contains toolchain licence material"
                             % where)


# --------------------------------------------------------------------------
# the mirrored work tree
# --------------------------------------------------------------------------
def mirror_work_tree(work: str) -> str:
    """Mirror ``firmware/`` into ``work/fw`` with one symlink per entry.

    The generated project keeps the repository's relative paths
    (``..\\Src\\main.c``, ``..\\Mcu\\8051u\\Inc``), so the mirror has to have the
    same shape.  Symlinks mean the compiler reads the real sources: no copy of
    any source file exists to drift from the repository.
    """
    fw = os.path.join(work, "fw")
    os.makedirs(fw)
    for entry in sorted(os.listdir(FW)):
        target = os.path.join(FW, entry)
        if not os.path.isdir(target):
            continue
        os.symlink(target, os.path.join(fw, entry))
    return fw


def _file_block(name: str, file_type: str, path: str) -> str:
    return (
        "            <File>\n"
        "              <FileName>%s</FileName>\n"
        "              <FileType>%s</FileType>\n"
        "              <FilePath>%s</FilePath>\n"
        "            </File>\n" % (name, file_type, path)
    )


def _replace_once(text: str, old: str, new: str, what: str) -> str:
    if text.count(old) != 1:
        raise BuildError("cannot patch %s: %d occurrence(s) of %r"
                         % (what, text.count(old), old))
    return text.replace(old, new)


def _first_target_only(text: str, next_target: str) -> str:
    """Truncate a two-target project text to its first ``<Target>`` block."""
    index = text.find(next_target)
    if index < 0:
        raise BuildError("no %r in the DirectApp project" % next_target)
    start = text.rfind("<Target>", 0, index)
    if start < 0:
        raise BuildError("no <Target> before %r" % next_target)
    # ``text[:start]`` already ends with the first target's own </Target>.
    return text[:start] + "  </Targets>\n\n</Project>\n"


def bootapp_project_text(node=None) -> str:
    """The application project: the DirectApp target at 0xFF0000, or pinned."""
    with open(DIRECTAPP_PROJECT, encoding="utf-8", errors="replace") as handle:
        text = handle.read()
    text = _first_target_only(text, "<TargetName>BenchRun</TargetName>")

    name = "BootApp"
    # No ESC_BUS_NODE_ADDRESS either: the universal image reads the identity
    # page at 0x00FFFA00 (esc_node_config_load) and every node address it puts
    # on the wire comes from there.  With --node N that read returns N, because
    # the same define is passed to this build and compiles the pinned half
    # instead.
    defines = list(BOOTAPP_ESC_DEFINES) + list(BOOTAPP_FLIGHT_DEFINES)
    if node is not None:
        defines.append("%s=%d" % (FIXED_NODE_DEFINE, node))

    text = _replace_once(text, "<TargetName>DirectApp</TargetName>",
                         "<TargetName>%s</TargetName>" % name, "BootApp target")
    text = _replace_once(text, "<OutputName>AI8051U_DirectApp</OutputName>",
                         "<OutputName>AI8051U_%s</OutputName>" % name,
                         "BootApp output name")
    # The DirectApp target already links the toolchain default startup at
    # 0xFF0000 and reserves exactly the settings tail; the application image
    # keeps the reserve and the local startup, and hands the interrupt vector
    # table to bootapp_vectors.a51 instead of to the compiler: NOINTVECTOR
    # stops C251 emitting its own three-byte `?PR?IV?n` entry per
    # INTERRUPT(n) function, and the assembly file emits eight bytes at every
    # 0xFF0003 + 8n.  INTVECTOR is not kept next to it because C251 rejects the
    # two controls together, and with vector generation off it would place
    # nothing.
    text = _replace_once(
        text,
        "              <MiscControls></MiscControls>\n"
        "              <Define></Define>\n"
        "              <Undefine></Undefine>\n"
        "              <IncludePath>..\\Inc;..\\Mcu\\8051u\\Inc;"
        "..\\AM32Core\\compat</IncludePath>\n",
        "              <MiscControls>NOINTVECTOR</MiscControls>\n"
        "              <Define>%s</Define>\n"
        "              <Undefine></Undefine>\n"
        "              <IncludePath>%s</IncludePath>\n"
        % (",".join(defines), BOOTAPP_INCLUDES),
        "BootApp C251 controls")
    # The DirectApp target already reserves exactly the settings tail and the
    # application image keeps it.  Asserted instead of rewritten: a change to
    # the source project must not silently widen the reserve over the code the
    # application image is allowed to use.
    if text.count("<ReserveString>0xFFF800-0xFFFFFF</ReserveString>") != 1:
        raise BuildError("the DirectApp target does not reserve exactly "
                         "0xFFF800-0xFFFFFF")
    text = _replace_once(text, "<CodeBaseAddress></CodeBaseAddress>",
                         "<CodeBaseAddress>0xFF0000</CodeBaseAddress>",
                         "BootApp code base")
    # The extra translation units belong with the application sources.
    anchor = ("            <File>\n"
              "              <FileName>escbus_tx.c</FileName>\n"
              "              <FileType>1</FileType>\n"
              "              <FilePath>..\\Src\\escbus_tx.c</FilePath>\n"
              "            </File>\n")
    extra = "".join(_file_block(*item) for item in BOOTAPP_EXTRA_SOURCES)
    return _replace_once(text, anchor, anchor + extra, "BootApp source list")


# --------------------------------------------------------------------------
# building
# --------------------------------------------------------------------------
def run_build(project: str, target: str, log_path: str) -> str:
    """Build one target with UV4 and return the sanitized log."""
    if not os.path.isfile(UV4):
        raise BuildError("no UV4 at %s" % UV4)
    env = dict(os.environ)
    env["WINEPREFIX"] = WINE_PREFIX
    command = ["wine", UV4, "-r", project, "-t", target, "-j0",
               "-o", log_path]
    try:
        subprocess.run(command, cwd=os.path.dirname(project), env=env,
                       capture_output=True, timeout=BUILD_TIMEOUT_S)
    except subprocess.TimeoutExpired as error:
        raise BuildError("build timed out after %ds" % BUILD_TIMEOUT_S) from error
    if not os.path.isfile(log_path):
        raise BuildError("UV4 wrote no log at %s" % log_path)
    with open(log_path, encoding="utf-8", errors="replace") as handle:
        text = sanitize_log(handle.read())
    _assert_no_licence_material(text, "the build log")
    return text


_PROGRAM_SIZE_RE = re.compile(
    r"Program Size:.*?data=(\S+)\s+edata\+hdata=(\S+)\s+xdata=(\S+)"
    r"\s+const=(\d+)\s+code=(\d+)")


def program_size(log_text: str) -> tuple[str, dict]:
    """Return the ``Program Size`` line and its numbers from a build log."""
    for line in log_text.splitlines():
        match = _PROGRAM_SIZE_RE.search(line)
        if match is None:
            continue
        return line.strip(), {
            "data": match.group(1),
            "edata_hdata": match.group(2),
            "xdata": match.group(3),
            "const": int(match.group(4)),
            "code": int(match.group(5)),
        }
    raise BuildError("no Program Size line in the build log")


def check_build_log(log_text: str, label: str) -> dict:
    """Assert the link succeeded cleanly; return the warning bookkeeping."""
    tail = [line for line in log_text.splitlines() if "Error(s)" in line]
    if not tail or "0 Error(s)" not in tail[-1]:
        raise BuildError("%s: build did not report 0 Error(s): %s"
                         % (label, tail[-1] if tail else "no Error(s) line"))
    warnings = re.search(r"(\d+) Warning\(s\)", tail[-1])
    l30 = log_text.count("WARNING L30")
    if l30:
        raise BuildError("%s: %d WARNING L30 line(s) in the link log"
                         % (label, l30))
    return {
        "error_line": tail[-1].strip(),
        "warnings": int(warnings.group(1)) if warnings else 0,
        "l30": l30,
    }


# --------------------------------------------------------------------------
# artifact checks (reusing the validators this tree already has)
# --------------------------------------------------------------------------
def _load_helpers():
    sys.path.insert(0, os.path.join(FW, "DirectApp", "tools"))
    sys.path.insert(0, HERE)
    import image_manifest
    from image_manifest import ImageValidationError, validate_bootapp_hex
    import verify_boot_profiles as vp
    return image_manifest, ImageValidationError, validate_bootapp_hex, vp


def _read(path: str) -> str:
    with open(path, encoding="utf-8", errors="replace") as handle:
        return handle.read()


def check_standalone_image(hex_path: str, map_path: str, label: str) -> dict:
    """Assert the standalone-image contract of one image from its map and HEX.

    The image is the whole firmware, so the layout rule is: the first byte is
    an ``LJMP`` at the code-bank base, and the highest used byte stays below
    the settings page.  The retired rule -- "highest byte below the application
    origin" -- described a 20 KiB loader window that this image does not have,
    and it is replaced here rather than relaxed.

    The HEX is accepted by ``image_manifest.validate_bootapp_hex()``, which owns
    the window, the reset vector and the record's presence.  The extra checks
    below exist so a drifted validator cannot silently accept an image this
    build is not allowed to produce, and so the identity record's content is
    read back from the image rather than assumed.
    """
    image_manifest, ImageValidationError, validate_bootapp_hex, vp = \
        _load_helpers()
    map_text = _read(map_path)
    hex_text = _read(hex_path)

    if "0 ERROR(S)" not in map_text:
        raise BuildError("%s: map does not report 0 ERROR(S)" % label)
    if "*** OVERLAP ***" in map_text:
        raise BuildError("%s: map reports *** OVERLAP ***" % label)
    if "WARNING L30" in map_text:
        raise BuildError("%s: map reports WARNING L30" % label)

    # The window the validator enforces must be this layout.  A validator that
    # still says 0xFF5000 would reject every image below; one that says
    # 0x1000000 would accept an image over the settings page.
    window = (image_manifest.APP_ORIGIN, image_manifest.APP_LIMIT)
    if window != (CODE_BASE, SETTINGS_PAGE):
        raise BuildError(
            "%s: image_manifest window is (0x%06X, 0x%06X), expected "
            "(0x%06X, 0x%06X)" % (label, window[0], window[1], CODE_BASE,
                                  SETTINGS_PAGE))

    identity_address = CODE_BASE + IDENTITY_OFFSET
    results = vp.check_bh09_identity_record(map_text, hex_text, CODE_BASE,
                                            IDENTITY_OFFSET, IDENTITY_LEN,
                                            link_log="")
    # BH-14..BH-17: the interrupt table itself.  Every slot at
    # 0xFF0003 + 8n must start with an LJMP or a RETI, the reset LJMP must
    # still land on image data and the identity record must be unchanged.
    # The map is passed so an enabled vector can be compared against the
    # address of the handler it claims to reach.
    results += vp.check_vector_table(hex_text, CODE_BASE, map_text)
    failures = [item for item in results if not item.ok]
    if failures:
        raise BuildError("%s: %s" % (label, "; ".join(
            "%s %s" % (item.check_id, item.detail) for item in failures)))

    try:
        image = validate_bootapp_hex(hex_path,
                                     required_explicit=(identity_address,
                                                        IDENTITY_LEN))
    except ImageValidationError as error:
        raise BuildError("%s: %s" % (label, error)) from error

    explicit = vp._hex_explicit_bytes(hex_text)
    lowest = min(explicit)
    highest = max(explicit)
    if lowest != CODE_BASE:
        raise BuildError("%s: HEX starts at 0x%06X, not at the code base "
                         "0x%06X" % (label, lowest, CODE_BASE))
    if highest >= SETTINGS_PAGE:
        raise BuildError("%s: HEX reaches 0x%06X, not below the settings page "
                         "0x%06X" % (label, highest, SETTINGS_PAGE))

    record = bytes(explicit[identity_address + offset]
                   for offset in range(IDENTITY_LEN))
    if record[:4] != b"ABIR" or record[8:12] != CODE_BASE.to_bytes(4, "little"):
        raise BuildError("%s: identity record is %s" % (label, record.hex()))

    return {
        "lowest_address": "0x%06X" % lowest,
        "highest_address": "0x%06X" % highest,
        "image_bytes": len(image.image_bytes),
        "entry_address": "0x%06X" % image.entry_address,
        "settings_headroom_bytes": SETTINGS_PAGE - (highest + 1),
        "identity_record": record.hex().upper(),
        "sha256_of_hex": image.raw_sha256,
    }


# --------------------------------------------------------------------------
# artifact writing
# --------------------------------------------------------------------------
def _copy_artifact(source: str, destination: str) -> str:
    shutil.copyfile(source, destination)
    with open(destination, "rb") as handle:
        return hashlib.sha256(handle.read()).hexdigest()


def write_sums(directory: str) -> None:
    """Write SHA256SUMS for every HEX/map in ``directory``."""
    lines = []
    for name in sorted(os.listdir(directory)):
        if not name.endswith((".hex", ".map")):
            continue
        with open(os.path.join(directory, name), "rb") as handle:
            lines.append("%s  %s" % (hashlib.sha256(handle.read()).hexdigest(),
                                     name))
    with open(os.path.join(directory, "SHA256SUMS"), "w",
              encoding="utf-8") as handle:
        handle.write("\n".join(lines) + "\n")


def _layout_checks() -> dict:
    """The check list every provenance.json carries."""
    return {
        "app": [
            "0 ERROR(S) in the map, no WARNING L30, no *** OVERLAP ***",
            "image starts at 0x%06X with an LJMP reset vector" % CODE_BASE,
            "highest byte below the settings page 0x%06X" % SETTINGS_PAGE,
            "BH-09..BH-13 identity record at 0x%06X"
            % (CODE_BASE + IDENTITY_OFFSET),
            "BH-14..BH-17 interrupt table: %d slots of 8 bytes at "
            "0x%06X + 3 + 8n, LJMP or RETI in every one, the enabled "
            "interrupts on their handler"
            % (VECTOR_SLOTS, CODE_BASE),
            "validate_bootapp_hex(required_explicit=(0x%06X, %d))"
            % (CODE_BASE + IDENTITY_OFFSET, IDENTITY_LEN),
        ],
    }


def _layout_block() -> dict:
    return {
        "app_origin": "0x%06X" % CODE_BASE,
        "app_limit": "0x%06X" % SETTINGS_PAGE,
        "max_image_bytes": "0x%04X" % (SETTINGS_PAGE - CODE_BASE),
        "identity_offset": "0x%03X" % IDENTITY_OFFSET,
        "identity_length": IDENTITY_LEN,
        "loader": "none (archived, tag archive/bootloader-2026-11)",
        "manifest_page": "none",
    }


def write_provenance(directory: str, entry: dict) -> None:
    document = {
        "generated_by": "firmware/Bootloader/tools/build_release_images.py",
        "toolchain": TOOLCHAIN,
        "kind": "app",
        "layout": _layout_block(),
        "checks": _layout_checks(),
        "universal_image": {
            "per_node_builds": False,
            "node_identity_page": "0x00FFFA00",
            "note": ("one HEX for every node; the ESC Bus address comes from "
                     "the ESCN record at 0x00FFFA00, written by PROV_ASSIGN"),
        },
        "images": [entry],
    }
    with open(os.path.join(directory, "provenance.json"), "w",
              encoding="utf-8") as handle:
        json.dump(document, handle, indent=1)
        handle.write("\n")


def write_node_provenance(directory: str, node: int, entry: dict) -> None:
    """Write the provenance of one per-node directory.

    ``kind`` is ``"node"``: this image is not interchangeable with the
    universal one, and a flash tool that cross-checks by name must be able to
    see which address the build was pinned to.
    """
    document = {
        "generated_by": "firmware/Bootloader/tools/build_release_images.py",
        "toolchain": TOOLCHAIN,
        "kind": "node",
        "node": node,
        "layout": _layout_block(),
        "checks": _layout_checks(),
        "fixed_node": {
            "define": "%s=%d" % (FIXED_NODE_DEFINE, node),
            "note": ("compile-time address: the application answers as this "
                     "node from reset; the identity page at 0x00FFFA00 is "
                     "never read and no PROV_ASSIGN is needed"),
        },
        "images": [entry],
    }
    with open(os.path.join(directory, "provenance.json"), "w",
              encoding="utf-8") as handle:
        json.dump(document, handle, indent=1)
        handle.write("\n")


# --------------------------------------------------------------------------
# the image
# --------------------------------------------------------------------------
def build_image(work: str, out_dir: str, node=None) -> dict:
    """Generate the project, build it, verify it and copy the artifacts out.

    ``node`` pins the ESC Bus address at compile time (ESCBUS_FIXED_NODE);
    ``None`` keeps the universal image that reads the identity page.
    """
    project_text = bootapp_project_text(node)
    target = "BootApp"
    base = image_base(node)
    output_name = "AI8051U_" + target

    # One project directory, one level below the mirrored ``firmware/``.  The
    # project reaches its sources through ``..\\Src`` and ``..\\BootApp``.
    project_dir = os.path.join(work, "fw", "proj_app")
    if not os.path.isdir(project_dir):
        os.makedirs(project_dir)
    project = os.path.join(project_dir, output_name + ".uvproj")
    with open(project, "w", encoding="utf-8") as handle:
        handle.write(project_text)

    log_path = os.path.join(project_dir, "build.log")
    log_text = run_build(project, target, log_path)
    bookkeeping = check_build_log(log_text, base)
    size_line, size = program_size(log_text)

    map_path = os.path.join(project_dir, "Listings", output_name + ".map")
    hex_path = os.path.join(project_dir, "Objects", output_name + ".hex")
    for path in (map_path, hex_path):
        if not os.path.isfile(path):
            raise BuildError("%s: UV4 produced no %s" % (base, path))

    detail = check_standalone_image(hex_path, map_path, base)

    hex_digest = _copy_artifact(hex_path, os.path.join(out_dir, base + ".hex"))
    map_digest = _copy_artifact(map_path, os.path.join(out_dir, base + ".map"))

    entry = {
        "hex": base + ".hex",
        "map": base + ".map",
        "target": target,
        "sha256": hex_digest,
        "map_sha256": map_digest,
        "program_size": size_line,
        "code": size["code"],
        "const": size["const"],
        "warnings": bookkeeping["warnings"],
        "defines": _defines_of(project_text),
    }
    if node is not None:
        entry["node"] = node
    entry.update(detail)
    return entry


def _defines_of(project_text: str) -> str:
    match = re.search(r"<Define>([^<]*)</Define>", project_text)
    return match.group(1) if match else ""


def remove_obsolete_images(directory: str) -> list:
    """Delete the images the removed loader/merged layouts used to emit.

    A stale ``install_node3.hex`` or ``bootloader_node3.hex`` next to the
    current image is worse than no file at all: it invites flashing a loader
    plus application pair onto a chip whose settings page is not reserved for
    it.  Only names this script used to write are touched.
    """
    removed = []
    for name in sorted(os.listdir(directory)):
        if not OBSOLETE_IMAGE_PATTERNS.match(name):
            continue
        os.remove(os.path.join(directory, name))
        removed.append(name)
    return removed


def _prepare(directory: str) -> None:
    if not os.path.isdir(directory):
        os.makedirs(directory)
    for name in remove_obsolete_images(directory):
        print("removed obsolete %s"
              % os.path.join(os.path.relpath(directory, REPO), name))


def build_node(work: str, node: int) -> int:
    """Build and verify the standalone image of one pinned node."""
    out_dir = node_release_dir(node)
    _prepare(out_dir)
    print("building node %d ..." % node, end=" ", flush=True)
    entry = build_image(work, out_dir, node)
    print("ok  code=%d const=%d highest=%s"
          % (entry["code"], entry["const"], entry["highest_address"]))
    write_sums(out_dir)
    write_node_provenance(out_dir, node, entry)
    print("%s in %s" % (entry["hex"], os.path.relpath(out_dir, REPO)))
    return 0


def build_universal(work: str) -> int:
    """Build and verify the universal (no fixed node) standalone image."""
    _prepare(APP_RELEASE)
    print("building universal image ...", end=" ", flush=True)
    entry = build_image(work, APP_RELEASE)
    print("ok  code=%d const=%d highest=%s"
          % (entry["code"], entry["const"], entry["highest_address"]))
    write_sums(APP_RELEASE)
    write_provenance(APP_RELEASE, entry)
    print("%s in %s" % (entry["hex"], os.path.relpath(APP_RELEASE, REPO)))
    return 0


def build_all(keep_work: bool, node=None) -> int:
    """Build one image: universal by default, or the node named by --node."""
    work = tempfile.mkdtemp(prefix="esc_release_")
    print("work tree: %s" % work)
    try:
        mirror_work_tree(work)
        if node is not None:
            return build_node(work, node)
        return build_universal(work)
    finally:
        if keep_work:
            print("kept work tree: %s" % work)
        else:
            shutil.rmtree(work, ignore_errors=True)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--node", type=int, choices=range(NODE_FIRST, NODE_LAST + 1),
                        metavar="{%d..%d}" % (NODE_FIRST, NODE_LAST),
                        help="build one node's image with ESCBUS_FIXED_NODE=N, "
                             "named bootapp_nodeN.hex in release/nodeN/ "
                             "(default: the universal image that reads the "
                             "identity page)")
    parser.add_argument("--keep-work", action="store_true",
                        help="keep the temporary build tree")
    args = parser.parse_args(argv)

    if not os.path.isfile(UV4):
        print("no UV4 at %s; the Keil C251 toolchain is not installed"
              % UV4, file=sys.stderr)
        return 2
    try:
        return build_all(args.keep_work, args.node)
    except BuildError as error:
        print("\nFAILED: %s" % error, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
