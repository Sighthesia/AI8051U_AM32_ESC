#!/usr/bin/env python3
"""Build BenchRun variants with different bench macros, archiving each hex.

Each variant gets its own output directory so the images cannot be confused
with one another on the bench.  The .uvproj Define field is restored to its
original value when the run finishes, even if a build fails.

usage:
    python3 build_variants.py                 # build every variant
    python3 build_variants.py adv0 adv3       # build selected ones
"""
import os
import re
import shutil
import subprocess
import sys
import xml.etree.ElementTree as ET

HERE = os.path.dirname(os.path.abspath(__file__))
PROJ_DIR = os.path.dirname(HERE)
PROJ = os.path.join(PROJ_DIR, "AI8051U_DirectApp.uvproj")
WINE_PREFIX = "/home/Sighthesia/.local/share/c251-wine"
UV4 = (WINE_PREFIX + "/drive_c/users/Sighthesia/AppData/Local"
       "/Keil_v5/UV4/UV4.exe")
OUTROOT = os.path.join(PROJ_DIR, "bench-variants")

BASE = ("DIRECT_APP_BENCH_RUN=1,DIRECT_APP_MOTOR_ENABLE_ACK=1,"
        "DIRECT_APP_B2_CLOCK_CLOSED=1,DIRECT_APP_B3_INPUT_CLOSED=1,"
        "DIRECT_APP_B4_CURRENT_CLOSED=1,DIRECT_APP_B5_CN3_CLOSED=1")

# name -> extra defines, description
VARIANTS = {
    # Baseline: identical to the image already on the board.  Kept so the
    # comparison has a control built by the same toolchain in the same session.
    "base": ("", "10 % throttle, 15 deg advance (control)"),

    # Advance sweep.  7.5 deg per step: 0 / 7.5 / 15 / 22.5.
    "adv0": ("DIRECT_APP_BENCH_ADVANCE_LEVEL=0", "10 % throttle, 0 deg advance"),
    "adv1": ("DIRECT_APP_BENCH_ADVANCE_LEVEL=1", "10 % throttle, 7.5 deg advance"),
    "adv3": ("DIRECT_APP_BENCH_ADVANCE_LEVEL=3", "10 % throttle, 22.5 deg advance"),

    # Throttle experiment.  All three macros together: raising only the
    # throttle leaves BENCH_DUTY_CEILING at 200 and the start phase is
    # separately clamped by startup_max_duty_cycle.
    #
    # The numbers below are the *commanded duty*, not the throttle travel.
    # map(320, 47, 2047, 30, 2000) = 298 -> 14.9 %, so ceiling 300.
    # map(423, 47, 2047, 30, 2000) = 400 -> 20.0 %, so ceiling 400.
    "thr15": ("DIRECT_APP_BENCH_ALLOW_OVER_10PCT=1,"
              "DIRECT_APP_BENCH_THROTTLE=320,"
              "BENCH_DUTY_CEILING=300",
              "15 % duty (298/2000), 15 deg advance"),
    "thr20": ("DIRECT_APP_BENCH_ALLOW_OVER_10PCT=1,"
              "DIRECT_APP_BENCH_THROTTLE=423,"
              "BENCH_DUTY_CEILING=400",
              "20 % duty (400/2000), 15 deg advance"),
}


def set_defines(defines: str) -> None:
    """Replace the BenchRun target's Define field, leaving everything else."""
    raw = open(PROJ, encoding="utf-8", errors="surrogateescape").read()
    # Locate the BenchRun target block, then its Define element.
    start = raw.index("<TargetName>BenchRun</TargetName>")
    m = re.compile(r"<Define>[^<]*</Define>").search(raw, start)
    if not m:
        raise RuntimeError("BenchRun Define element not found")
    new = raw[:m.start()] + "<Define>%s</Define>" % defines + raw[m.end():]
    open(PROJ, "w", encoding="utf-8", errors="surrogateescape").write(new)


def read_defines() -> str:
    raw = open(PROJ, encoding="utf-8", errors="surrogateescape").read()
    start = raw.index("<TargetName>BenchRun</TargetName>")
    m = re.compile(r"<Define>([^<]*)</Define>").search(raw, start)
    return m.group(1) if m else ""


def build(name: str, extra: str, desc: str) -> bool:
    defines = BASE + ("," + extra if extra else "")
    set_defines(defines)
    log = "/tmp/opencode/build_%s.log" % name
    cmd = ["wine", UV4, "-r", "AI8051U_DirectApp.uvproj",
           "-t", "BenchRun", "-j0", "-o", log]
    env = dict(os.environ, WINEPREFIX=WINE_PREFIX)
    print("\n=== %s : %s" % (name, desc))
    print("    defines: %s" % (extra or "(defaults)"))
    r = subprocess.run(cmd, cwd=PROJ_DIR, env=env,
                       capture_output=True, text=True, timeout=600)
    size = err = None
    try:
        txt = open(log, encoding="utf-8", errors="replace").read()
        for line in txt.splitlines():
            if "Program Size:" in line:
                size = line.strip()
            if "Error(s)" in line:
                err = line.strip()
    except OSError:
        pass
    ok = bool(err) and "0 Error(s)" in err
    print("    %s" % (size or "no Program Size line"))
    print("    %s" % (err or "no Error(s) line"))
    if not ok:
        print("    BUILD FAILED (rc=%s)" % r.returncode)
        tail = (r.stdout or "")[-600:] + (r.stderr or "")[-600:]
        print("    " + tail.replace("\n", "\n    "))
        return False

    dest = os.path.join(OUTROOT, name)
    os.makedirs(dest, exist_ok=True)
    shutil.copy2(os.path.join(PROJ_DIR, "Objects/BenchRun/AI8051U_BenchRun.hex"),
                 os.path.join(dest, "AI8051U_BenchRun_%s.hex" % name))
    with open(os.path.join(dest, "build.txt"), "w") as f:
        f.write("variant: %s\n" % name)
        f.write("description: %s\n" % desc)
        f.write("defines: %s\n" % defines)
        f.write("%s\n%s\n" % (size, err))
    return True


def main() -> int:
    wanted = sys.argv[1:] or list(VARIANTS)
    unknown = [w for w in wanted if w not in VARIANTS]
    if unknown:
        print("unknown variant(s): %s" % ", ".join(unknown))
        print("available: %s" % ", ".join(VARIANTS))
        return 2

    original = read_defines()
    print("saving original BenchRun defines:\n  %s" % original)
    results = {}
    try:
        for name in wanted:
            extra, desc = VARIANTS[name]
            results[name] = build(name, extra, desc)
    finally:
        set_defines(original)
        print("\nrestored original BenchRun defines")

    print("\n%-8s %-6s %s" % ("variant", "result", "description"))
    for name in wanted:
        print("%-8s %-6s %s" % (name, "OK" if results[name] else "FAIL",
                                VARIANTS[name][1]))
    print("\nhex files in %s" % OUTROOT)
    return 0 if all(results.values()) else 1


if __name__ == "__main__":
    sys.exit(main())
