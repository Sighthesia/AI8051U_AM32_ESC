#!/usr/bin/env python3
"""Build and verify the release images: one loader and one BootApp.

What it produces
----------------
    firmware/Bootloader/release/bootloader.hex            (+ .map)
    firmware/Bootloader/release/bootloader_diag.hex       (+ .map, --diag)
    firmware/BootApp/release/bootapp_flight.hex           (+ .map)

    with --node N (one directory per node, nothing else is written):
    firmware/release/node<N>/bootloader_node<N>.hex        (+ .map)
    firmware/release/node<N>/bootapp_flight_node<N>.hex    (+ .map)
    firmware/release/node<N>/install_node<N>.hex           loader + flight app + manifest

Each directory also gets ``SHA256SUMS`` and ``provenance.json``.  Without
``--node`` these are **universal** images: one file per profile, flashed onto
every node, with the address taken from the 16-byte "ESCN" record at
``0x00FFFA00`` (``firmware/Src/esc_node_config.c``), which survives a full-chip
ISP of the program area, so the same HEX turns into node 1..6 through
``PROV_ASSIGN`` on the bench (``docs/ESC_BUS_PROTOCOL.md`` §6.5).

``--node N`` is the other half of that choice: the loader and the BootApp are
compiled with ``ESCBUS_FIXED_NODE=N``, so they answer as node N from reset and
never read the identity page (see ``firmware/Inc/esc_node_config.h``).  One
image per node, selected by the operator, with no provisioning step at all.

* **loader** -- the complete C251 bootloader: the reset entry, the runtime, the
  hardware and IAP backends, the validation/boot-window policy, the hand-off
  mailbox and stub, the R2 trampoline table, the node-identity record and the
  update stack (``escupdate_protocol.c``, ``escupdate_maint.c``,
  ``escupdate_maint_adapter.c``, ``escbus.c``, ``esc_node_config.c``).
* **flight BootApp** -- the full AM32 application relocated to
  ``ESCUPDATE_APP_ORIGIN`` with the ESC Bus parser, the CN3.2 receive route and
  the running-application maintenance entry.  This is the only BootApp profile:
  the power stage is enabled and throttle/arming come from the ESC Bus CTRL
  frame (``firmware/Src/escbus_app.c``).  There is no bench harness in the
  image -- no ``DIRECT_APP_BENCH_RUN``, no fixed throttle, no
  ``BENCH_DUTY_CEILING`` 10 % clamp.  ``DIRECT_APP_MOTOR_ENABLE_ACK=1`` and the
  four ``*_CLOSED`` declarations are the acknowledgements
  ``directAppMotorEnablePermitted()`` reads; ``main()`` still forces the
  disarmed state first, and ``armed`` is only set after one second of zero
  throttle from the bus.
* **diag loader** (``--diag`` only, never part of a default run) -- a
  diagnostic-only reduction of the loader: ``bootloader_diag_main.c`` plus the
  hardware backend, the validation clock/timer helpers, the node identity
  module and the ESC Bus parser.  No runtime engine, no IAP backend, no boot
  window, no update stack, no trampoline or hand-off stub; because there is no
  REMOVEUNUSED, the identity module's flash writer is linked but unreachable.
  It parses the byte stream and reports ``rx.state`` / ``frames_ok`` /
  ``frames_bad_crc`` / ``bytes_dropped`` on P4.1 as a time-multiplexed duty
  cycle, which is how the receive path is measured when the release loader's
  20 480-byte window has no room for diagnostics.  It is not a product image.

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
    python3 firmware/Bootloader/tools/build_release_images.py --only flight
    python3 firmware/Bootloader/tools/build_release_images.py --node 3
    python3 firmware/Bootloader/tools/build_release_images.py --node 3 --only loader --only flight
    python3 firmware/Bootloader/tools/build_release_images.py --diag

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

BOOTLOADER_RELEASE = os.path.join(BOOTLOADER_DIR, "release")
BOOTAPP_RELEASE = os.path.join(FW, "BootApp", "release")
# Per-node images get one directory each, so a --node run can never overwrite a
# universal image or its SHA256SUMS/provenance.json.
NODE_RELEASE_ROOT = os.path.join(FW, "release")

LOADER_PROJECT = os.path.join(BOOTLOADER_DIR, "AI8051U_Bootloader.uvproj")
DIRECTAPP_PROJECT = os.path.join(FW, "DirectApp", "AI8051U_DirectApp.uvproj")

WINE_PREFIX = os.path.expanduser("~/.local/share/c251-wine")
UV4 = os.path.join(WINE_PREFIX, "drive_c", "users", "Sighthesia", "AppData",
                   "Local", "Keil_v5", "UV4", "UV4.exe")
# The compiler version this tree is built with.  Recorded in provenance.json so
# an artifact can be traced to a toolchain, not only to a source revision.
TOOLCHAIN = "Keil C251 V5.60 (UV4 via Wine, WINEPREFIX ~/.local/share/c251-wine)"
BUILD_TIMEOUT_S = 900

# ---- the measured layout (checked against the protocol header at run time) ---
CODE_BANK = 0x00FF0000
APP_ORIGIN = 0x00FF5000
APP_LIMIT = 0x00FFF600
IDENTITY_OFFSET = 0x200
IDENTITY_LEN = 16
VECTOR_SLOTS = 32
RESET_BYTES = 3

# One image per profile.  The name is the file stem; nothing here is per-node.
LOADER_BASE = "bootloader"
FLIGHT_BASE = "bootapp_flight"

# A pinned build answers as this node and never reads the identity page.  0 is
# the "unassigned" state, never a pin; esc_node_config.h refuses anything
# outside this range at compile time.
NODE_FIRST = 1
NODE_LAST = 6
FIXED_NODE_DEFINE = "ESCBUS_FIXED_NODE"

# Files this script used to emit and no longer does.  Removed before a build so
# a stale per-node image or a removed BootApp profile cannot be mistaken for
# the single flight image this script now produces.
OBSOLETE_IMAGE_PATTERNS = re.compile(
    r"^(?:bootloader_node[1-6]"
    r"|bootapp_(?:safe|bench)(?:_node[1-6])?)\.(?:hex|map)$")


def node_release_dir(node: int) -> str:
    """Directory holding every image of one pinned node."""
    return os.path.join(NODE_RELEASE_ROOT, "node%d" % node)


def node_base(base: str, node) -> str:
    """File stem for one profile: universal, or per node with --node."""
    return base if node is None else "%s_node%d" % (base, node)


# ---- source sets -----------------------------------------------------------

# The loader's C251 defines.  ESC_BUS_ENABLED=1 is required, not optional: the
# MAINT decoders the update stack calls (escbus_maint_decode_hello/enter/erase/
# data/token/empty) live inside that guard in firmware/Src/escbus.c, so without
# it the adapter has unresolved externals.  The receive routes and the running
# application's maintenance entry stay off: the loader owns UART1 itself.
#
# There is deliberately no node define here: this one image runs on node 1..6 and
# reads its address from the identity page at 0x00FFFA00.  loader_defines() adds
# ESCBUS_FIXED_NODE=N for --node runs, in addition to this list.
LOADER_DEFINES = "ESC_BUS_ENABLED=1"


def loader_defines(node=None) -> str:
    """The loader's define list: universal, or pinned to `node`."""
    if node is None:
        return LOADER_DEFINES
    return "%s,%s=%d" % (LOADER_DEFINES, FIXED_NODE_DEFINE, node)


