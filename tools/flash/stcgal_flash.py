#!/usr/bin/env python3
"""Flash an AI8051U Direct App image over UART ISP, from this repository.

    python3 tools/flash/stcgal_flash.py --selftest          # check the tool
    python3 tools/flash/stcgal_flash.py --list              # known images
    python3 tools/flash/stcgal_flash.py --image base        # print the command
    python3 tools/flash/stcgal_flash.py --image base --run  # actually flash

Default is a dry run that validates the image and prints the exact command.
Add --run to execute it.

Why a wrapper instead of a bare stcgal command
----------------------------------------------
Three flags are not optional on this board, and getting any of them wrong
produces a failure that looks like a hardware fault:

* ``-t 24000`` -- the AI8051U reports ``calibrated clock = 0xFFFFFFFF``, so
  stcgal aborts with "uncalibrated, please provide a trim value" without it.
  The value is only what the BSL is told during programming; the firmware
  re-calibrates HIRC to 40 MHz from CHIPID18/24 at boot.
* ``--skip-options`` -- writing option bytes on this part has already made a
  chip stop booting (see docs/FLASHING.md section 5).  Never omit it.
* no ``-a`` / ``-e`` -- the board has no reset pin, and ``--erase`` would wipe
  all 64 KB.

What this script does NOT do
----------------------------
It does not decide whether the image is safe to run.  ``base`` and
``base_diag`` are bench images: they enable the gate driver and spin the motor.
Read firmware/DirectApp/BENCHRUN.md before flashing one.

The deployed image is one standalone application per node
(``firmware/release/nodeN/bootapp_nodeN.hex``, or the universal
``firmware/BootApp/release/bootapp.hex``).  It is linked at ``0xFF0000`` and is
the whole firmware: there is no loader and no merged install image.  That layout
requires the chip's option bytes to hold **EEPROM region 0 K**, i.e. all 64 KiB
is code flash below the settings page at ``0xFFF800`` -- the same configuration
``docs/FLASHING.md`` §5 documents and the vendored ``AI8051U-34K64`` model
assumes.  ``--skip-options`` never writes option bytes, so it is only valid on a
chip that is *already* configured that way: on a chip with a non-zero EEPROM
region the image still flashes and then cannot reach its own settings page.
"""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import os
import re
import shlex
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
VENDOR = HERE / "vendor"
PROJ = REPO / "firmware" / "DirectApp"
VARIANTS = PROJ / "bench-variants"

# Everything the BSL needs to know about this part, in one place.
MCU = "AI8051U-34K64"
PROBE_TIMEOUT_S = 30

PROTOCOL = "stc8d"
TRIM_KHZ = 24000

def _image_window() -> tuple[int, int]:
    """Return ``(code_base, settings_base)`` from the image validator.

    ``firmware/DirectApp/tools/image_manifest.py`` accepts an application HEX
    and is the one definition of that window; reading it here instead of
    keeping a second pair of constants means a flash tool can never accept an
    image the build refuses, or the other way round.
    """
    spec = importlib.util.spec_from_file_location(
        "image_manifest",
        REPO / "firmware" / "DirectApp" / "tools" / "image_manifest.py")
    if spec is None or spec.loader is None:
        raise SystemExit("cannot load the image validator")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.APP_ORIGIN, module.APP_LIMIT


# AM32 settings page: the last 512 B of the 64 KB code space.  The linker
# reserves 0xFFF800-0xFFFFFF and firmware/Inc/targets.h pins EEPROM_START_ADD
# to it, so an image must never reach into it.  Both bounds come from the
# validator rather than being repeated here.
CODE_BASE, SETTINGS_BASE = _image_window()

# name -> path relative to the repository root.
def _discover_variants() -> dict:
    """Every bench-variants/<name>/ directory that holds a hex.

    Scanning instead of listing names: build_variants.py adds variants over
    time (base_nfault_raw was added for an A/B experiment and this script
    rejected it), and a hardcoded table silently drifts from the directory it
    is supposed to describe.  The directory is the source of truth.
    """
    found = {}
    if VARIANTS.is_dir():
        for entry in sorted(VARIANTS.iterdir()):
            if not entry.is_dir():
                continue
            hexes = sorted(entry.glob("*.hex"))
            if hexes:
                found[entry.name] = hexes[0]
    return found


