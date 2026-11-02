#!/usr/bin/env python3
"""Copy / verify the AM32 sources kept as the upgrade reference for this port.

This repository is the **reference project** (AM32 2.18, trimmed).  The
migration plan in the sibling repository
(`AI8051U_AM32_ESC_DirectAPP/docs/UPSTREAM_221_MIGRATION_PLAN.md`) promotes
AM32 2.21 to the single upstream source of truth.  For that to be checkable
here as well, a byte-identical copy of the 2.21 tree is kept under
`firmware/AM32Core/upstream/`.

    python3 tools/am32_provenance.py --sync    # copy ref/AM32 -> firmware/AM32Core
    python3 tools/am32_provenance.py --check   # verify copies against ref/ hashes

Design notes:

* `ref/` is read-only.  The script only opens files there for reading and
  hashes them before and after the copy.
* The file set is an **explicit whitelist** (`COPY_MAP`), never a directory
  scan.  A new upstream file therefore cannot silently enter the protected set,
  and files that are *not* AM32 (the local AI8051U hardware layer, generated
  trees) are not covered by the manifest at all.
* `firmware/Mcu/8051u/` is the local hardware layer, not AM32 source.  It is
  out of scope here by construction.
* Output: `docs/AM32_MANIFEST.sha256` plus a JSON summary on stdout.  Every
  copied file must also be listed in `docs/AM32_CHANGELOG.md`; --check
  enforces that.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
REF = ROOT / "ref"
REF_AM32 = REF / "AM32"
DEST = ROOT / "firmware" / "AM32Core"
MANIFEST = ROOT / "docs" / "AM32_MANIFEST.sha256"
CHANGELOG = ROOT / "docs" / "AM32_CHANGELOG.md"

# Upstream files copied verbatim into firmware/AM32Core/upstream/.
# Only the AM32 core + the STM32F051 platform contract are copied.  The
# CMSIS/STM32 LL vendor tree under Mcu/f051/Drivers is deliberately NOT
# copied: it is dead code on an 8051 target and would hide the fact that the
# platform layer has to be replaced by the local hardware layer.
COPY_MAP = [
    # AM32 core algorithm / shared headers
    ("Inc/common.h", "upstream/Inc/common.h"),
    ("Inc/dshot.h", "upstream/Inc/dshot.h"),
    ("Inc/eeprom.h", "upstream/Inc/eeprom.h"),
    ("Inc/firmwareversion.h", "upstream/Inc/firmwareversion.h"),
    ("Inc/functions.h", "upstream/Inc/functions.h"),
    ("Inc/kiss_telemetry.h", "upstream/Inc/kiss_telemetry.h"),
    ("Inc/ntc_tables.h", "upstream/Inc/ntc_tables.h"),
    ("Inc/signal.h", "upstream/Inc/signal.h"),
    ("Inc/sounds.h", "upstream/Inc/sounds.h"),
    ("Inc/targets.h", "upstream/Inc/targets.h"),
    ("Inc/version.h", "upstream/Inc/version.h"),
    ("Src/dshot.c", "upstream/Src/dshot.c"),
    ("Src/firmwareversion.c", "upstream/Src/firmwareversion.c"),
    ("Src/functions.c", "upstream/Src/functions.c"),
    ("Src/kiss_telemetry.c", "upstream/Src/kiss_telemetry.c"),
    ("Src/main.c", "upstream/Src/main.c"),
    ("Src/signal.c", "upstream/Src/signal.c"),
    ("Src/sounds.c", "upstream/Src/sounds.c"),
    # STM32F051 platform contract: this is the interface boundary the AI8051U
    # hardware layer has to implement.  Kept verbatim for audit.
    ("Mcu/f051/Inc/ADC.h", "upstream/Mcu/f051/Inc/ADC.h"),
    ("Mcu/f051/Inc/IO.h", "upstream/Mcu/f051/Inc/IO.h"),
    ("Mcu/f051/Inc/comparator.h", "upstream/Mcu/f051/Inc/comparator.h"),
    ("Mcu/f051/Inc/main.h", "upstream/Mcu/f051/Inc/main.h"),
    ("Mcu/f051/Inc/peripherals.h", "upstream/Mcu/f051/Inc/peripherals.h"),
    ("Mcu/f051/Inc/phaseouts.h", "upstream/Mcu/f051/Inc/phaseouts.h"),
    ("Mcu/f051/Inc/serial_telemetry.h", "upstream/Mcu/f051/Inc/serial_telemetry.h"),
    ("Mcu/f051/Inc/stm32_assert.h", "upstream/Mcu/f051/Inc/stm32_assert.h"),
    ("Mcu/f051/Inc/stm32f0xx_it.h", "upstream/Mcu/f051/Inc/stm32f0xx_it.h"),
    ("Mcu/f051/Src/ADC.c", "upstream/Mcu/f051/Src/ADC.c"),
    ("Mcu/f051/Src/IO.c", "upstream/Mcu/f051/Src/IO.c"),
    ("Mcu/f051/Src/comparator.c", "upstream/Mcu/f051/Src/comparator.c"),
    ("Mcu/f051/Src/eeprom.c", "upstream/Mcu/f051/Src/eeprom.c"),
    ("Mcu/f051/Src/peripherals.c", "upstream/Mcu/f051/Src/peripherals.c"),
    ("Mcu/f051/Src/phaseouts.c", "upstream/Mcu/f051/Src/phaseouts.c"),
    ("Mcu/f051/Src/serial_telemetry.c", "upstream/Mcu/f051/Src/serial_telemetry.c"),
    ("Mcu/f051/Src/stm32f0xx_it.c", "upstream/Mcu/f051/Src/stm32f0xx_it.c"),
    # The AM32 license is part of the provenance, not an optional extra.
    ("LICENSE", "LICENSE"),
]


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def git_commit(path: Path = REF_AM32) -> str:
    try:
        out = subprocess.run(
            ["git", "-C", str(path), "rev-parse", "HEAD"],
            capture_output=True, text=True, check=True)
        return out.stdout.strip()
    except Exception:
        return "unknown"


def check_ref_clean() -> list[str]:
    """ref/ must never be tracked or staged by this repository."""
    problems = []
    out = subprocess.run(
        ["git", "-C", str(ROOT), "ls-files", "--", "ref"],
        capture_output=True, text=True, check=True)
    if out.stdout.strip():
        problems.append("ref/ has tracked files")
    out = subprocess.run(
        ["git", "-C", str(ROOT), "diff", "--cached", "--name-only", "--", "ref"],
        capture_output=True, text=True, check=True)
    if out.stdout.strip():
        problems.append("ref/ has staged files")
    return problems


def sync() -> int:
    problems = check_ref_clean()
    if problems:
        print("\n".join(problems), file=sys.stderr)
        return 1
    before = {src: sha256(REF_AM32 / src) for src, _ in COPY_MAP}
    for src, dst in COPY_MAP:
        target = DEST / dst
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(REF_AM32 / src, target)
    after = {src: sha256(REF_AM32 / src) for src, _ in COPY_MAP}
    if before != after:
        print("ref/AM32 changed during copy; refusing to continue", file=sys.stderr)
        return 1
    write_manifest(before)
    print(json.dumps({"copied": len(COPY_MAP), "commit": git_commit()}, indent=2))
    return 0


def write_manifest(source_hashes: dict[str, str]) -> None:
    version = "unknown"
    try:
        text = (REF_AM32 / "Inc" / "version.h").read_text(encoding="utf-8")
        major = minor = None
        for line in text.splitlines():
            parts = line.replace("#define", "").split()
            if len(parts) >= 2 and parts[0] == "VERSION_MAJOR":
                major = parts[1]
            if len(parts) >= 2 and parts[0] == "VERSION_MINOR":
                minor = parts[1]
        if major is not None and minor is not None:
            version = "%s.%s" % (major, minor)
    except OSError:
        pass
    lines = [
        "# AM32 provenance manifest for the AI8051U reference project.",
        "# Format: <sha256 of ref/AM32/source>  <sha256 of firmware/AM32Core/target>",
        "#         <ref/AM32 source path> -> <firmware target path>",
        "# Upstream: https://github.com/am32-firmware/AM32",
        f"# Upstream commit: {git_commit()}",
        f"# Version: {version} (ref/AM32/Inc/version.h VERSION_MAJOR/VERSION_MINOR)",
        "# Regenerate/verify with: python3 tools/am32_provenance.py --check",
        "# firmware/Mcu/8051u/ is the LOCAL hardware layer, not AM32: out of scope.",
        "",
    ]
    for src, dst in COPY_MAP:
        target = DEST / dst
        if not target.exists():
            raise SystemExit(f"missing target copy: {target}")
        lines.append(
            f"{source_hashes[src]}  {sha256(target)}  ref/AM32/{src} -> firmware/AM32Core/{dst}")
    MANIFEST.parent.mkdir(parents=True, exist_ok=True)
    MANIFEST.write_text("\n".join(lines) + "\n", encoding="utf-8")


def check() -> int:
    problems = check_ref_clean()
    if not MANIFEST.exists():
        problems.append(f"missing {MANIFEST.relative_to(ROOT)}")
        print("\n".join(problems), file=sys.stderr)
        return 1

    seen: set[str] = set()
    for line in MANIFEST.read_text(encoding="utf-8").splitlines():
        if not line or line.startswith("#"):
            continue
        parts = line.split("  ")
        if len(parts) != 3:
            problems.append(f"malformed manifest line: {line}")
            continue
        ref_hash, dst_hash, paths = parts
        src_s, dst_s = paths.split(" -> ")
        src = ROOT / src_s
        dst = ROOT / dst_s
        seen.add(dst_s)
        if not src.exists():
            problems.append(f"missing source {src_s}")
        elif sha256(src) != ref_hash:
            problems.append(f"source hash changed: {src_s}")
        if not dst.exists():
            problems.append(f"missing copy {dst_s}")
        elif sha256(dst) != dst_hash:
            problems.append(f"copy hash mismatch: {dst_s}")

    for _, dst in COPY_MAP:
        if f"firmware/AM32Core/{dst}" not in seen:
            problems.append(f"copy not in manifest: {dst}")

    changelog = CHANGELOG.read_text(encoding="utf-8") if CHANGELOG.exists() else ""
    for _, dst in COPY_MAP:
        if dst not in changelog:
            problems.append(f"copy missing from docs/AM32_CHANGELOG.md: {dst}")

    if problems:
        print("\n".join(problems), file=sys.stderr)
        return 1
    print(json.dumps({
        "files": len(COPY_MAP),
        "commit": git_commit(),
        "manifest": str(MANIFEST.relative_to(ROOT)),
        "status": "PASS",
    }, indent=2))
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    mode = ap.add_mutually_exclusive_group(required=True)
    mode.add_argument("--sync", action="store_true")
    mode.add_argument("--check", action="store_true")
    args = ap.parse_args()
    return sync() if args.sync else check()


if __name__ == "__main__":
    raise SystemExit(main())
