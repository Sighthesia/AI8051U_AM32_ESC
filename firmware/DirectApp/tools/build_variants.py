#!/usr/bin/env python3
"""Build BenchRun variants with different bench macros, archiving each hex.

Each variant gets its own output directory so the images cannot be confused
with one another on the bench.  The .uvproj Define field is restored to its
original value when the run finishes, even if a build fails.

usage:
    python3 build_variants.py                 # build every variant
    python3 build_variants.py adv0 adv3       # build selected ones
"""
import hashlib
import json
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
# Retired variants whose archived image must survive prune_retired().
#
# ss15hold is the only image with evidence of working (full speed on the 1700KV
# motor, 2026-11-04) and it cannot be rebuilt from the current source -- the
# result is a different binary whose filter_level differs, measured not to reach
# full speed.  Deleting it therefore deletes the only known-good reference, which
# is what happened once already.
KEEP_IMAGES = {"ss15hold"}

# The sha256 prefix each protected archive must still have.  build() refuses to
# overwrite an archive that still matches, so the only way to lose these bytes is
# deliberately (--force-archive) or by deleting the file.
PROTECTED_SHA = {"ss15hold": "9a8aa233ba8118c3"}

OUTROOT = os.environ.get("AI8051U_OUTROOT", os.path.join(PROJ_DIR, "bench-variants"))
MANIFEST = os.path.join(OUTROOT, "manifest.json")

# Variants that are no longer needed for the current line of investigation.
#
# Kept in the table rather than deleted: each one is the image behind a
# recorded bench result (see bench-variants/README.md and BENCHRUN.md), and
# deleting the definition would make those notes unreproducible.  They are
# simply not built by default, and their hex is removed from bench-variants/ so
# the directory only holds images that still match the current source.
#
# A name listed here can still be built explicitly: build_variants.py adv0
#
RETIRED = {
    # Advance-angle sweep: all four values measured, none changed the rattle.
    # Conclusion recorded in BENCHRUN.md 7.10; no reason to rebuild them.
    "adv0", "adv1", "adv3",

    # Duty sweep around 10-20 %: superseded by the profile mode, and the
    # 20 % region is now known to trip nFAULT.
    "d225", "d250", "d275", "d325", "d350", "d375",
    "thr15", "thr20",

    # 2026-11-05: the attempt to rebuild ss15hold from current source.  Five
    # images were built, each testing one hypothesis for the speed loss, and
    # every one of them turned slowly (see bench-variants/README.md).  They
    # exist only to document that the search failed; keeping them flashable is
    # how the wrong image gets burned and a result gets attributed to the wrong
    # code.  The definitions stay so a recorded run can still be reproduced.
    "ss15pre", "ss15cur", "ss15nn", "ss15fl2", "ss15crx",

    # 正弦启动观察变体：只为验证 advanceincrement() 的相位方向，不是常规台架
    # 镜像（它跑的是 926 rpm 的开环正弦步进，不是闭环换相）。需要时显式点名。
    "ss_sine",

    # Soft-start experiments: the start/run split is now part of the profile.
    #
    # ss15hold is NOT retired in the ordinary sense -- it is the only image with
    # real evidence of working (full speed on 1700KV, 2026-11-04), and it cannot
    # be rebuilt: the current source produces a different binary (15876 vs 15393)
    # whose filter_level went 2 -> 10, which changes zero-cross behaviour and was
    # measured not to reach full speed.  It stays listed here so the default run
    # does not overwrite it, and prune_retired() is told to keep its directory via
    # KEEP_IMAGES.  Do not remove it from KEEP_IMAGES.
    "ss10hold", "ss15hold", "ss20", "ss20s10",

    # Coarse duty sweep: replaced by the profile for high->low and braking.
    "sweep", "sweepfast",

    # Profile images from the 2026-10-21 high-speed / brake investigation.
    # Every question they answered is recorded in BENCHRUN.md 7.16-7.19, and
    # the rattle they were chasing turned out to be the board (see
    # bench-variants/README.md).  Keeping seven near-identical 50 kB hex files
    # around is how the wrong one gets flashed.  Rebuild explicitly if a new
    # board needs the comparison again: build_variants.py hs45coast
    "hs45noguard", "hs45hold", "hs45coast", "hs45brake", "hs90brake",
}

