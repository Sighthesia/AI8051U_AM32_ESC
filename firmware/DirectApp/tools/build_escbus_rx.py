#!/usr/bin/env python3
"""Build an opt-in ESC Bus receive image without pruning or replacing archives.

    python3 firmware/DirectApp/tools/build_escbus_rx.py            # P1.6, CN3.2
    python3 firmware/DirectApp/tools/build_escbus_rx.py --pin16    # same thing
    python3 firmware/DirectApp/tools/build_escbus_rx.py --pin17    # archived experiment

P1.6 is the pin the netlist wires to CN3.2, i.e. the route a standard harness
reaches with ordinary 8-O-1 UART receive.  P1.7 is the HDSEL-on-TXD experiment
that is already archived; rebuilding it needs --pin17 and refuses to overwrite
the existing image unless --force-archive escbus_p17_rx is given, because a
rebuild from newer source is a different binary under the same name.

This sets the BenchRun Define field for one build and restores it afterwards.
It does not flash the board.
"""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys

import build_variants as variants

# name -> (define, description)
ROUTES = {
    "pin16": ("escbus_p16_rx",
              "ESC_BUS_P16_RX=1",
              "ESC Bus receive only on P1.6/CN3.2 (ordinary 8-O-1 UART), external "
              "CTRL arming, no TEL; CN3 route not yet bench-verified"),
    "pin16-v2": ("escbus_p16_rx_v2",
                 "ESC_BUS_P16_RX=1",
                 "P1.6 RX only: first commutation fix, nonblocking arming tone, bus timeout recovery; 10% cap"),
    "pin16-v3-compact": ("escbus_p16_rx_v3_compact",
                         "ESC_BUS_P16_RX=1,ESC_BUS_COMPACT_CTRL=1",
                         "P1.6 RX only, 12-byte compact CTRL only (no legacy decode, no "
                         "dual-format unlock), 10% cap, no TEL"),
    "pin17": ("escbus_p17_rx",
              "ESC_BUS_P17_RX_EXPERIMENT=1",
              "EXPERIMENTAL P1.7 HDSEL RX only, external CTRL arming, no TEL; "
              "route not bench verified"),
}


def main(argv):
    force = None
    route = "pin16"
    for arg in argv:
        if arg in ("--pin16", "--pin17", "--pin16-v2", "--pin16-v3-compact"):
            route = arg[2:]
        elif arg.startswith("--force-archive="):
            force = arg.split("=", 1)[1]
        else:
            print("usage: build_escbus_rx.py [--pin16|--pin17|--pin16-v2|--pin16-v3-compact] "
                  "[--force-archive=<variant>]")
            return 2

    name, define, description = ROUTES[route]
    destination = Path(variants.OUTROOT) / name
    image = destination / ("AI8051U_BenchRun_" + name + ".hex")
    if image.is_file() and force != name:
        print("%s already holds an archived image:\n  %s\n"
              "A rebuild from the current source is a different binary under the "
              "same variant name.\nRe-archiving it needs --force-archive=%s."
              % (name, image, name))
        return 1

    extra = "ESC_BUS_ENABLED=1," + define + ",ESC_BUS_NODE_ADDRESS=1"
    original = variants.read_defines()
    try:
        if not variants.build(name, extra, description):
            return 1
    finally:
        variants.set_defines(original)

    digest = hashlib.sha256(image.read_bytes()).hexdigest()
    root = Path(variants.PROJ_DIR).parents[1]
    commit = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=root, text=True).strip()
    diff = subprocess.check_output(
        ["git", "diff", "HEAD", "--", "firmware",
         ":(exclude)firmware/DirectApp/bench-variants"], cwd=root)
    (destination / "source.patch").write_bytes(diff)
    (destination / "SHA256SUMS").write_text(digest + "  " + image.name + "\n")
    for source, output in [
        (Path(variants.PROJ_DIR) / "Listings/BenchRun/AI8051U_BenchRun.map", "firmware.map"),
        (Path("/tmp/opencode/build_" + name + ".log"), "build.log"),
    ]:
        if source.exists():
            shutil.copy2(source, destination / output)
    source_files = subprocess.check_output(
        ["git", "ls-files", "firmware", "tools/escbus"], cwd=root, text=True).splitlines()
    source_hashes = {
        path: hashlib.sha256((root / path).read_bytes()).hexdigest()
        for path in source_files
        if "/bench-variants/" not in path
        and path.endswith((".c", ".h", ".py", ".uvproj", ".a51", ".src")) and (root / path).is_file()
    }
    provenance = {
        "source_files_sha256": source_hashes,
        "variant": name, "source_commit": commit, "source_patch_sha256": hashlib.sha256(diff).hexdigest(),
        "hex": image.name, "sha256": digest, "defines": variants.BASE + "," + extra,
        # The wire contract lives in the protocol header; record it explicitly so
        # an image can be matched to the frame format it was built against.
        "protocol_header": {
            "path": "firmware/Inc/escbus.h",
            "sha256": hashlib.sha256((root / "firmware/Inc/escbus.h").read_bytes()).hexdigest(),
        },
        "hardware_verified": False, "flashed": False, "description": description,
    }
    (destination / "provenance.json").write_text(json.dumps(provenance, indent=2) + "\n")
    # Recompute the shared manifest from the images on disk.  Appending one entry
    # by hand would leave every other entry's recorded size unverified.
    variants.write_manifest()
    print("HEX:", image)
    print("SHA256:", digest)
    print("commit:", commit)
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