# The complete loader.  Order matters only for readability: L251 sees one
# object list.
LOADER_SOURCES = (
    ("bootloader_target_main.c", "1", "Src\\bootloader_target_main.c"),
    ("bootloader_runtime.c", "1", "Src\\bootloader_runtime.c"),
    ("bootloader_hw_c251.c", "1", "Src\\bootloader_hw_c251.c"),
    ("bootloader_iap_c251.c", "1", "Src\\bootloader_iap_c251.c"),
    ("bootloader_iap.c", "1", "Src\\bootloader_iap.c"),
    ("bootloader_validation.c", "1", "Src\\bootloader_validation.c"),
    ("boot_window.c", "1", "Src\\boot_window.c"),
    ("bootloader_handoff_mailbox.c", "1", "Src\\bootloader_handoff_mailbox.c"),
    ("bootloader_vectors.a51", "2", "Src\\bootloader_vectors.a51"),
    ("bootloader_handoff.a51", "2", "Src\\bootloader_handoff.a51"),
    ("escupdate_protocol.c", "1", "..\\Src\\escupdate_protocol.c"),
    ("escupdate_maint.c", "1", "..\\Src\\escupdate_maint.c"),
    ("escupdate_maint_adapter.c", "1", "..\\Src\\escupdate_maint_adapter.c"),
    ("escbus.c", "1", "..\\Src\\escbus.c"),
    ("esc_node_config.c", "1", "..\\Src\\esc_node_config.c"),
)

LOADER_INCLUDES = "Inc;..\\Inc;..\\Mcu\\8051u\\Inc"

# The diagnostic image: the parser, the pins and the timer, and nothing that
# could make a boot decision.  It shares the loader's window and its defines
# (ESC_BUS_ENABLED=1 is what compiles escbus.c in), but not its sources: no
# runtime engine, no IAP backend, no boot window, no update stack and no A251
# source, so the 20 480-byte window the release loader fills is not a
# constraint here.  Its entry is Src/bootloader_diag_main.c.
DIAG_BASE = "bootloader_diag"
DIAG_TARGET = "BootloaderDiag"
DIAG_DEFINES = "ESC_BUS_ENABLED=1"
DIAG_SOURCES = (
    ("bootloader_diag_main.c", "1", "Src\\bootloader_diag_main.c"),
    ("bootloader_hw_c251.c", "1", "Src\\bootloader_hw_c251.c"),
    ("bootloader_validation.c", "1", "Src\\bootloader_validation.c"),
    ("esc_node_config.c", "1", "..\\Src\\esc_node_config.c"),
    ("escbus.c", "1", "..\\Src\\escbus.c"),
)
# Recorded in provenance.json for the diagnostic image instead of the trampoline
# and hand-off checks, neither of which this image links.
DIAG_CHECKS = [
    "0 ERROR(S) in the map, no WARNING L30, no *** OVERLAP ***",
    "highest byte below 0x%06X" % APP_ORIGIN,
    "reset vector is an LJMP inside the loader window",
]