BASE = ("DIRECT_APP_BENCH_RUN=1,DIRECT_APP_MOTOR_ENABLE_ACK=1,"
        "DIRECT_APP_B2_CLOCK_CLOSED=1,DIRECT_APP_B3_INPUT_CLOSED=1,"
        "DIRECT_APP_B4_CURRENT_CLOSED=1,DIRECT_APP_B5_CN3_CLOSED=1")


def duty_to_throttle(duty: int) -> int:
    """Invert input.c's map(input, 47, 2047, minimum_duty_cycle, 2000).

    minimum_duty_cycle = startup_power / 2 = 30 for BENCH_STARTUP_POWER 60.
    Returned value is what DIRECT_APP_BENCH_THROTTLE must be so that
    duty_cycle_setpoint lands on `duty` out of 2000.
    """
    lo, hi, out_lo, out_hi = 47, 2047, 30, 2000
    return lo + round((duty - out_lo) * (hi - lo) / (out_hi - out_lo))


def duty_variant(duty: int) -> str:
    """Define string for a target commanded duty out of 2000.

    Below 10 % the default clamps are already wide enough.  Above it, all three
    macros have to move together or one of them silently trims the result:
    the compile-time #error, BENCH_DUTY_CEILING, and startup_max_duty_cycle
    (raised by directAppBenchInit when the opt-in is set).
    """
    throttle = duty_to_throttle(duty)
    if duty <= 200:
        return "DIRECT_APP_BENCH_THROTTLE=%d" % throttle
    return ("DIRECT_APP_BENCH_ALLOW_OVER_10PCT=1,"
            "DIRECT_APP_BENCH_THROTTLE=%d,"
            "BENCH_DUTY_CEILING=%d" % (throttle, duty))


def duty_entry(duty: int) -> tuple:
    """(defines, description) for a target duty, named by what it really reaches.

    The throttle field is an integer, so the inverse map lands within one count
    of the requested duty.  The description quotes the achieved value, not the
    requested one, so the bench notes cannot claim a duty the image never
    commands.
    """
    throttle = duty_to_throttle(duty)
    actual = 30 + (throttle - 47) * (2000 - 30) // (2047 - 47)
    return (duty_variant(duty),
            "%.1f %% duty (%d/2000), 15 deg advance" % (100.0 * actual / 2000, actual))


def soft_start_entry(target_duty: int, start_duty: int = 298) -> tuple:
    """Two-stage throttle: start on `start_duty`, move to `target_duty` once closed.

    This is the bench request that a single fixed duty cannot express.  The
    start duty is the middle of the window that was measured to start cleanly
    (11.2-15 %); the target is whatever is being characterised.
    """
    throttle = duty_to_throttle(target_duty)
    actual_t = 30 + (throttle - 47) * (2000 - 30) // (2047 - 47)
    actual_s = start_duty
    defines = ("DIRECT_APP_BENCH_ALLOW_OVER_10PCT=1,"
               "DIRECT_APP_BENCH_THROTTLE=%d,"
               "BENCH_DUTY_CEILING=%d,"
               "DIRECT_APP_BENCH_SOFT_START=1,"
               "BENCH_SOFT_START_DUTY=%d"
               % (throttle, max(target_duty, start_duty), start_duty))
    return (defines,
            "soft start %.1f%% then %.1f%% (target %d/2000)"
            % (100.0 * actual_s / 2000, 100.0 * actual_t / 2000, actual_t))

def stage_entry(start_duty: int, target_duty: int) -> tuple:
    """Explicit two-stage bench setup, with both duties stated in the name.

    Soft start makes it possible to ask a question a single fixed duty
    cannot: does the motor survive the start at X and then the run at Y?
    Separating them also isolates "the loop never closed" from "the larger
    duty killed it", which look the same from the bench.
    """
    target_throttle = duty_to_throttle(target_duty)
    starts = "%d/2000 (%.1f %%)" % (start_duty, 100.0 * start_duty / 2000)
    targets = "%d/2000 (%.1f %%)" % (target_duty, 100.0 * target_duty / 2000)
    defines = ("DIRECT_APP_BENCH_ALLOW_OVER_10PCT=1,"
               "DIRECT_APP_BENCH_THROTTLE=%d,"
               "BENCH_DUTY_CEILING=%d,"
               "DIRECT_APP_BENCH_SOFT_START=1,"
               "BENCH_SOFT_START_DUTY=%d"
               % (target_throttle, max(start_duty, target_duty), start_duty))
    return (defines, "start %s -> target %s" % (starts, targets))