def _release_images() -> dict:
    """The deployed images: one per node, plus the universal one.

    ``firmware/release/nodeN/`` holds the image of one pinned node and
    ``firmware/BootApp/release/`` the universal image that reads its address
    from the identity page.  Discovering them instead of listing names keeps
    this table from drifting the way ``_discover_variants`` documents.
    """
    found = {}
    universal = REPO / "firmware" / "BootApp" / "release" / "bootapp.hex"
    if universal.is_file():
        found["release"] = universal
    root = REPO / "firmware" / "release"
    if root.is_dir():
        for entry in sorted(root.iterdir()):
            if not entry.is_dir():
                continue
            hexes = sorted(entry.glob("bootapp_node*.hex"))
            if hexes:
                found[entry.name] = hexes[0]
    return found


def images() -> dict:
    """name -> hex path, including the non-bench DirectApp safety image.

    `directapp` used to point straight at Objects/, which made the image
    unflashable: Objects/ has no build.txt and is not in manifest.json, so the
    validation below refused it -- correctly, since it could not be identified.
    build_directapp.py now archives it like any other image, so it comes from the
    same place and gets the same checks.
    """
    found = _discover_variants()
    archived = PROJ / "bench-variants" / "directapp" / "AI8051U_DirectApp_directapp.hex"
    found["directapp"] = archived if archived.is_file() else (
        PROJ / "Objects" / "AI8051U_DirectApp.hex")
    found.update(_release_images())
    return found


# Every bench-variants image enables the gate driver and spins the motor.
# `directapp` is the only image here that cannot.
SAFE_IMAGES = {"directapp"}
# The deployed images: the power stage is enabled, but arming needs a CTRL.ARM
# frame plus one second of zero throttle from the ESC Bus, so they are neither
# test images nor files that spin on their own.
PRODUCT_IMAGES = {"release"} | {"node%d" % node for node in range(1, 7)}


# --------------------------------------------------------------------------
# vendored package checks
# --------------------------------------------------------------------------
def _vendor_ready() -> list[tuple[str, bool, str]]:
    """Confirm the four AI8051U edits are present in the vendored stcgal."""
    checks: list[tuple[str, bool, str]] = []
    models = VENDOR / "stcgal" / "models.py"
    protocols = VENDOR / "stcgal" / "protocols.py"
    frontend = VENDOR / "stcgal" / "frontend.py"
    for path in (models, protocols, frontend):
        if not path.is_file():
            checks.append(("vendor tree", False, "%s missing" % path))
            return checks
    checks.append(("vendor tree", True, str(VENDOR.relative_to(REPO))))

    text = models.read_text(encoding="utf-8")
    ok = "AI8051U-34K64" in text and "0x78b4" in text.lower()
    checks.append(("model 0x78B4", ok, MCU))

    text = protocols.read_text(encoding="utf-8")
    ok = 'r"AI8051U"' in text
    checks.append(("auto-detect -> stc8d", ok, PROTOCOL))
    ok = "mcs251=False" in text
    checks.append(("UNKNOWN fallback complete", ok, "namedtuple arity"))

    text = frontend.read_text(encoding="utf-8")
    ok = "--skip-options" in text and "if not self.opts.skip_options" in text
    checks.append(("--skip-options", ok, "option bytes are never written"))
    return checks


def _import_vendored():
    """Import stcgal/tqdm/serial from vendor/ only, never from site-packages."""
    for name in ("stcgal", "tqdm", "serial"):
        sys.modules.pop(name, None)
    sys.path.insert(0, str(VENDOR))
    try:
        import stcgal  # noqa: F401
    finally:
        sys.path.remove(str(VENDOR))
    origin = Path(sys.modules["stcgal"].__file__).resolve().parent
    if VENDOR not in origin.parents:
        raise SystemExit(
            "stcgal was imported from %s, not from %s.\n"
            "Remove any installed stcgal, or run with PYTHONNOUSERSITE=1."
            % (origin, VENDOR))