# The BootApp source set is the DirectApp target's own list plus the two
# relocated-origin translation units and the local reset/identity startup.
BOOTAPP_EXTRA_SOURCES = (
    ("bootapp_runtime_maint.c", "1", "..\\BootApp\\Src\\bootapp_runtime_maint.c"),
    ("bootloader_handoff_mailbox.c", "1",
     "..\\Bootloader\\Src\\bootloader_handoff_mailbox.c"),
    ("esc_node_config.c", "1", "..\\Src\\esc_node_config.c"),
    ("START251.A51", "2", "..\\BootApp\\START251.A51"),
)

BOOTAPP_INCLUDES = ("..\\Inc;..\\BootApp\\Inc;..\\Bootloader\\Inc;"
                    "..\\Mcu\\8051u\\Inc;..\\AM32Core\\compat")

# ESC Bus contract for a product BootApp, per node.  COMPACT_CTRL stays off so
# the legacy parser (which is what dispatches MAINT requests) is the only
# interpretation of the byte stream.
BOOTAPP_ESC_DEFINES = (
    "ESC_BUS_ENABLED=1",
    "ESC_BUS_P16_RX=1",
    "ESC_BUS_BOOTAPP_MAINT=1",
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
    """Raised when a profile fails to build or fails its layout assertions."""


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

    The generated projects keep the repository's relative paths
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


def _group_block(sources) -> str:
    body = "".join(_file_block(*item) for item in sources)
    return (
        "      <Groups>\n"
        "        <Group>\n"
        "          <GroupName>Sources</GroupName>\n"
        "          <Files>\n"
        "%s"
        "          </Files>\n"
        "        </Group>\n"
        "      </Groups>\n" % body
    )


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


def _loader_shaped_project_text(target_name: str, defines: str, includes: str,
                                sources, remove_unused: bool) -> str:
    """A one-target project in the loader's own directory shape.

    ``Src`` and ``Inc`` sit next to the project, so source paths stay
    ``Src\\...`` and the include path keeps ``Inc`` first.  ``remove_unused``
    selects L251's REMOVEUNUSED, which the release loader needs to fit its window
    and the diagnostic image does not.
    """
    with open(LOADER_PROJECT, encoding="utf-8", errors="replace") as handle:
        text = handle.read()
    text = _replace_once(text, "<TargetName>BootloaderValidation</TargetName>",
                         "<TargetName>%s</TargetName>" % target_name,
                         "loader target")
    text = _replace_once(text, "<OutputDirectory>.\\Objects\\Bootloader\\"
                         "</OutputDirectory>",
                         "<OutputDirectory>.\\Objects\\</OutputDirectory>",
                         "loader output directory")
    text = _replace_once(text, "<ListingPath>.\\Listings\\Bootloader\\"
                         "</ListingPath>",
                         "<ListingPath>.\\Listings\\</ListingPath>",
                         "loader listing path")
    text = _replace_once(text, "<OutputName>AI8051U_Bootloader</OutputName>",
                         "<OutputName>AI8051U_%s</OutputName>" % target_name,
                         "loader output name")
    # One substitution for the whole C251 control block: the Ax51 block below it
    # also has an empty <Define>, so patching the tag alone is ambiguous.
    text = _replace_once(
        text,
        "              <MiscControls>CODE</MiscControls>\n"
        "              <Define></Define>\n"
        "              <Undefine></Undefine>\n"
        "              <IncludePath>Inc;..\\Inc;..\\Mcu\\8051u\\Inc"
        "</IncludePath>\n",
        "              <MiscControls>CODE</MiscControls>\n"
        "              <Define>%s</Define>\n"
        "              <Undefine></Undefine>\n"
        "              <IncludePath>%s</IncludePath>\n"
        % (defines, includes),
        "loader C251 controls")
    start = text.find("      <Groups>")
    end = text.rfind("      </Groups>") + len("      </Groups>\n")
    if start < 0 or end <= start:
        raise BuildError("cannot find the loader <Groups> block")
    text = text[:start] + _group_block(sources) + text[end:]
    if not remove_unused:
        return text
    # The loader window is 20,480 bytes and the complete loader (with the node
    # identity page's own writer) crosses it without this: L251 can drop every
    # segment nothing references.  The trampoline table and the hand-off stub
    # are absolute CSEG segments with public labels and must survive --
    # check_loader_artifacts() re-reads all 32 slots and the stub bytes from the
    # linked HEX, so a removal that took them would fail the build.
    return _replace_once(
        text,
        "            <OverlayString></OverlayString>\n"
        "            <MiscControls></MiscControls>\n",
        "            <OverlayString></OverlayString>\n"
        "            <MiscControls>REMOVEUNUSED</MiscControls>\n",
        "loader linker controls")


def loader_project_text(node=None) -> str:
    """The complete-loader project: universal, or pinned to `node`."""
    return _loader_shaped_project_text("Bootloader", loader_defines(node),
                                       LOADER_INCLUDES, LOADER_SOURCES, True)


def diag_project_text() -> str:
    """The diagnostic project: the reduced source set, no boot decision."""
    return _loader_shaped_project_text(DIAG_TARGET, DIAG_DEFINES,
                                       LOADER_INCLUDES, DIAG_SOURCES, False)


def bootapp_project_text(node=None) -> str:
    """The flight BootApp project: the DirectApp target at 0xFF5000."""
    with open(DIRECTAPP_PROJECT, encoding="utf-8", errors="replace") as handle:
        text = handle.read()
    text = _first_target_only(text, "<TargetName>BenchRun</TargetName>")

    name = "BootAppFlight"
    # No ESC_BUS_NODE_ADDRESS either: the BootApp reads the identity page at
    # 0x00FFFA00 (esc_node_config_load) and every node address it puts on the
    # wire comes from there.  With --node N that read returns N, because the
    # same define is passed to this build and compiles the pinned half instead.
    defines = list(BOOTAPP_ESC_DEFINES) + list(BOOTAPP_FLIGHT_DEFINES)
    if node is not None:
        defines.append("%s=%d" % (FIXED_NODE_DEFINE, node))

    text = _replace_once(text, "<TargetName>DirectApp</TargetName>",
                         "<TargetName>%s</TargetName>" % name, "BootApp target")
    text = _replace_once(text, "<OutputDirectory>.\\Objects\\</OutputDirectory>",
                         "<OutputDirectory>.\\Objects\\</OutputDirectory>",
                         "BootApp output directory")
    text = _replace_once(text, "<OutputName>AI8051U_DirectApp</OutputName>",
                         "<OutputName>AI8051U_%s</OutputName>" % name,
                         "BootApp output name")
    text = _replace_once(text, "<ListingPath>.\\Listings\\</ListingPath>",
                         "<ListingPath>.\\Listings\\</ListingPath>",
                         "BootApp listing path")
    text = _replace_once(
        text,
        "              <MiscControls></MiscControls>\n"
        "              <Define></Define>\n"
        "              <Undefine></Undefine>\n"
        "              <IncludePath>..\\Inc;..\\Mcu\\8051u\\Inc;"
        "..\\AM32Core\\compat</IncludePath>\n",
        "              <MiscControls>INTVECTOR(0x5000)</MiscControls>\n"
        "              <Define>%s</Define>\n"
        "              <Undefine></Undefine>\n"
        "              <IncludePath>%s</IncludePath>\n"
        % (",".join(defines), BOOTAPP_INCLUDES),
        "BootApp C251 controls")
    text = _replace_once(
        text, "<ReserveString>0xFFF800-0xFFFFFF</ReserveString>",
        "<ReserveString>0xFF0000-0xFF4FFF,0xFFF600-0xFFFFFF</ReserveString>",
        "BootApp reserve")
    text = _replace_once(text, "<CodeBaseAddress></CodeBaseAddress>",
                         "<CodeBaseAddress>0xFF5000</CodeBaseAddress>",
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
# artifact checks (reusing the two validators this tree already has)
# --------------------------------------------------------------------------
def _load_helpers():
    sys.path.insert(0, os.path.join(FW, "DirectApp", "tools"))
    sys.path.insert(0, HERE)
    from image_manifest import ImageValidationError, validate_bootapp_hex
    import verify_boot_profiles as vp
    return ImageValidationError, validate_bootapp_hex, vp


def _handoff_address(map_text: str, label: str) -> int:
    """Return the linked address of the public ``bootloader_handoff_jump?_``.

    L251 prints that name twice -- once in the module's symbol block in lower
    case and once in the cross-reference table in upper case -- so the address
    is taken from the set of distinct values, which must have exactly one
    element.
    """
    addresses = set()
    for line in map_text.splitlines():
        if "bootloader_handoff_jump?_" not in line.lower():
            continue
        match = re.match(r"\s*([0-9A-Fa-f]{6,8})H\b", line)
        if match is not None:
            addresses.add(int(match.group(1), 16))
    if len(addresses) != 1:
        raise BuildError("%s: %d distinct bootloader_handoff_jump?_ address(es) "
                         "in the map" % (label, len(addresses)))
    return addresses.pop()


def _linked_window(map_text: str, hex_text: str, label: str):
    """Common assertions for an image linked at the code bank itself.

    Returns ``(explicit_bytes, lowest, highest, reset_target)``.  Every image
    that shares the loader window gets the same three link-quality checks, the
    same window bound and the same reset-vector rule; what differs per image is
    what else it must contain, and that is asserted by the caller.
    """
    _, _, vp = _load_helpers()

    if "0 ERROR(S)" not in map_text:
        raise BuildError("%s: map does not report 0 ERROR(S)" % label)
    if "*** OVERLAP ***" in map_text:
        raise BuildError("%s: map reports *** OVERLAP ***" % label)
    if "WARNING L30" in map_text:
        raise BuildError("%s: map reports WARNING L30" % label)

    explicit = vp._hex_explicit_bytes(hex_text)
    if not explicit:
        raise BuildError("%s: HEX carries no data" % label)
    lowest = min(explicit)
    highest = max(explicit)
    if lowest < CODE_BANK:
        raise BuildError("%s: HEX starts at 0x%06X, below the code bank"
                         % (label, lowest))
    if highest >= APP_ORIGIN:
        raise BuildError("%s: HEX reaches 0x%06X, not below 0x%06X"
                         % (label, highest, APP_ORIGIN))

    # Reset: an LJMP inside the loader window.
    reset = [explicit.get(CODE_BANK + index) for index in range(RESET_BYTES)]
    if None in reset or reset[0] != 0x02:
        raise BuildError("%s: reset vector is %s, not an LJMP" % (label, reset))
    reset_target = CODE_BANK | (reset[1] << 8) | reset[2]
    if not CODE_BANK <= reset_target < APP_ORIGIN:
        raise BuildError("%s: reset target 0x%06X is outside the loader window"
                         % (label, reset_target))
    return explicit, lowest, highest, reset_target


def check_loader_artifacts(hex_path: str, map_path: str, label: str) -> dict:
    """Assert the loader contract of one node from its own map and HEX."""
    _, _, vp = _load_helpers()
    with open(map_path, encoding="utf-8", errors="replace") as handle:
        map_text = handle.read()
    with open(hex_path, encoding="utf-8", errors="replace") as handle:
        hex_text = handle.read()

    explicit, lowest, highest, reset_target = _linked_window(
        map_text, hex_text, label)

    # All 32 R2 trampoline slots: opcode 02, operand APP_ORIGIN + 3 + 8n.
    for index in range(VECTOR_SLOTS):
        address = CODE_BANK + 3 + 8 * index
        expected = APP_ORIGIN + 3 + 8 * index
        got = [explicit.get(address + offset) for offset in range(3)]
        want = [0x02, (expected >> 8) & 0xFF, expected & 0xFF]
        if got != want:
            raise BuildError(
                "%s: trampoline slot %d at 0x%06X is %s, expected %s"
                % (label, index, address, got, want))

    # The hand-off stub: CLR EA / LJMP APP_ORIGIN, at whatever address the
    # linker chose for the symbol.  The label is not the section symbol (the
    # section is ?PR?BOOTLOADER_HANDOFF?BOOTLOADER_HANDOFF), so the address
    # comes from the map's symbol list, which prints the public name itself.
    handoff_address = _handoff_address(map_text, label)
    got = [explicit.get(handoff_address + offset) for offset in range(5)]
    want = [0xC2, 0xAF, 0x02, (APP_ORIGIN >> 8) & 0xFF, APP_ORIGIN & 0xFF]
    if got != want:
        raise BuildError("%s: hand-off bytes at 0x%06X are %s, expected %s"
                         % (label, handoff_address, got, want))

    rows = vp._parse_map_rows(map_text)
    vectors = [row.symbol for row in rows
               if re.search(r"\?PR\?IV\?\d+", row.symbol, re.I)]
    if vectors:
        raise BuildError("%s: loader links interrupt handlers: %s"
                         % (label, vectors))

    return {
        "highest_address": "0x%06X" % highest,
        "lowest_address": "0x%06X" % lowest,
        "data_bytes": len(explicit),
        # Bytes still free between the last used byte and the application
        # origin.  The loader window is what the 32 trampoline slots live in,
        # so this number is the loader's growth margin.
        "headroom_bytes": APP_ORIGIN - (highest + 1),
        "loader_window_bytes": APP_ORIGIN - CODE_BANK,
        "reset_target": "0x%06X" % reset_target,
        "handoff_address": "0x%06X" % handoff_address,
    }


def check_diag_artifacts(hex_path: str, map_path: str, label: str) -> dict:
    """Assert the diagnostic image's contract from its own map and HEX.

    The diagnostic image shares the loader window and must satisfy the same
    link-quality, window and reset-vector rules, but it links neither the R2
    trampoline table nor the hand-off stub, so those two checks of
    check_loader_artifacts() do not apply.
    """
    with open(map_path, encoding="utf-8", errors="replace") as handle:
        map_text = handle.read()
    with open(hex_path, encoding="utf-8", errors="replace") as handle:
        hex_text = handle.read()

    explicit, lowest, highest, reset_target = _linked_window(
        map_text, hex_text, label)
    return {
        "highest_address": "0x%06X" % highest,
        "lowest_address": "0x%06X" % lowest,
        "data_bytes": len(explicit),
        "headroom_bytes": APP_ORIGIN - (highest + 1),
        "loader_window_bytes": APP_ORIGIN - CODE_BANK,
        "reset_target": "0x%06X" % reset_target,
    }


def check_bootapp_artifacts(hex_path: str, map_path: str, label: str) -> dict:
    """Assert the relocated BootApp contract: identity record + layout."""
    ImageValidationError, validate_bootapp_hex, vp = _load_helpers()
    with open(map_path, encoding="utf-8", errors="replace") as handle:
        map_text = handle.read()
    with open(hex_path, encoding="utf-8", errors="replace") as handle:
        hex_text = handle.read()

    identity_address = APP_ORIGIN + IDENTITY_OFFSET
    results = vp.check_bh09_identity_record(map_text, hex_text, APP_ORIGIN,
                                            IDENTITY_OFFSET, IDENTITY_LEN,
                                            link_log="")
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
    highest = max(explicit)
    if highest >= APP_LIMIT:
        raise BuildError("%s: highest byte 0x%06X reaches the manifest page"
                         % (label, highest))
    record = bytes(explicit[identity_address + offset]
                   for offset in range(IDENTITY_LEN))
    if record[:4] != b"ABIR" or record[8:12] != (APP_ORIGIN & 0xFFFFFFFF).to_bytes(4, "little"):
        raise BuildError("%s: identity record is %s" % (label, record.hex()))

    return {
        "highest_address": "0x%06X" % highest,
        "entry_address": "0x%06X" % image.entry_address,
        "image_bytes": len(image.image_bytes),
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
    """The per-profile check list every provenance.json carries."""
    return {
        "loader": [
            "0 ERROR(S) in the map, no WARNING L30, no *** OVERLAP ***",
            "highest byte below 0x%06X" % APP_ORIGIN,
            "32 trampoline slots at 0x%06X+3+8n jump to 0x%06X+3+8n"
            % (CODE_BANK, APP_ORIGIN),
            "bootloader_handoff_jump?_ is C2 AF 02 %02X %02X"
            % ((APP_ORIGIN >> 8) & 0xFF, APP_ORIGIN & 0xFF),
            "no ?PR?IV? section (the loader takes no interrupt)",
        ],
        "bootapp": [
            "BH-09..BH-13 identity record at 0x%06X"
            % (APP_ORIGIN + IDENTITY_OFFSET),
            "validate_bootapp_hex(required_explicit=(0x%06X, %d))"
            % (APP_ORIGIN + IDENTITY_OFFSET, IDENTITY_LEN),
            "highest byte below 0x%06X" % APP_LIMIT,
        ],
    }


def _layout_block() -> dict:
    return {
        "app_origin": "0x%06X" % APP_ORIGIN,
        "app_limit": "0x%06X" % APP_LIMIT,
        "max_image_bytes": "0x%04X" % (APP_LIMIT - APP_ORIGIN),
        "identity_offset": "0x%03X" % IDENTITY_OFFSET,
        "identity_length": IDENTITY_LEN,
    }


def write_provenance(directory: str, kind: str, entries: list,
                     extra_checks=None) -> None:
    checks = _layout_checks()
    # Profiles that share one directory add their own check list here instead of
    # overwriting the other profile's.
    if extra_checks:
        checks.update(extra_checks)
    document = {
        "generated_by": "firmware/Bootloader/tools/build_release_images.py",
        "toolchain": TOOLCHAIN,
        "kind": kind,
        "layout": _layout_block(),
        "checks": checks,
        "universal_image": {
            "per_node_builds": False,
            "node_identity_page": "0x00FFFA00",
            "note": ("one HEX per profile; the ESC Bus address comes from the "
                     "ESCN record at 0x00FFFA00, written by PROV_ASSIGN"),
        },
        "images": entries,
    }
    with open(os.path.join(directory, "provenance.json"), "w",
              encoding="utf-8") as handle:
        json.dump(document, handle, indent=1)
        handle.write("\n")


def write_node_provenance(directory: str, node: int, entries: list) -> None:
    """Write the provenance of one per-node directory.

    ``kind`` is ``"node"``: these images are not interchangeable with the
    universal ones, and a flash tool that cross-checks by name must be able to
    see which address the build was pinned to.  The node directory is written
    from scratch on every --node run, so an entry from an earlier run of the
    same node is replaced only when this run rebuilt that image.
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
            "note": ("compile-time address: the loader and the BootApps answer "
                     "as this node from reset; the identity page at "
                     "0x00FFFA00 is never read and no PROV_ASSIGN is needed"),
        },
        "images": entries,
    }
    with open(os.path.join(directory, "provenance.json"), "w",
              encoding="utf-8") as handle:
        json.dump(document, handle, indent=1)
        handle.write("\n")


def _merge_existing_entries(directory: str, keep: list) -> list:
    """Provenance entries already on disk that this run did not rebuild."""
    existing_path = os.path.join(directory, "provenance.json")
    if not os.path.isfile(existing_path):
        return []
    try:
        with open(existing_path, encoding="utf-8") as handle:
            document = json.load(handle)
    except (ValueError, OSError):
        return []
    names = {entry["hex"] for entry in keep}
    merged = []
    for item in document.get("images", []):
        if not isinstance(item, dict) or item.get("hex") in names:
            continue
        # An entry whose file no longer exists is stale, not evidence: this is
        # what removes the deleted safe/bench images from an older
        # provenance.json instead of carrying them into every later run.
        if not isinstance(item.get("hex"), str):
            continue
        if not os.path.isfile(os.path.join(directory, item["hex"])):
            continue
        merged.append(item)
    return merged


def write_diag_provenance(directory: str, entry: dict) -> None:
    """Add the diagnostic image to a directory's shared provenance.json.

    The diagnostic image is written into the loader's own release directory, and
    ``tools/flash/stcgal_flash.py`` cross-checks a HEX there against
    ``provenance.json``: the recorded code size and SHA-256 of the entry whose
    ``hex`` field matches the file.  Rewriting that file with only the
    diagnostic entry would delete the loader's record and make the loader's own
    dry run fail, so the loader entry is kept as it is and this image is added.

    ``kind`` stays ``"loader"`` for the same reason: that is the kind the flash
    tool cross-checks, and this image is a loader-window image with a reset
    vector in the loader window.  The ``diag`` entry under ``checks`` is what
    distinguishes it.

    A later ``--only loader`` run rewrites this file with the loader's own
    record alone (that is its existing behaviour, unchanged here), which removes
    the diagnostic entry while ``bootloader_diag.hex`` stays on disk.  The flash
    tool then refuses to flash it -- loudly, on the missing code size -- so
    re-run ``--diag`` after rebuilding the loader if the diagnostic image is
    still wanted.
    """
    entries = []
    existing = os.path.join(directory, "provenance.json")
    if os.path.isfile(existing):
        try:
            with open(existing, encoding="utf-8") as handle:
                document = json.load(handle)
        except (ValueError, OSError):
            document = {}
        for item in document.get("images", []):
            if isinstance(item, dict) and item.get("hex") != entry["hex"]:
                entries.append(item)
    entries.append(entry)
    write_provenance(directory, "loader", entries, {"diag": DIAG_CHECKS})


# --------------------------------------------------------------------------
# one profile
# --------------------------------------------------------------------------
def build_profile(work: str, kind: str, out_dir: str, node=None) -> dict:
    """Generate one project, build it, verify it and copy the artifacts out.

    ``node`` pins the ESC Bus address at compile time (ESCBUS_FIXED_NODE) for
    the loader and the BootApp; ``None`` keeps the universal image that reads
    the identity page.
    """
    if kind in ("loader", "diag"):
        diag = kind == "diag"
        if diag:
            project_text = diag_project_text()
        else:
            project_text = loader_project_text(node)
        target = DIAG_TARGET if diag else "Bootloader"
        base = node_base(DIAG_BASE if diag else LOADER_BASE,
                         None if diag else node)
        output_name = "AI8051U_" + target
    else:
        project_text = bootapp_project_text(node)
        target = "BootAppFlight"
        base = node_base(FLIGHT_BASE, node)
        output_name = "AI8051U_" + target

    # One project directory per profile, one level below the mirrored
    # ``firmware/``.  The BootApp projects reach their sources through
    # ``..\\Src`` and ``..\\BootApp``; the loader project keeps the repository's
    # own shape (``Src\\``, ``Inc\\``) because its two A251 sources say
    # ``$INCLUDE (Inc\\bootloader_layout.inc)``, which A251 resolves relative to
    # the directory UV4 runs it in.
    project_dir = os.path.join(work, "fw", "proj_" + kind)
    if not os.path.isdir(project_dir):
        os.makedirs(project_dir)
    if kind in ("loader", "diag"):
        for name in ("Src", "Inc"):
            link = os.path.join(project_dir, name)
            if not os.path.islink(link):
                os.symlink(os.path.join("..", "Bootloader", name), link)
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

    if kind == "loader":
        detail = check_loader_artifacts(hex_path, map_path, base)
    elif kind == "diag":
        detail = check_diag_artifacts(hex_path, map_path, base)
    else:
        detail = check_bootapp_artifacts(hex_path, map_path, base)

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
    """Delete the images the removed profiles and layouts used to emit.

    A stale ``bootapp_bench_node3.hex`` or ``bootloader_node3.hex`` next to the
    current images is worse than no file at all: it invites flashing a bench
    BootApp or a baked-in address onto the wrong board.  Only names this script
    used to write are touched; the flight image and the universal loader stay.
    """
    removed = []
    for name in sorted(os.listdir(directory)):
        if not OBSOLETE_IMAGE_PATTERNS.match(name):
            continue
        os.remove(os.path.join(directory, name))
        removed.append(name)
    return removed


# --------------------------------------------------------------------------
# per-node images
# --------------------------------------------------------------------------
def _load_install_merger():
    """Import ``make_install_image`` from this directory.

    The merge contract (identity record, manifest bytes, window checks) lives in
    that tool; a per-node install image is produced by running it, not by a
    second implementation of the same record layout.
    """
    if HERE not in sys.path:
        sys.path.insert(0, HERE)
    import make_install_image
    return make_install_image


def build_install_image(out_dir: str, loader_entry: dict, app_entry: dict,
                        node: int) -> dict:
    """Merge one node's loader and flight BootApp into a single STC-ISP image."""
    merger = _load_install_merger()
    install_hex = "install_node%d.hex" % node
    out_path = os.path.join(out_dir, install_hex)
    argv = ["--loader", os.path.join(out_dir, loader_entry["hex"]),
            "--app", os.path.join(out_dir, app_entry["hex"]),
            "--out", out_path, "--force"]
    try:
        merger.main(argv)
    except SystemExit as error:
        raise BuildError("node %d: make_install_image refused the pair: %s"
                         % (node, error)) from error
    if not os.path.isfile(out_path):
        raise BuildError("node %d: make_install_image wrote no %s"
                         % (node, install_hex))
    with open(out_path, "rb") as handle:
        digest = hashlib.sha256(handle.read()).hexdigest()
    return {
        "hex": install_hex,
        "node": node,
        "loader": loader_entry["hex"],
        "app": app_entry["hex"],
        "loader_sha256": loader_entry["sha256"],
        "app_sha256": app_entry["sha256"],
        "sha256": digest,
    }


def build_node(work: str, profiles, node: int) -> int:
    """Build and verify every requested image of one pinned node."""
    out_dir = node_release_dir(node)
    if not os.path.isdir(out_dir):
        os.makedirs(out_dir)
    for name in remove_obsolete_images(out_dir):
        print("removed obsolete %s" % os.path.join(
            os.path.relpath(out_dir, REPO), name))
    entries = []
    for kind in profiles:
        print("building %s (node %d) ..." % (kind, node), end=" ", flush=True)
        entry = build_profile(work, kind, out_dir, node)
        print("ok  code=%d const=%d highest=%s"
              % (entry["code"], entry["const"],
                 entry.get("highest_address", "?")))
        entries.append(entry)
        write_sums(out_dir)
        write_node_provenance(out_dir, node,
                              entries + _merge_existing_entries(out_dir,
                                                                entries))
        print("%s: %s in %s"
              % (kind, entry["hex"], os.path.relpath(out_dir, REPO)))

    loader_hex = node_base(LOADER_BASE, node) + ".hex"
    app_hex = node_base(FLIGHT_BASE, node) + ".hex"
    loader_entry = next((item for item in entries if item["hex"] == loader_hex),
                        None)
    app_entry = next((item for item in entries if item["hex"] == app_hex), None)
    if loader_entry is not None and app_entry is not None:
        install = build_install_image(out_dir, loader_entry, app_entry, node)
        entries.append(install)
        write_sums(out_dir)
        write_node_provenance(out_dir, node,
                              entries + _merge_existing_entries(out_dir,
                                                                entries))
        print("install: %s in %s (sha256 %s)"
              % (install["hex"], os.path.relpath(out_dir, REPO),
                 install["sha256"]))
    else:
        # Never merge a HEX from an earlier run with one built now: a mixed pair
        # carries two different revisions and nothing in the image says so.
        print("node %d: no install image; it needs both the loader and the "
              "flight BootApp in one run (drop --only)" % node)
    return 0


def build_all(only, keep_work: bool, diag: bool = False, node=None) -> int:
    """Build the requested profiles; ``only`` is a list of kinds or None."""
    if diag:
        # --diag is a single-image run: the diagnostic build must never rewrite
        # the loader or a BootApp output.
        profiles = ["diag"]
    else:
        profiles = [kind for kind in ("loader", "flight")
                    if only is None or kind in only]
    work = tempfile.mkdtemp(prefix="esc_release_")
    print("work tree: %s" % work)
    try:
        mirror_work_tree(work)
        if node is not None:
            return build_node(work, profiles, node)
        for kind in profiles:
            out_dir = {"loader": BOOTLOADER_RELEASE,
                       "diag": BOOTLOADER_RELEASE,
                       "flight": BOOTAPP_RELEASE}[kind]
            if not os.path.isdir(out_dir):
                os.makedirs(out_dir)
            for name in remove_obsolete_images(out_dir):
                print("removed obsolete %s" % os.path.join(
                    os.path.relpath(out_dir, REPO), name))
            print("building %s ..." % kind, end=" ", flush=True)
            entry = build_profile(work, kind, out_dir)
            print("ok  code=%d const=%d highest=%s"
                  % (entry["code"], entry["const"],
                     entry.get("highest_address", "?")))
            write_sums(out_dir)
            if kind == "diag":
                write_diag_provenance(out_dir, entry)
            else:
                write_provenance(out_dir, kind, [entry])
            print("%s: %s in %s"
                  % (kind, entry["hex"],
                     os.path.relpath(out_dir, REPO)))
    finally:
        if keep_work:
            print("kept work tree: %s" % work)
        else:
            shutil.rmtree(work, ignore_errors=True)
    return 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--only", action="append",
                        choices=("loader", "flight"),
                        help="build only the named profile(s) instead of both; "
                             "repeat the flag to name more than one")
    parser.add_argument("--diag", action="store_true",
                        help="build only the diagnostic image "
                             "(release/bootloader_diag.hex); no product image "
                             "is rebuilt")
    parser.add_argument("--node", type=int, choices=range(NODE_FIRST, NODE_LAST + 1),
                        metavar="{%d..%d}" % (NODE_FIRST, NODE_LAST),
                        help="build one node's images with ESCBUS_FIXED_NODE=N "
                             "in the loader and the BootApp, named "
                             "*_nodeN.hex in release/nodeN/, plus the merged "
                             "install_nodeN.hex when both the loader and the "
                             "flight BootApp are built")
    parser.add_argument("--keep-work", action="store_true",
                        help="keep the temporary build tree")
    args = parser.parse_args(argv)

    if args.diag and args.only is not None:
        parser.error("--diag builds only the diagnostic image; it cannot be "
                     "combined with --only")
    if args.diag and args.node is not None:
        parser.error("--diag builds the diagnostic image, which has no node "
                     "identity; it cannot be combined with --node")

    if not os.path.isfile(UV4):
        print("no UV4 at %s; the Keil C251 toolchain is not installed"
              % UV4, file=sys.stderr)
        return 2
    try:
        return build_all(args.only, args.keep_work, args.diag, args.node)
    except BuildError as error:
        print("\nFAILED: %s" % error, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