def sweep_entry(step_ms: int, cycles: int, top: int = 400) -> tuple:
    """Full-range duty sweep from BENCH_SOFT_START_DUTY up to `top`.

    `top` is capped by BENCH_DUTY_CEILING (400 = 20 %) because that #error is
    the only thing standing between the bench and an over-current event.
    """
    defines = ("DIRECT_APP_BENCH_ALLOW_OVER_10PCT=1,"
               "DIRECT_APP_BENCH_THROTTLE=%d,"
               "BENCH_DUTY_CEILING=%d,"
               "DIRECT_APP_BENCH_SWEEP=1,"
               "BENCH_SWEEP_STEP_MS=%d,"
               "BENCH_SWEEP_CYCLES=%d"
               % (duty_to_throttle(top), top, step_ms, cycles))
    return (defines,
            "sweep 10%%..%.0f%% in 8 steps, %d ms/step, %d cycles"
            % (100.0 * top / 2000, step_ms, cycles))


def profile_entry(high: int, low: int, brake: int, high_ms: int,
                  low_ms: int, brake_ms: int, cycles: int,
                  max_interval_us: int = 0, ramp_ms: int = 1500) -> tuple:
    """High -> low -> brake profile.  Needs the high-speed opt-in above 20 %.

    max_interval_us is the runaway backstop (commutation interval in us); 0
    disables it.  It is per-variant because the safe ceiling depends on the
    duty: 45 % cannot exceed ~20k rpm, 90 % can exceed 40k.
    """
    defines = ("DIRECT_APP_BENCH_ALLOW_OVER_10PCT=1,"
               "DIRECT_APP_BENCH_ALLOW_HIGH_SPEED=1,"
               "DIRECT_APP_BENCH_THROTTLE=%d,"
               "BENCH_DUTY_CEILING=%d,"
               "DIRECT_APP_BENCH_PROFILE=1,"
               "BENCH_PROFILE_HIGH_DUTY=%d,"
               "BENCH_PROFILE_LOW_DUTY=%d,"
               "BENCH_PROFILE_BRAKE_DUTY=%d,"
               "BENCH_PROFILE_HIGH_MS=%d,"
               "BENCH_PROFILE_LOW_MS=%d,"
               "BENCH_PROFILE_BRAKE_MS=%d,"
               "BENCH_PROFILE_CYCLES=%d,"
               "BENCH_MAX_SPEED_INTERVAL_US=%d,"
               "BENCH_PROFILE_RAMP_MS=%d"
               % (duty_to_throttle(high), high, high, low, brake,
                  high_ms, low_ms, brake_ms, cycles, max_interval_us, ramp_ms))
    brk = "coast" if brake == 0 else "brake %d" % brake
    guard = "no overspeed guard" if max_interval_us == 0 else "stop below %d us" % max_interval_us
    return (defines,
            "profile high %d -> low %d -> %s, %d/%d/%d ms, %d cycles, %s"
            % (high, low, brk, high_ms, low_ms, brake_ms, cycles, guard))


# name -> extra defines, description
# 闸门负向测试：要验证「任一阻断项打开时电机路径被拦住」，就得留一个打开。
# 但那不能用 BenchRun target —— bench_run.c 有编译期约束：
#     #if DIRECT_APP_BLOCKERS_OPEN != 0
#     #error "DIRECT_APP_BENCH_RUN needs every blocker closed"
# 那条 #error 是对的（台架就是要驱动电机），所以负向测试走 DirectApp target，
# 见 tools/build_directapp.py --gate-b4。
#
# 这个机制仍然有用：direct_app.h 里的 DIRECT_APP_Bx_*_CLOSED 都是 #ifndef 保护的，
# 追加 `...=0` 撤不掉已有的 `...=1`，必须缩短 BASE。
BASE_B4_OPEN = ("DIRECT_APP_BENCH_RUN=1,DIRECT_APP_MOTOR_ENABLE_ACK=1,"
                "DIRECT_APP_B2_CLOCK_CLOSED=1,DIRECT_APP_B3_INPUT_CLOSED=1,"
                "DIRECT_APP_B5_CN3_CLOSED=1")


