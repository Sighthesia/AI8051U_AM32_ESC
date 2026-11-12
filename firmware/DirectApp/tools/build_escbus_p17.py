#!/usr/bin/env python3
"""Build the opt-in P1.7 HDSEL receiver experiment without pruning archives.

The MCU input route is unverified on hardware. This does not flash the board.
"""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import build_variants as variants


def main():
    name = "escbus_p17_rx"
    extra = "ESC_BUS_ENABLED=1,ESC_BUS_P17_RX_EXPERIMENT=1,ESC_BUS_NODE_ADDRESS=1"
    description = "EXPERIMENTAL P1.7 HDSEL RX only, external CTRL arming, no TEL; route not bench verified"
    original = variants.read_defines()
    try:
        if not variants.build(name, extra, description):
            return 1
    finally:
        variants.set_defines(original)
    destination = Path(variants.OUTROOT) / name
    image = destination / ("AI8051U_BenchRun_" + name + ".hex")
    digest = hashlib.sha256(image.read_bytes()).hexdigest()
    root = Path(variants.PROJ_DIR).parents[1]
    commit = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=root, text=True).strip()
    diff = subprocess.check_output(["git", "diff", "HEAD", "--", "firmware", ":(exclude)firmware/DirectApp/bench-variants"], cwd=root)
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
        "hardware_verified": False, "flashed": False, "description": description,
    }
    (destination / "provenance.json").write_text(json.dumps(provenance, indent=2) + "\n")
    manifest = Path(variants.MANIFEST)
    entries = json.loads(manifest.read_text()) if manifest.exists() else []
    entries = [entry for entry in entries if entry.get("variant") != name]
    entries.append({"variant": name, "hex": image.name, "sha256": digest,
                    "bytes": image.stat().st_size, "description": description})
    manifest.write_text(json.dumps(entries, indent=1, ensure_ascii=False) + "\n")
    print("HEX:", image)
    print("SHA256:", digest)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
