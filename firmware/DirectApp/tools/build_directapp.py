#!/usr/bin/env python3
"""Build the DirectApp target and archive it like a bench variant.

Why this exists
---------------
`build_variants.py` only knows about the BenchRun target: it rewrites the BenchRun
Define list and copies Objects/BenchRun/AI8051U_BenchRun.hex.  The DirectApp image
-- the one that is safe to put on the board, because
DIRECT_APP_MOTOR_ENABLE_ACK=0 keeps the motor path inside
directAppSafeIdleLoop() -- had no path into the archive, so
tools/flash/stcgal_flash.py refused it: no build.txt, not in manifest.json.

That refusal was correct.  The flash tool refuses anything it cannot identify
precisely because flashing the wrong image has cost days here.  The fix is to make
the DirectApp image identifiable, not to bypass the check.

The DirectApp target's Define field MUST stay empty.  This script does not touch
it.  It builds, records the sha and code size, and writes them into the archive
layout the flash tool expects.

A `--gate-b4` mode existed briefly, to build a "motor enable acknowledged but B4
open" image for a gate negative test.  It was removed after the experiment:
DIRECT_APP_MOTOR_ENABLE_ACK made no difference to the binary at all, because
directAppMotorEnablePermitted() tests DIRECT_APP_BLOCKERS_OPEN first and returns
before ever reading the acknowledgement.  That is the gate working as designed --
one open blocker is enough regardless of the acknowledgement -- and it means the
image cannot be distinguished from the plain one.
"""

import hashlib
import json
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
PROJ_DIR = os.path.dirname(HERE)
ROOT = os.path.dirname(os.path.dirname(PROJ_DIR))

WINE_PREFIX = os.path.expanduser("~/.local/share/c251-wine")
UV4 = (WINE_PREFIX + "/drive_c/users/Sighthesia/AppData/Local"
       "/Keil_v5/UV4/UV4.exe")
PROJ = os.path.join(PROJ_DIR, "AI8051U_DirectApp.uvproj")
OBJ = os.path.join(PROJ_DIR, "Objects")
HEX = os.path.join(OBJ, "AI8051U_DirectApp.hex")
LOG = "/tmp/opencode/directapp_build.log"

OUTROOT = os.path.join(PROJ_DIR, "bench-variants")
MANIFEST = os.path.join(OUTROOT, "manifest.json")


def defines_of(target: str) -> str:
    """Read one target's Define field, so the archive can record it."""
    text = open(PROJ, encoding="utf-8", errors="replace").read()
    m = re.search(r"<TargetName>%s</TargetName>(.*?)<Define>([^<]*)</Define>"
                  % target, text, re.S)
    return m.group(2) if m else ""


def main() -> int:
    os.makedirs(os.path.dirname(LOG), exist_ok=True)
    defines = defines_of("DirectApp")

    # `--gate-b4` builds the gate negative test: motor enable acknowledged, but
    # B4 (current sense) left open.  It is the one case where this target gets a
    # define, and it is deliberately NOT a bench variant -- BENCH_RUN requires
    # every blocker closed (bench_run.c #errors otherwise), which is exactly what
    # this test needs to violate.
    variant = "directapp"

    # This target must build with an empty Define field.  A non-empty one means
    # somebody left a bench define behind, and the resulting image is not the safe
    # one -- refuse rather than archive it.
    if defines.strip():
        print("DirectApp target has defines set: %r" % defines)
        print("That field must stay empty -- see AGENTS.md.  Refusing to build.")
        return 2

    env = dict(os.environ)
    env["WINEPREFIX"] = WINE_PREFIX
    cmd = ["wine", UV4, "-r", PROJ, "-t", "DirectApp", "-j0", "-o", LOG]

    print("building: %s" % " ".join(cmd[-4:]))
    subprocess.run(cmd, cwd=PROJ_DIR, env=env, capture_output=True)

    try:
        text = open(LOG, encoding="utf-8", errors="replace").read()
    except OSError:
        print("no build log at %s" % LOG)
        return 2
    size = None
    err = None
    for line in text.splitlines():
        if "Program Size:" in line:
            size = line.strip()
        if "Error(s)" in line:
            err = line.strip()
    print("    %s" % (size or "no Program Size line"))
    print("    %s" % (err or "no Error(s) line"))
    if not (err and "0 Error(s)" in err):
        print("BUILD FAILED")
        return 1

    if not os.path.isfile(HEX):
        print("no hex at %s" % HEX)
        return 2

    dest = os.path.join(OUTROOT, variant)
    os.makedirs(dest, exist_ok=True)
    out_hex = os.path.join(dest, "AI8051U_DirectApp_%s.hex" % variant)
    shutil.copy2(HEX, out_hex)
    raw = open(out_hex, "rb").read()
    digest = hashlib.sha256(raw).hexdigest()
    code = re.search(r"code=(\d+)", size or "")
    code = code.group(1) if code else ""

    with open(os.path.join(dest, "build.txt"), "w", encoding="utf-8") as f:
        f.write("variant: %s\n" % variant)
        f.write("target: DirectApp\n")
        f.write("description: the safe image -- motor enable not acknowledged, "
                "B2..B5 open, stays in directAppSafeIdleLoop()\n")
        f.write("defines: %s\n" % (defines or "(none; the DirectApp target's Define field must be empty)"))
        f.write("%s\n%s\n" % (size, err))

    entries = []
    if os.path.isfile(MANIFEST):
        try:
            entries = json.loads(open(MANIFEST, encoding="utf-8").read())
        except (ValueError, OSError):
            entries = []
    entries = [e for e in entries if e.get("variant") != variant]
    entries.append({
        "variant": variant,
        "hex": os.path.basename(out_hex),
        "code": code,
        "bytes": len(raw),
        "sha256": digest,
        "description": "DirectApp target, no bench defines, motor path gated off",
    })
    entries.sort(key=lambda e: e.get("variant", ""))
    with open(MANIFEST, "w", encoding="utf-8") as f:
        json.dump(entries, f, indent=1, ensure_ascii=False)
        f.write("\n")

    print("\narchived %s" % out_hex)
    print("  sha256 %s" % digest[:16])
    print("  %d bytes, code %s" % (len(raw), code))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