# name -> 完整 BASE（覆盖 BASE）。目前没有变体用它，保留是为了上面那个场景。
BASE_OVERRIDE = {}


VARIANTS = {
    # Baseline: identical to the image already on the board.  Kept so the
    # comparison has a control built by the same toolchain in the same session.
    "base": ("", "10 % throttle, 15 deg advance (control)"),

    "base_diag": ("DIRECT_APP_BENCH_DIAG=1", "10 % throttle, binary UART state frames at 230400 8N1 (tools/dbg/decode_frames.py)"),
    # Same image with the periodic L1 frame suppressed, so the RX channel owns
    # the wire.  Use this one with tools/dbg/read_mem.py --watch: the frames are
    # pure interference when the host is polling memory, and before the L2
    # magic was separated they corrupted responses outright.
    "base_rx": ("DIRECT_APP_BENCH_DIAG=1,DIRECT_APP_BENCH_DIAG_NO_FRAMES=1",
                "base_diag without periodic frames; RX read-memory only (tools/dbg/read_mem.py)"),
    # Same as base_rx but with the runaway-interval filter level pinned high
    # from the start, so filter_level is not the only variable.
    "rx_f10": ("DIRECT_APP_BENCH_DIAG=1,DIRECT_APP_BENCH_DIAG_NO_FRAMES=1,"
               "DIRECT_APP_BENCH_FILTER_LEVEL=10",
               "base_rx with filter_level starting at 10 instead of 0"),
    # Comparator output on P4.1 instead of the heartbeat, so a scope can time
    # the flip and calibrate CMPCR2's digital-filter delay.  LED1 goes dark.
    "rx_cmpo": ("DIRECT_APP_BENCH_DIAG=1,DIRECT_APP_BENCH_DIAG_NO_FRAMES=1,"
                "DIRECT_APP_CMPO_ON_P41=1",
                "base_rx with the comparator output on P4.1 (no heartbeat) for "
                "scope timing of CMPCR2"),
    # CMPCR2 LCDTY sweep.  The measured comparator self-oscillation has a
    # 1.30 us half period and the 41-step window is only 1.025 us, so 41 cannot
    # reject it.  52 is the first value that clears the measured half period,
    # 63 is the 6-bit maximum.  All three keep the comparator on P4.1 so the
    # same scope channel can confirm whether the oscillation is gone.
    "rx_cmp52": ("DIRECT_APP_BENCH_DIAG=1,DIRECT_APP_BENCH_DIAG_NO_FRAMES=1,"
                 "DIRECT_APP_CMPO_ON_P41=1,DIRECT_APP_CMPCR2_LCDTY=52",
                 "rx_cmpo with CMPCR2 LCDTY=52 (window 1.300 us, just clears the "
                 "measured self-oscillation)"),
    "rx_cmp63": ("DIRECT_APP_BENCH_DIAG=1,DIRECT_APP_BENCH_DIAG_NO_FRAMES=1,"
                 "DIRECT_APP_CMPO_ON_P41=1,DIRECT_APP_CMPCR2_LCDTY=63",
                 "rx_cmpo with CMPCR2 LCDTY=63 (window 1.575 us, 6-bit maximum)"),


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

    # Fine sweep between the two points the bench actually distinguished:
    # 10 % rattles, 15 % runs continuously, 20 % stalls.  The transition is
    # somewhere in 10..15 and the failure mode changes by 20, so locate it
    # rather than guess.  Duty out of 2000.
    "d225": duty_entry(225),
    "d250": duty_entry(250),
    "d275": duty_entry(275),
    "d325": duty_entry(325),
    "d350": duty_entry(350),
    "d375": duty_entry(375),

    # Plan A: spin up on a duty known to work, then hand over to the target.
    # These are the bench's first images where the start and the run use
    # different throttles, so they directly test whether the failure is in the
    # start or in the run.
    # Start-hold: soft start on, but the target IS the start duty, so the
    # motor should simply keep running.  If it spins up and then coasts to a
    # stop here, the hand-over logic is broken and any 20 % result after it
    # would be meaningless.
    "ss10hold": stage_entry(200, 200),
    "ss15hold": stage_entry(298, 298),

    # 正弦启动观察变体：use_sine_start = 1 + 油门落在 48..137（tenKhzRoutine 的
    # 正弦步进区间）。只用于台架观察 advanceincrement() 的相位斜坡方向——
    # 那个函数在普通台架变体里每轮都被 phase_A_position = 0 覆盖，看不出效果。
    # 油门 100 对应 duty map(100,47,2047,30,2000) ≈ 83/2000 = 4 %，很低，
    # 正弦步进本来就是低速模式。
    "ss_sine": ("DIRECT_APP_BENCH_SINE_START=1,DIRECT_APP_BENCH_THROTTLE=100,"
                 "BENCH_DUTY_CEILING=100,DIRECT_APP_BENCH_SOFT_START=0",
                 "sine-start observation: use_sine_start=1, throttle 100 (in 48..137)"),

    # The same duty and soft-start as ss15hold, built on the am32-221-upgrade
    # branch where am32_221_contract.c is compiled in.  It is a SEPARATE name on
    # purpose: ss15hold means "the bytes that were measured at full speed on
    # 1700KV", and that sha must not change on one branch and not another.  This
    # one costs 3 bytes of code (three empty contract functions) and has not been
    # run yet, so it must not be confused with the baseline.
    "ss15hold221": stage_entry(298, 298),

    # ss15hold plus the serial diagnostic, so the start-up handover can be
    # sampled instead of guessed at.  Same duty/soft-start defines as ss15hold;
    # only BENCH_DIAG is added.  This is the image to use with
    # tools/dbg/read_mem.py --watch while chasing the open-loop -> closed-loop
    # transition: the interesting window is a few hundred milliseconds and
    # the LED cannot show it.
    "ss15rx": (stage_entry(298, 298)[0] +
               ",DIRECT_APP_BENCH_DIAG=1,DIRECT_APP_BENCH_DIAG_NO_FRAMES=1",
               "ss15hold + serial read-memory (no periodic frames)"),

    # ss15hold with the nFAULT stop disabled.
    #
    # The archived ss15hold (9a8aa233) that reaches full speed has no nFAULT
    # check at all -- bench_run.c gained one later, and it stops the motor after
    # 20 ticks (1 ms) of nFAULT being low.  That is the standing suspicion for
    # "current source builds do not reach full speed", so this variant removes
    # just that one behaviour and changes nothing else.  If it reaches full
    # speed, the difference is explained and the alignment work is confined to
    # nFAULT handling.
    "ss15nn": (stage_entry(298, 298)[0] + ",BENCH_STOP_ON_NFAULT=0",
               "ss15hold with the nFAULT stop disabled (isolates the 1 ms cutoff)"),

    # ss15hold built from the current source, with every bench guard left at its
    # default.  This is what ss15hold would build to if it were not pinned to the
    # 9a8aa233 archive.
    #
    # It exists because ss15hold itself cannot be rebuilt: the archive is the
    # only image with evidence of working, so build() refuses to overwrite it.
    # Use this name when the question is "does the current source behave like the
    # archive" rather than "what is in the archive".
    #
    # Current source differs from the archive by the nFAULT debounce, the
    # filter_level 2 -> 10 inversion, and the directAppFaultPinAsserted() change
    # that stopped rewriting the port mode 20000 times a second.
    "ss15cur": (stage_entry(298, 298)[0],
                "ss15hold from current source, defaults untouched (compare with 9a8aa233)"),

    "ss20": stage_entry(298, 400),      # start 14.9 % -> hold 20 %
    "ss20s10": stage_entry(200, 400),   # start 10 % -> 20 %

    # Sweep build.  One power-up walks the whole usable range up and back down
    # instead of one flash per point.
    "sweep": sweep_entry(1000, 3),
    "sweepfast": sweep_entry(400, 1),

    # High-speed experiments: high -> low -> brake, and the coast reference.
    # 90 % of a 25.2 V bus is about 22.7 V of drive; on a prop-less 12N14P that
    # is tens of thousands of rpm, so BENCH_MAX_SPEED_INTERVAL_US is set as a
    # backstop and nFAULT stops the run.
    # Guard OFF: the guard is the prime suspect for "spun up then coasted to
    # a stop", and it is the only difference from base, which runs fine.  If
    # this image runs the full profile, the guard was the cause.
    "hs45noguard": profile_entry(900, 200, 0, 2000, 2000, 1500, 3, 0),

    # Hold at 45 % with no low phase: separates "cannot start at 45 %" from
    # "cannot survive the 45 -> 10 transition".
    "hs45hold": profile_entry(900, 900, 0, 2000, 2000, 1500, 3, 0),

    # Guard on, but set from the measured speed rather than the nameplate.
    # 10 % measured 12000 rpm implies ~4760 effective KV, so 45 % is ~26 us;
    # 20 us corresponds to about 71000 rpm and cannot false-trip at 45 %.
    "hs45brake": profile_entry(900, 200, 1500, 2000, 2000, 1500, 3, 20),
    "hs45coast": profile_entry(900, 200, 0, 2000, 2000, 1500, 3, 20),
    # Guard OFF for 90 %.  The threshold cannot be set with any confidence at
    # this duty: the nameplate 1700 KV puts 90 % at 38 556 rpm (37 us), while
    # the measured 10 % = 12 000 rpm implies an effective ~4760 KV, i.e.
    # 107 957 rpm (13 us).  A 12 us guard therefore sits right on the predicted
    # operating point and would stop the run as soon as it reached speed.  The
    # current-limited supply is the protection here; a guard that trips at the
    # intended operating point is worse than none.
    "hs90brake": profile_entry(1800, 200, 1500, 2000, 2000, 1500, 2, 0, 4000),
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


MAP = os.path.join(PROJ_DIR, "Listings/BenchRun/AI8051U_BenchRun.map")


def stack_start() -> str:
    """起始地址 of ?STACK in EDATA, as hex, or None.

    The bench found that two builds with identical code size -- 15393 bytes in
    both, and not a single instruction reading the variable that differs -- turn
    at different speeds.  What separated them was where EDATA ran out of space
    for variables and the stack began: 0x280 and 0x281 ran at full speed, 0x282
    did not.  That is not explainable yet, and a non-monotonic result means it is
    not a simple alignment rule either.  Since it is cheap to record, every build
    writes it into build.txt: when a variant turns slowly, the first thing to
    compare is this number, not the code size.

    Returns None when the map cannot be read, so an older tree still builds.
    """
    try:
        with open(MAP, encoding="utf-8", errors="replace") as f:
            for line in f:
                if "?STACK" not in line:
                    continue
                m = re.match(r"^\s*([0-9A-F]+)H\s+([0-9A-F]+)H\s+([0-9A-F]+)H"
                             r"\s+\w+\s+UNIT\s+EDATA", line.replace("\r", ""))
                if m:
                    return m.group(1)
    except OSError:
        return None
    return None


def build(name: str, extra: str, desc: str, force_archive_names=(),
          base: str | None = None) -> bool:
    """Build one variant.

    `base` overrides BASE for the rare case where a variant must *omit* one of the
    gate defines rather than add to them.  Those defines are #ifndef-guarded in
    direct_app.h, so appending `...=0` cannot undo an existing `...=1` -- the gate
    test needs a shorter BASE, not a longer one.
    """
    defines = (base if base is not None else BASE) + ("," + extra if extra else "")
    set_defines(defines)
    # Wipe the object directory before every variant.
    #
    # UV4 is incremental: it recompiles a source only when the source is newer
    # than its .obj.  Switching the Define field does not touch the sources, so
    # the objects from the *previous* variant get linked into this one.  The
    # result depends on build order, not on the defines -- the same variant
    # built after different neighbours produced different code sizes and a
    # different sha256 (ss15hold: 15393 archived vs 15876 rebuilt from identical
    # sources and identical defines, while base_rx in the same run reproduced
    # exactly).  That is unreproducible-by-construction, and it silently
    # invalidates every "the sha did not change" claim in the bench records.
    shutil.rmtree(os.path.join(PROJ_DIR, "Objects", "BenchRun"),
                  ignore_errors=True)
    # UV4 writes its log with fopen(); if the directory does not exist the open
    # fails, no Program Size line appears, and this function used to report
    # BUILD FAILED even though the link had succeeded and Objects/BenchRun held
    # the correct hex.  That cost a full re-diagnosis once (the hex was right,
    # the report was wrong).  Create the directory instead of depending on the
    # caller having done it.
    logdir = "/tmp/opencode"
    os.makedirs(logdir, exist_ok=True)
    log = os.path.join(logdir, "build_%s.log" % name)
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
        # No log at all is not the same as a failed build.  Fall back to the
        # build_log.htm that UV4 writes next to the objects, so a missing -o
        # file cannot masquerade as a compile error.
        alt = os.path.join(PROJ_DIR, "Objects", "BenchRun",
                           "AI8051U_BenchRun.build_log.htm")
        try:
            txt = open(alt, encoding="utf-8", errors="replace").read()
            txt = re.sub(r"<[^>]+>", " ", txt)
            for line in txt.splitlines():
                if "Program Size:" in line:
                    size = line.strip()
                if "Error(s)" in line:
                    err = line.strip()
            print("    note: %s missing, read %s instead"
                  % (log, os.path.basename(alt)))
        except OSError:
            pass
    ok = bool(err) and "0 Error(s)" in err
    print("    %s" % (size or "no Program Size line"))
    _st = stack_start()
    if _st:
        print("    edata stack starts at 0x%s" % _st)
    print("    %s" % (err or "no Error(s) line"))
    if not ok:
        print("    BUILD FAILED (rc=%s)" % r.returncode)
        tail = (r.stdout or "")[-600:] + (r.stderr or "")[-600:]
        print("    " + tail.replace("\n", "\n    "))
        return False

    dest = os.path.join(OUTROOT, name)
    # Refuse to overwrite a protected archive unless --force-archive is given.
    #
    # KEEP_IMAGES already stops prune_retired() from deleting ss15hold, but an
    # explicit `build_variants.py ss15hold` still replaced its hex with a
    # current-source build -- twice in one session.  The directory name does not
    # change when that happens, so the next flash and the next record both refer
    # to a different binary than the one the archive documents.  Overwriting is
    # occasionally legitimate (deliberately re-baselining), hence the flag.
    if name in KEEP_IMAGES and os.path.isdir(dest):
        hex_path = os.path.join(dest, "AI8051U_BenchRun_%s.hex" % name)
        if os.path.isfile(hex_path):
            with open(hex_path, "rb") as handle:
                have = hashlib.sha256(handle.read()).hexdigest()[:16]
            if have.startswith(PROTECTED_SHA.get(name, "")):
                # The baseline is not merely "protected against accidental
                # overwrite"; it is the only image with evidence of running at
                # full speed, and it has been lost four times.  --force-archive
                # is a global flag that was passed for an unrelated variant and
                # silently took this one with it, so the flag alone is no longer
                # enough: re-baselining requires naming the variant explicitly.
                if name not in force_archive_names:
                    print("\n!!! %s is the baseline (%s) and will not be "
                          "overwritten.\n    Re-baselining it needs "
                          "--force-archive %s, not a bare --force-archive."
                          % (name, have, name))
                    return True
                print("\n!!! re-baselining %s (%s) because --force-archive %s "
                      "was given explicitly" % (name, have, name))
    os.makedirs(dest, exist_ok=True)
    shutil.copy2(os.path.join(PROJ_DIR, "Objects/BenchRun/AI8051U_BenchRun.hex"),
                 os.path.join(dest, "AI8051U_BenchRun_%s.hex" % name))
    with open(os.path.join(dest, "build.txt"), "w") as f:
        f.write("variant: %s\n" % name)
        f.write("description: %s\n" % desc)
        f.write("defines: %s\n" % defines)
        st = stack_start()
        if st:
            f.write("edata_stack_start: 0x%s\n" % st)
        f.write("%s\n%s\n" % (size, err))
    return True


def prune_retired() -> None:
    """Delete archived images for retired variants.

    Their hex was built from older source, so leaving it in bench-variants/
    invites flashing a stale image and attributing its behaviour to the current
    firmware -- which is exactly how a 20 % start was once mistaken for a 10 %
    one.  The definitions stay in VARIANTS so a recorded result can still be
    reproduced with an explicit name.
    """
    removed = []
    for name in sorted(RETIRED - KEEP_IMAGES):
        dest = os.path.join(OUTROOT, name)
        if os.path.isdir(dest):
            shutil.rmtree(dest)
            removed.append(name)
    if removed:
        print("\nremoved retired images: %s" % ", ".join(removed))


def _read_build_txt(name: str) -> dict:
    """Fields of one variant's build.txt, as written by build()."""
    path = os.path.join(OUTROOT, name, "build.txt")
    out = {"variant": name, "hex": None, "code": None,
           "bytes": None, "sha256": None, "description": None}
    try:
        txt = open(path, encoding="utf-8").read()
    except OSError:
        return out
    m = re.search(r"^description: (.+)$", txt, re.M)
    if m:
        out["description"] = m.group(1).strip()
    m = re.search(r"code=(\d+)", txt)
    if m:
        out["code"] = m.group(1)
    try:
        hexes = sorted(f for f in os.listdir(os.path.join(OUTROOT, name))
                       if f.endswith(".hex"))
    except OSError:
        hexes = []
    if hexes:
        out["hex"] = hexes[0]
        data = open(os.path.join(OUTROOT, name, hexes[0]), "rb").read()
        out["bytes"] = len(data)
        out["sha256"] = hashlib.sha256(data).hexdigest()
    return out


def write_manifest() -> None:
    """Recompute bench-variants/manifest.json from the hex files on disk.

    The manifest used to be maintained by hand, so every rebuild that produced
    a different image left it quoting stale code sizes and hashes.  A record
    that disagrees with the artefact it describes is worse than no record: it
    makes "is this the image I flash-tested" unanswerable.  Only images that
    are actually present are listed, which also keeps retired variants (their
    directories are pruned) out of it.
    """
    entries = []
    for name in sorted(os.listdir(OUTROOT)):
        if not os.path.isdir(os.path.join(OUTROOT, name)):
            continue
        entry = _read_build_txt(name)
        if entry["sha256"] is None:
            print("  manifest: skip %s (no hex)" % name)
            continue
        entries.append(entry)
    with open(MANIFEST, "w", encoding="utf-8") as f:
        f.write(json.dumps(entries, indent=1, ensure_ascii=False))
    print("\nmanifest: %d image(s) in %s" % (len(entries), MANIFEST))
    for e in entries:
        print("  %-12s code=%-6s bytes=%-6d %s"
              % (e["variant"], e["code"], e["bytes"], e["sha256"][:16]))


def main() -> int:
    argv = sys.argv[1:]
    # --force-archive used to be a bare flag, and passing it for one variant
    # took every protected archive with it -- that is how the baseline was lost
    # the fourth time.  It now names the variants it applies to.  A bare
    # --force-archive is still accepted for retired, unprotected variants, but
    # it never covers a PROTECTED_SHA entry.
    force_archive_names = set()
    explicit = []
    want_force = False
    for arg in argv:
        if arg == "--force-archive":
            want_force = True
        elif want_force and arg in VARIANTS:
            force_archive_names.add(arg)
            want_force = False
        elif arg.startswith("--force-archive="):
            force_archive_names.add(arg.split("=", 1)[1])
        else:
            want_force = False
            explicit.append(arg)
    # Default builds only the active set; retired variants need an explicit name.
    wanted = explicit or [n for n in VARIANTS if n not in RETIRED]
    unknown = [w for w in wanted if w not in VARIANTS]
    if unknown:
        print("unknown variant(s): %s" % ", ".join(unknown))
        print("available: %s" % ", ".join(VARIANTS))
        return 2

    original = read_defines()
    print("saving original BenchRun defines:\n  %s" % original)
    print("building %d variant(s): %s" % (len(wanted), ", ".join(wanted)))
    results = {}
    try:
        for name in wanted:
            extra, desc = VARIANTS[name]
            results[name] = build(name, extra, desc, force_archive_names,
                                  base=BASE_OVERRIDE.get(name))
    finally:
        set_defines(original)
        print("\nrestored original BenchRun defines")

    if not explicit:
        prune_retired()

    print("\n%-10s %-6s %s" % ("variant", "result", "description"))
    for name in wanted:
        print("%-10s %-6s %s" % (name, "OK" if results[name] else "FAIL",
                                 VARIANTS[name][1]))

    # Recompute after pruning so a fully-passing default run leaves a manifest
    # that matches the directory exactly.
    write_manifest()
    print("\nhex files in %s" % OUTROOT)
    return 0 if all(results.values()) else 1


if __name__ == "__main__":
    sys.exit(main())