# --------------------------------------------------------------------------
# image validation
# --------------------------------------------------------------------------
def _rel(path: Path) -> str:
    """Path relative to the repository when possible, absolute otherwise."""
    try:
        return str(path.relative_to(REPO))
    except ValueError:
        return str(path)


def check_image(path: Path) -> list[tuple[str, bool, str]]:
    """Validate a HEX against what stcgal and the Direct App memory map need."""
    checks: list[tuple[str, bool, str]] = []
    if not path.is_file():
        return [("image present", False, "%s missing" % path)]
    checks.append(("image present", True, _rel(path)))

    # Identity of the image, always printed.
    #
    # The bench flashed a stale image for several rounds because the tool only
    # reported the path: "base" pointed at a directory whose contents had been
    # rebuilt from different source, so the operator had no way to tell which
    # build was on the chip.  A hash and a code size on every run makes the
    # question answerable without reading build.txt.
    data = path.read_bytes()
    digest = hashlib.sha256(data).hexdigest()
    checks.append(("sha256", True, digest))
    size = None
    build_txt = path.parent / "build.txt"
    prov_json = path.parent / "provenance.json"
    prov_rec = None
    if prov_json.is_file():
        try:
            prov = json.loads(prov_json.read_text(encoding="utf-8"))
        except (ValueError, OSError):
            prov = {}
        # Any record that names this file is better evidence than a build.txt
        # beside it: the release tree keeps one provenance.json per directory
        # and every image it lists was built and verified by one run.
        if isinstance(prov, dict):
            for item in prov.get("images", []):
                if isinstance(item, dict) and item.get("hex") == path.name:
                    prov_rec = item
                    break
            if prov_rec is not None and prov_rec.get("code") is not None:
                size = str(prov_rec.get("code"))
            checks.append(("code size", size is not None,
                           ("%s bytes (provenance.json)" % size)
                           if size else "no code size in provenance.json"))
            ok = prov_rec is not None and prov_rec.get("sha256") == digest
            checks.append(("provenance matches disk", ok,
                           ("provenance says %s..." % str(prov_rec.get("sha256"))[:16])
                           if prov_rec else "%s not listed in provenance.json" % path.name))
    if prov_rec is None and not (prov_json.is_file() and size is not None):
        if build_txt.is_file():
            m = re.search(r"code=(\d+)", build_txt.read_text(encoding="utf-8",
                                                             errors="replace"))
            if m:
                size = m.group(1)
        checks.append(("code size", size is not None,
                       ("%s bytes" % size) if size else "no code= in build.txt"))

        # Cross-check against bench-variants/manifest.json.  A mismatch means the
        # directory was edited without regenerating the manifest, which is exactly
        # how a stale image gets flashed.
        manifest = VARIANTS / "manifest.json"
        if manifest.is_file():
            try:
                entries = json.loads(manifest.read_text(encoding="utf-8"))
            except (ValueError, OSError):
                entries = []
            want = {e.get("variant"): e for e in entries if isinstance(e, dict)}
            name = path.parent.name
            rec = want.get(name)
            if rec is None:
                checks.append(("manifest entry", None,
                               "%s is not in manifest.json" % name))
            else:
                ok = rec.get("sha256") == digest and str(rec.get("bytes")) == str(len(data))
                checks.append(("manifest matches disk", ok,
                               "manifest says %s..., %s bytes"
                               % (str(rec.get("sha256"))[:16], rec.get("bytes"))))

    _import_vendored()
    from stcgal.ihex import IHex

    try:
        ihex = IHex.read_file(str(path))
        data = ihex.extract_data()
    except Exception as exc:                                  # noqa: BLE001
        # The vendored parser raises ValueError for a bad checksum, IndexError
        # for a truncated line and OSError for an unreadable file.  A malformed
        # image must be reported, not turned into a traceback.
        checks.append(("hex parses", False, "%s: %s" % (type(exc).__name__, exc)))
        return checks
    checks.append(("hex parses", True, "%d records" % len(ihex.areas)))

    checks.append(("type 04 record", ihex.get_mode() == 32,
                   "MCS-251 images must carry a linear base address"))
    base = ihex.get_linearBaseAddress()
    checks.append(("code base 0xFF0000", base == CODE_BASE, "0x%06X" % base))
    checks.append(("non-empty", len(data) > 0, "%d bytes" % len(data)))

    if not data:
        return checks

    last = CODE_BASE + len(data) - 1
    checks.append(("below settings page", last < SETTINGS_BASE,
                   "last byte 0x%06X < 0x%06X" % (last, SETTINGS_BASE)))
    reset = [data[i] for i in range(3)] if len(data) >= 3 else []
    checks.append(("reset vector is LJMP", bool(reset) and reset[0] == 0x02,
                   " ".join("%02X" % b for b in reset) or "too short"))
    padded = len(data) + (-len(data) % 512)
    checks.append(("padded to 512 B", True,
                   "%d bytes = %d write blocks of 64 B"
                   % (padded, padded // 64)))
    return checks


# --------------------------------------------------------------------------
# command construction
# --------------------------------------------------------------------------
def commands(port: str, baud: int, image: Path | None,
             probe: bool = False) -> list[list[str]]:
    """Build the stcgal invocations.

    probe is NOT run by default, and that is deliberate.  stcgal's probe ends with
    disconnect(), which sends a reset command to the chip -- so a successful probe
    kicks the MCU out of ISP mode and the flash that follows needs a second
    power-cycle.  Observed exactly that: probe answered "done", then flash died
    with "pulse timeout" while the board was still sitting there powered.

    A probe only tells you what a flash would tell you anyway (the flash prints the
    same target information), so the default path goes straight to flashing.
    --probe-only exists for checking the wiring without writing anything.
    """
    py = sys.executable
    probe_cmd = [py, "-m", "stcgal", "-P", PROTOCOL, "-D", "-p", port,
                 "-t", str(TRIM_KHZ)]
    if image is None or probe:
        return [probe_cmd]
    flash = [py, "-m", "stcgal", "-P", PROTOCOL, "-p", port,
             "-t", str(TRIM_KHZ), "-b", str(baud), "--skip-options", str(image)]
    return [flash]


def _run(cmd: list[str], limit_s: int = 0) -> int:
    """Run a stcgal command, optionally giving up after limit_s seconds.

    stcgal's connect loop has no timeout of its own: with the adapter present but
    the board never power-cycled it prints "Waiting for MCU" and retries forever.
    That is correct behaviour for a bench where the operator is about to press the
    switch, and wrong for a script -- so the caller can bound it.
    """
    env = dict(os.environ)
    env["PYTHONPATH"] = str(VENDOR) + os.pathsep + env.get("PYTHONPATH", "")
    env["PYTHONNOUSERSITE"] = "1"
    if limit_s:
        try:
            return subprocess.call(["timeout", str(limit_s)] + cmd,
                                   cwd=str(REPO), env=env)
        except FileNotFoundError:
            pass  # no coreutils timeout; fall through to the unbounded call
    return subprocess.call(cmd, cwd=str(REPO), env=env)


def _print_checks(title: str, checks: list[tuple[str, bool, str]]) -> bool:
    print(title)
    for name, ok, detail in checks:
        print("  %s  %-28s %s" % ("PASS" if ok else "FAIL", name, detail))
    return all(ok for _, ok, _ in checks)


# --------------------------------------------------------------------------
# main
# --------------------------------------------------------------------------
def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(
        description="Flash an AI8051U Direct App image over UART ISP.")
    ap.add_argument("--selftest", action="store_true",
                    help="only verify the vendored tool and the image map")
    ap.add_argument("--list", action="store_true", help="list known images")
    ap.add_argument("--image",
                    help="image to flash: a release/node name, a "
                         "bench-variants name, or directapp (default: probe "
                         "only).  See --list.")
    ap.add_argument("--hex", type=Path, help="explicit HEX to flash")
    ap.add_argument("--port", default="/dev/ttyUSB0",
                    help="USB-serial device (default: /dev/ttyUSB0)")
    ap.add_argument("--baud", type=int, default=230400,
                    help="transfer baud rate (default: 230400)")
    ap.add_argument("--probe-only", action="store_true",
                    help="only read the chip identity; writes nothing.  Note the "
                         "probe resets the chip afterwards, so a flash started "
                         "right after needs a second power-cycle.")
    ap.add_argument("--run", action="store_true",
                    help="execute (default: print the command only)")
    args = ap.parse_args(argv)

    if args.list:
        table = images()
        for name in sorted(table):
            path = table[name]
            state = "present" if path.is_file() else "MISSING"
            if name in PRODUCT_IMAGES:
                kind = "product (armed from the bus)"
            elif name in SAFE_IMAGES:
                kind = "safe"
            else:
                kind = "bench (spins the motor)"
            print("%-18s %-8s %-26s %s"
                  % (name, state, kind, _rel(path)))
        return 0

    # Validate the image name before printing anything else: a typo should be a
    # one-line error, not a wall of PASS lines followed by a failure.
    table = images()
    if args.image is not None and args.image not in table:
        print("unknown image %r; available: %s"
              % (args.image, ", ".join(sorted(table))), file=sys.stderr)
        return 2

    ok = _print_checks("vendored stcgal:", _vendor_ready())
    if not ok:
        print("\nThe vendored stcgal is incomplete; refusing to flash.")
        return 1

    image = args.hex or (table[args.image] if args.image else None)
    if image is not None:
        ok = _print_checks("\nimage:", check_image(image)) and ok
        if not ok:
            print("\nThe image is not flashable; refusing to continue.")
            return 1

    if args.selftest:
        print("\nselftest OK")
        return 0

    print("\nWiring (U4 = ESC1, U8 = ESC2; leave the header's 5 V pin open):")
    print("  pin 2 GND -> adapter GND")
    print("  pin 3 RXD -> adapter TX      (P3.0)")
    print("  pin 4 TXD -> adapter RX      (P3.1, adapter RX must stand 5 V)")
    print("\nThe board has no reset pin: start the command, wait for")
    print("  'Waiting for MCU, please cycle power'")
    print("then power-cycle the board.  ISP is entered on power-on reset only.")
    if args.image is not None and args.image not in PRODUCT_IMAGES \
            and args.image not in SAFE_IMAGES:
        print("\n!! %s is a BENCH image: it enables the gate driver and spins"
              % args.image)
        print("!! the motor.  No propeller, motor free to turn, current-limited")
        print("!! supply, and there is NO over-current protection.  Read")
        print("!! firmware/DirectApp/BENCHRUN.md first.")

    cmds = commands(args.port, args.baud, image, probe=args.probe_only)
    print("\nCommands:")
    for cmd in cmds:
        print("  " + " ".join(shlex.quote(c) for c in cmd))

    if not args.run:
        print("\nDry run.  Add --run to execute the flash command.")
        return 0
    if image is None:
        print("\nNothing to flash: pass --image or --hex with --run.")
        return 0

    # The label has to follow what the command actually is, not how many commands
    # there are.  With probe now off by default a flash run is a single command,
    # so counting them labelled a real flash "probe only (read-only, no write)" --
    # the most misleading possible thing to print above a write.
    if args.probe_only or image is None:
        print("\n=== probe only (read-only, no write) ===")
    else:
        print("\n=== flash ===")
    rc = _run(cmds[0], limit_s=PROBE_TIMEOUT_S)
    # A failed probe means the link is not there: no port, no chip, or the
    # operator did not power-cycle in time.  Flashing anyway cannot succeed and
    # hides which of those it was -- the first time this was exercised the port
    # did not even exist and the script still went on to flash.
    if rc != 0:
        if rc == 124:
            print("\nTimed out after %ds -- the adapter opened but the chip never "
                  "answered." % PROBE_TIMEOUT_S)
        print("\nFailed (exit %d)." % rc)
        print("  - is the adapter plugged in?  (ls /dev/ttyUSB*)")
        print("  - did the board power-cycle while 'Waiting for MCU' was shown?")
        return rc
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
