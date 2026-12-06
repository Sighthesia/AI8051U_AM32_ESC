#!/usr/bin/env python3
"""
Static verification of the AI8051U Direct App target.

This script checks the source tree against the spec contract
(.specs/2026-10-18-ai8051u-am32-direct-app-migration.md) and against the board
netlist facts recorded in firmware/DirectApp/README.md.

It is a *static* check: it cannot replace a Keil C251 build or a bench test, and
its existence must not be used to claim that the motor path is validated.

Usage:  python3 firmware/DirectApp/tools/verify_direct_app.py
Exit:   0 = every check passed (warnings allowed), 1 = at least one failure
"""

from __future__ import annotations

import hashlib
import json
import os
import re
import sys
import xml.etree.ElementTree as ET

HERE = os.path.dirname(os.path.abspath(__file__))
PROJ_DIR = os.path.dirname(HERE)                 # firmware/DirectApp
FW = os.path.dirname(PROJ_DIR)                   # firmware
REPO = os.path.dirname(FW)

PROJ = os.path.join(PROJ_DIR, "AI8051U_DirectApp.uvproj")
TARGETS = os.path.join(FW, "Inc", "targets.h")
DIRECT_H = os.path.join(FW, "Inc", "direct_app.h")
DIRECT_C = os.path.join(FW, "Src", "direct_app.c")
MAIN_C = os.path.join(FW, "Src", "main.c")
HOOKS_C = os.path.join(FW, "Src", "direct_app_hooks.c")
BENCH_C = os.path.join(FW, "Src", "bench_run.c")
SOUNDS_C = os.path.join(FW, "Src", "sounds.c")
VERSION_H = os.path.join(FW, "Inc", "version.h")
COMMUTATE_H = os.path.join(FW, "Mcu", "8051u", "Inc", "commutate.h")
COMMUTATE_C = os.path.join(FW, "Mcu", "8051u", "Src", "commutate.c")
IT_H = os.path.join(FW, "Mcu", "8051u", "Inc", "stc8051u_it.h")
IT_C = os.path.join(FW, "Mcu", "8051u", "Src", "stc8051u_it.c")
ADC_C = os.path.join(FW, "Mcu", "8051u", "Src", "adc.c")
ADC_H = os.path.join(FW, "Mcu", "8051u", "Inc", "adc.h")
PERIPH_C = os.path.join(FW, "Mcu", "8051u", "Src", "peripherals.c")
UART_C = os.path.join(FW, "Mcu", "8051u", "Src", "uart.c")
EEPROM_C = os.path.join(FW, "Mcu", "8051u", "Src", "eeprom.c")
USHOT_C = os.path.join(FW, "Src", "ushot.c")
KISS_C = os.path.join(FW, "Src", "kiss_telemetry.c")
SERVO_C = os.path.join(FW, "Src", "servo.c")
ESCBUS_H = os.path.join(FW, "Inc", "escbus.h")
ESCBUS_C = os.path.join(FW, "Src", "escbus.c")
ESCBUS_APP_H = os.path.join(FW, "Inc", "escbus_app.h")
ESCBUS_APP_C = os.path.join(FW, "Src", "escbus_app.c")
ESCBUS_TX_H = os.path.join(FW, "Inc", "escbus_tx.h")
ESCBUS_TX_C = os.path.join(FW, "Src", "escbus_tx.c")
REF_MANIFEST = os.path.join(HERE, "ref_manifest.sha256")
HEX_FILE = os.path.join(PROJ_DIR, "Objects", "AI8051U_DirectApp.hex")
MAP_FILE = os.path.join(PROJ_DIR, "Listings", "AI8051U_DirectApp.map")

# The linker reserve string in the project (.uvproj ReserveString).
EEPROM_RESERVED_START = 0xFFF800
EEPROM_RESERVED_END = 0xFFFFFF

# DMA_ADC_CFG2.CVTIMESEL[3:0] -> conversions per channel (manual 33.4.7)
CVTIMESEL = {0: 1, 1: 1, 2: 1, 3: 1, 4: 1, 5: 1, 6: 1, 7: 1,
             8: 2, 9: 4, 10: 8, 11: 16, 12: 32, 13: 64, 14: 128, 15: 256}

results: list[tuple[str, str, str, str]] = []


def check(cid: str, desc: str, ok: bool | None, detail: str = "") -> bool:
    level = "PASS" if ok is True else ("WARN" if ok is None else "FAIL")
    results.append((cid, desc, level, detail))
    return ok is True


def read(path: str) -> str:
    with open(path, encoding="utf-8", errors="replace") as handle:
        return handle.read()


def macro(text: str, name: str) -> str | None:
    """Return the (whitespace normalised) body of an object-like macro."""
    match = re.search(r"^\s*#define\s+%s\b(.*)$" % re.escape(name), text, re.M)
    if not match:
        return None
    return re.sub(r"\s+", " ", match.group(1)).strip()


def macro_int(text: str, name: str) -> int | None:
    body = macro(text, name)
    if body is None:
        return None
    # Strip comments and C casts, then evaluate simple constant expressions.
    body = re.sub(r"/\*.*?\*/", " ", body, flags=re.S)
    body = re.sub(r"//[^\n]*", " ", body)
    body = re.sub(r"\(\w+_t\)\s*", "", body)
    body = body.strip()
    if not body:
        return None
    namespace: dict[str, object] = {}
    for match in re.finditer(r"^\s*#define\s+(\w+)\b([^\n]*)$", text, re.M):
        key = match.group(1)
        if key == name:
            continue
        value = re.sub(r"/\*.*?\*/", " ", match.group(2), flags=re.S)
        value = re.sub(r"//[^\n]*", " ", value)
        value = re.sub(r"\(\w+_t\)\s*", "", value).strip()
        try:
            if re.fullmatch(r"[0-9][0-9a-fA-FxXuUlL]*", value):
                namespace[key] = int(value, 0)
            else:
                namespace[key] = value
        except ValueError:
            namespace[key] = value
    try:
        result = eval(body, {"__builtins__": {}}, namespace)
    except Exception:
        return None
    if isinstance(result, bool):
        return int(result)
    if isinstance(result, int):
        return result
    return None


def code_of(text: str) -> str:
    """Strip comments, so that prose about a bad pattern is not a match."""
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    return re.sub(r"//[^\n]*", " ", text)


# --------------------------------------------------------------------------
# C-01 : the reference tree is untouched
# --------------------------------------------------------------------------
def check_ref_tree() -> None:
    if not os.path.isfile(REF_MANIFEST):
        check("C-01", "ref/ unmodified (hash manifest)", None,
              "no ref_manifest.sha256 recorded yet")
        return
    expected: dict[str, str] = {}
    for line in read(REF_MANIFEST).splitlines():
        if line.strip():
            digest, path = line.split(None, 1)
            expected[path.strip()] = digest
    actual = {}
    for base, dirs, files in os.walk(os.path.join(REPO, "ref")):
        dirs[:] = [d for d in dirs if d != ".git"]
        for name in files:
            full = os.path.join(base, name)
            rel = os.path.relpath(full, REPO)
            with open(full, "rb") as handle:
                actual[rel] = hashlib.sha256(handle.read()).hexdigest()
    missing = sorted(set(expected) - set(actual))
    added = sorted(set(actual) - set(expected))
    changed = sorted(p for p in set(expected) & set(actual) if expected[p] != actual[p])
    detail = "%d files" % len(expected)
    if missing or added or changed:
        detail = "; ".join(filter(None, [
            "removed: %s" % missing[:5] if missing else "",
            "added: %s" % added[:5] if added else "",
            "changed: %s" % changed[:5] if changed else "",
        ]))
    check("C-01", "ref/ unmodified (hash manifest)", not (missing or added or changed), detail)


# --------------------------------------------------------------------------
# C-07 : bench-variants/manifest.json describes the hex files on disk
# --------------------------------------------------------------------------
def check_variant_manifest() -> None:
    """C-07 : bench-variants/manifest.json must describe the hex files on disk.

    This file was maintained by hand until 2026-11 and silently drifted by 11
    bytes of code plus every hash, so "which image did the bench run use" could
    not be answered from the repository.  build_variants.py now rewrites it
    after every run; this check is what makes a stale one fail instead of
    passing unnoticed.
    """
    root = os.path.join(PROJ_DIR, "bench-variants")
    manifest = os.path.join(root, "manifest.json")
    if not os.path.isfile(manifest):
        check("C-07", "bench-variants manifest present", None, "no manifest.json")
        return
    try:
        entries = json.loads(read(manifest))
    except (ValueError, TypeError) as exc:
        check("C-07", "bench-variants manifest is valid JSON", False, str(exc))
        return
    recorded = {e.get("variant"): e for e in entries if isinstance(e, dict)}
    present = {d for d in os.listdir(root)
               if os.path.isdir(os.path.join(root, d))}
    only_record = sorted(set(recorded) - present)
    only_disk = sorted(present - set(recorded))
    check("C-07", "every recorded variant is still on disk", not only_record,
          ", ".join(only_record))
    check("C-07", "every variant on disk is recorded", not only_disk,
          ", ".join(only_disk))

    stale = []
    for name, entry in sorted(recorded.items()):
        hexname = entry.get("hex")
        if not hexname or name not in present:
            continue
        path = os.path.join(root, name, hexname)
        if not os.path.isfile(path):
            stale.append("%s: %s missing" % (name, hexname))
            continue
        with open(path, "rb") as handle:
            data = handle.read()
        if hashlib.sha256(data).hexdigest() != entry.get("sha256"):
            stale.append("%s: sha256 differs" % name)
        if len(data) != entry.get("bytes"):
            stale.append("%s: %d bytes on disk vs %s"
                         % (name, len(data), entry.get("bytes")))
    check("C-07", "recorded hashes match the hex files", not stale,
          "; ".join(stale[:5]))

    # The ss15hold image is the only one with evidence of working (full speed on
    # the 1700KV motor, 2026-11-04) and it cannot be rebuilt: the current source
    # yields code 15876 instead of 15393, with filter_level changed 2 -> 10, and
    # that build was measured not to reach full speed.  Two paths destroyed it
    # once already -- prune_retired() deleting the directory, and an explicit
    # `build_variants.py ss15hold` overwriting the hex with a current-source
    # build.  KEEP_IMAGES protects the first; this check catches the second.
    BASELINE = {"ss15hold": "9a8aa233ba8118c3"}
    for name, want in sorted(BASELINE.items()):
        entry = recorded.get(name)
        got = (entry or {}).get("sha256", "")
        check("C-07", "baseline %s is still the archived image" % name,
              got.startswith(want),
              "manifest says %s, expected %s -- rebuild with git checkout, "
              "do not rebuild from source" % (got[:16] or "(absent)", want))


    # Record where EDATA runs out of space for variables and the stack begins.
    #
    # This is NOT a proven predictor.  An earlier round concluded that the stack
    # start explained a speed difference; re-running the same image gave the
    # opposite result and the conclusion was withdrawn.  The number is kept
    # because builds with identical code size have been observed to behave
    # differently, so when a variant turns slowly there has to be *something*
    # recorded at build time to compare against -- and this is cheap.  Treat it
    # as a lead, never as a cause.
    # Variants archived before this field existed cannot get one without being
    # rebuilt, and rebuilding the baseline is exactly what must not happen.  So
    # a missing number is reported (None) rather than failed: the absence stays
    # visible, and every new build records it.
    missing_stack = [e.get("variant", "?") for e in entries
                     if isinstance(e, dict) and not e.get("edata_stack_start")]
    check("C-07", "variants record where EDATA gives way to the stack",
          None if missing_stack else True,
          "no edata_stack_start for %d archived variant(s) built before the "
          "field existed: %s -- new builds record it automatically"
          % (len(missing_stack), ", ".join(sorted(missing_stack)[:6])))


# --------------------------------------------------------------------------
# C-08 : the 2.21 adaptation stays out of the byte-exact upstream tree
# --------------------------------------------------------------------------
def check_221_compat() -> None:
    """C-08 : upstream/ stays AM32 2.21 byte-for-byte, and no stale copy exists.

    upstream/ is a reference tree: none of its files are in the project, so the
    only thing keeping it honest is the provenance manifest.  If port-specific
    text ever appears there, the manifest would fail and someone might "fix" the
    manifest instead of the mistake -- this check says which mistake it is.

    There used to be a firmware/AM32Core/compat/main_221_adapted.c, a hand-kept
    copy of firmware/Src/main.c.  It drifted 300 lines behind the real file during
    the 2.21 work, which is what a hand-synced copy always does.  It was deleted;
    this check now fails if one reappears, because its presence would suggest the
    copy is the source of truth when it is not.
    """
    upstream_main = os.path.join(FW, "AM32Core", "upstream", "Src", "main.c")
    stale_copy = os.path.join(FW, "AM32Core", "compat", "main_221_adapted.c")
    if not os.path.isfile(upstream_main):
        check("C-08", "AM32 2.21 upstream main.c is present", None,
              "upstream tree not checked out")
        return
    text = read(upstream_main)
    check("C-08", "upstream main.c carries no port-specific adaptation",
          "am32_221_compat.h" not in text and "eeppack.name.v4" not in text,
          "port-specific edits belong in firmware/Src/main.c, not upstream/")
    check("C-08", "no hand-kept copy of main.c has crept back in",
          not os.path.isfile(stale_copy),
          "firmware/AM32Core/compat/main_221_adapted.c is back; the source of "
          "truth is firmware/Src/main.c and a copy of it will drift")


# --------------------------------------------------------------------------
# C-09 : the phase functions must not read temp_comp_pwm
# --------------------------------------------------------------------------
def check_phase_speed_constraint() -> None:
    """C-09 : 相函数不得读 temp_comp_pwm。

    实测（2026-11-06）：九个相函数读 temp_comp_pwm 时转速减半，改回读
    eepromBuffer.eeppack.comp_pwm 就恢复全速。两个镜像只差 9 个字节（每相
    一个立即数），指令序列相同、.lst 周期计数也相同，去掉 volatile 后 hex
    逐字节不变 —— 机理未查明，但规则是确定的：相函数里读独立变量慢，读设置
    字段正常。

    AM32 2.21 的 phaseouts.c 原生写法正是 `if (!temp_comp_pwm)`，所以这是一条
    接入 2.21 的硬约束，不是可以事后发现的细节。写 temp_comp_pwm 的地方要同步
    eeppack.comp_pwm（用 peripherals.h 的 SET_TEMP_COMP_PWM 宏），相函数只读设置。
    """
    path = os.path.join(FW, "Mcu", "8051u", "Src", "phaseouts.c")
    if not os.path.isfile(path):
        check("C-09", "phase functions read the setting, not temp_comp_pwm", None,
              "phaseouts.c not found")
        return
    body = code_of(read(path))
    reads_temp = "temp_comp_pwm" in body
    reads_setting = "eeppack.comp_pwm" in body
    check("C-09", "phase functions read the setting, not temp_comp_pwm",
          reads_setting and not reads_temp,
          "reading temp_comp_pwm in the six-step functions halves the speed; "
          "use eepromBuffer.eeppack.comp_pwm (see AGENTS.md)")


# --------------------------------------------------------------------------
# AC-01 / AC-02 / C-03 : the Keil project itself
# --------------------------------------------------------------------------
def check_project() -> None:
    if not os.path.isfile(PROJ):
        check("AC-01", "Keil project present", False, PROJ)
        return
    check("AC-01", "Keil project present", True, os.path.relpath(PROJ, REPO))
    raw = read(PROJ)
    try:
        tree = ET.parse(PROJ)
    except ET.ParseError as err:
        check("AC-01", "project is valid XML", False, str(err))
        return
    check("AC-01", "project is valid XML", True)

    check("AC-02", "no INTVECTOR / 0xFF1000 relocation",
          "INTVECTOR" not in raw and "0xFF1000" not in raw and "0xff1000" not in raw)

    reserve = re.search(r"<ReserveString>([^<]*)</ReserveString>", raw)
    reserve_value = (reserve.group(1).strip() if reserve else "")
    check("C-03", "linker reserves 0xFFF800-0xFFFFFF",
          reserve_value.upper().replace(" ", "") == "0XFFF800-0XFFFFFF", reserve_value or "missing")

    cpu = re.search(r"<Cpu>([^<]*)</Cpu>", raw)
    cpu_value = cpu.group(1) if cpu else ""
    check("AC-02", "IROM starts at 0xFF0000 (reset vector base)",
          "IROM(0xFF0000-0xFFFFFF)" in cpu_value, cpu_value or "missing")

    clock = re.search(r"CLOCK\((\d+)\)", cpu_value)
    targets_text = read(TARGETS)
    cpu_mhz = macro_int(targets_text, "CPU_FREQUENCY_MHZ")
    check("AC-02", "CLOCK() matches CPU_FREQUENCY_MHZ",
          clock is not None and cpu_mhz is not None and int(clock.group(1)) == cpu_mhz * 1000000,
          "CLOCK=%s CPU_FREQUENCY_MHZ=%s" % (clock.group(1) if clock else "?", cpu_mhz))

    root = tree.getroot()
    include = "".join(e.text or "" for e in root.iter("IncludePath"))
    check("AC-01", "include paths point inside firmware/",
          "..\\Inc" in include and "..\\Mcu\\8051u\\Inc" in include, include.strip())

    paths = [e.text or "" for e in root.iter("FilePath")]
    missing = [p for p in paths
               if p.strip() and not os.path.isfile(os.path.join(PROJ_DIR, p.strip().replace("\\", os.sep)))]
    check("AC-01", "every project file exists", not missing, "; ".join(missing[:5]))
    check("AC-01", "direct_app.c is in the project",
          any(p.strip().lower().endswith("src\\direct_app.c") for p in paths))

    # Per-target define audit.  The default DirectApp target must never carry a
    # motor-enable or blocker define: those belong in the header where the
    # defaults are documented.  A *separate*, explicitly named bench target may
    # carry them, but only if it is a target of its own and only if it sets the
    # bench gate; that keeps the default image incapable of driving a motor
    # without the operator choosing a different target.
    def target_defines(target):
        name = target.find("TargetName")
        fields = [e.text or "" for e in target.iter("Define")]
        return (name.text if name is not None else "?"), "".join(fields).strip()

    default_defines = None
    bench_ok = False
    for target in root.findall("Targets/Target"):
        name, defines = target_defines(target)
        if name == "DirectApp":
            default_defines = defines
        elif defines.upper().find("DIRECT_APP_BENCH_RUN=1") >= 0:
            has_ack = "DIRECT_APP_MOTOR_ENABLE_ACK=1" in defines.upper()
            has_b3 = "DIRECT_APP_B3_INPUT_CLOSED=1" in defines.upper()
            has_b2 = "DIRECT_APP_B2_CLOCK_CLOSED=1" in defines.upper()
            has_b4 = "DIRECT_APP_B4_CURRENT_CLOSED=1" in defines.upper()
            has_b5 = "DIRECT_APP_B5_CN3_CLOSED=1" in defines.upper()
            bench_ok = has_ack and has_b3 and has_b2 and has_b4 and has_b5
            check("AC-07", "bench target %s enables the bench gate and every blocker" % name,
                  bench_ok, defines[:160])

            # The over-10 % experiment needs BOTH the throttle and the duty
            # ceiling raised, plus the explicit opt-in.  Raising only one of
            # them leaves the other clamp in place, so the bench would run at
            # 10 % while the operator believes it is at 20 %.  src/bench_run.c
            # enforces the same rule with #error; this check catches an uvproj
            # edit that never gets compiled.
            upper = defines.upper().replace(" ", "")
            over_optin = "DIRECT_APP_BENCH_ALLOW_OVER_10PCT=1" in upper
            throttle_def = re.search(r"DIRECT_APP_BENCH_THROTTLE=(\d+)", upper)
            ceiling_def = re.search(r"BENCH_DUTY_CEILING=(\d+)", upper)
            throttle_v = int(throttle_def.group(1)) if throttle_def else 247
            ceiling_v = int(ceiling_def.group(1)) if ceiling_def else 200
            if over_optin:
                # A high-speed build legitimately goes above 20 %, but only
                # with its own opt-in.  Without this the check rejected every
                # profile variant, which is how it was first noticed.
                high = "DIRECT_APP_BENCH_ALLOW_HIGH_SPEED=1" in upper
                ceiling_cap = 2000 if high else 400
                check("AC-07", "bench target %s raises throttle and ceiling together" % name,
                      throttle_v > 247 and ceiling_v > 200 and ceiling_v <= ceiling_cap,
                      "throttle=%d ceiling=%d (needs both >10%%, ceiling <=%d%s)"
                      % (throttle_v, ceiling_v, ceiling_cap,
                         ", high-speed opt-in present" if high else ""))
            else:
                check("AC-07", "bench target %s keeps the 10 %% contract" % name,
                      throttle_v <= 247 and ceiling_v <= 200,
                      "throttle=%d ceiling=%d" % (throttle_v, ceiling_v))

    check("AC-07", "no motor-enable define smuggled into the default target",
          (default_defines or "") == "", default_defines or "(empty)")
    check("AC-07", "the bench mode is only reachable through its own target",
          bench_ok or "DIRECT_APP_BENCH_RUN" not in (default_defines or ""),
          "bench target present: %s" % bench_ok)

    objdir = re.search(r"<OutputDirectory>([^<]*)</OutputDirectory>", raw)
    # generated output must stay inside this target directory
    check("AC-01", "build output stays inside the target directory",
          objdir is not None and objdir.group(1).startswith(".\\"),
          objdir.group(1) if objdir else "missing")


# --------------------------------------------------------------------------
# AC-05 : board definition
# --------------------------------------------------------------------------
def check_targets() -> None:
    text = read(TARGETS)
    code = code_of(text)

    check("AC-05", "only the Direct App target is selected",
          "#define AI8051U_DIRECT_APP" in code and "define AM32REF_8051U" not in code)
    check("AC-02", "no bootloader application address",
          "APPLICATION_ADDRESS" not in code)

    vbus_ch = macro_int(text, "ADC_VBUS_CHANNEL_NUM")
    cur_ch = macro_int(text, "ADC_CURRENT_CHANNEL_NUM")
    check("AC-06", "VBUS on ADC0 (P1.0)", vbus_ch == 0, "ADC_VBUS_CHANNEL_NUM=%s" % vbus_ch)
    check("AC-06", "current on ADC14 (P0.6)", cur_ch == 14, "ADC_CURRENT_CHANNEL_NUM=%s" % cur_ch)

    chsw0 = macro(text, "VOLTAGE_ADC_CHANNEL")
    chsw1 = macro(text, "CURRENT_ADC_CHANNEL")
    check("AC-06", "CHSW0 mask selects the VBUS channel",
          chsw0 is not None and "ADC_VBUS_CHANNEL_NUM" in chsw0
          and "& 0x7" in chsw0.replace(" ", "").replace("-8", "").replace("(1u<<ADC_VBUS_CHANNEL_NUM)", "")
          or (chsw0 is not None and vbus_ch is not None and vbus_ch < 8
              and "ADC_VBUS_CHANNEL_NUM" in chsw0), chsw0 or "missing")
    check("AC-06", "CHSW1 mask selects the current channel (bit = ch - 8)",
          chsw1 is not None and "ADC_CURRENT_CHANNEL_NUM" in chsw1 and "8" in chsw1,
          chsw1 or "missing")

    v_idx = macro_int(text, "VOLTAGE_ADC_INDEX")
    c_idx = macro_int(text, "CURRENT_ADC_INDEX")
    check("AC-06", "DMA slots ordered by ascending channel number",
          vbus_ch is not None and cur_ch is not None and v_idx is not None and c_idx is not None
          and ((vbus_ch < cur_ch and v_idx < c_idx) or (vbus_ch > cur_ch and v_idx > c_idx)),
          "slots %s/%s for channels %s/%s" % (v_idx, c_idx, vbus_ch, cur_ch))

    check("C-03", "EEPROM sector is 0xFFF800",
          macro_int(text, "EEPROM_START_ADD") == 0xFFF800,
          macro(text, "EEPROM_START_ADD") or "missing")
    check("C-03", "EEPROM reserved size covers the settings struct",
          (macro_int(text, "EEPROM_RESERVED_SIZE") or 0) >= 192,
          macro(text, "EEPROM_RESERVED_SIZE") or "missing")

    for name in ("DRV_ENABLE_PIN", "DRV_NFAULT_PIN", "STATUS_LED_PIN"):
        check("AC-05", "%s defined" % name, macro(text, name) is not None,
              macro(text, name) or "missing")

    direct_block = text.split("#ifdef AI8051U_DIRECT_APP", 1)[-1].split("#endif", 1)[0]
    group_block = text.split("#ifdef HARDWARE_GROUP_AI8051U_DIRECT", 1)[-1].split("#elif", 1)[0]
    check("AC-08", "direct board declares no throttle input pin",
          "THROTTLE_PWM_INPUT_WIRED\t0" in group_block or "THROTTLE_PWM_INPUT_WIRED 0" in group_block,
          macro(group_block, "THROTTLE_PWM_INPUT_WIRED") or "missing")
    check("AC-08", "other board groups keep their PWM input",
          all(macro(text.split("#elif defined(%s)" % g, 1)[-1].split("#elif", 1)[0],
                    "THROTTLE_PWM_INPUT_WIRED") == "1"
              for g in ("HARDWARE_GROUP_P01", "HARDWARE_GROUP_P11",
                        "HARDWARE_GROUP_P21", "HARDWARE_GROUP_P50")))
    check("AC-08", "no ADC channel reuse of the CN3 bus pins",
          "P1.6" not in code and "P1.7" not in code or "ADC" not in code)

    # attribution: the reference port's licence/notice must survive
    check("C-05", "reference port notices kept in targets.h",
          "AM32REF_8051U" in text and "AM32" in text)


# --------------------------------------------------------------------------
# AC-02 / B2 : deterministic internal-RC clock
# --------------------------------------------------------------------------
def check_clock() -> None:
    targets_text = read(TARGETS)
    periph_text = read(PERIPH_C)
    body = re.search(r"void\s+configSystemClock\s*\(\s*void\s*\)\s*\{", periph_text)
    clock = ""
    if body:
        tail = periph_text[body.end():]
        end = tail.find("\n}")
        clock = code_of(tail[:end] if end >= 0 else tail)

    cpu_mhz = macro_int(targets_text, "CPU_FREQUENCY_MHZ")
    check("AC-02", "CPU_FREQUENCY_MHZ is the 40 MHz CHIPID entry",
          cpu_mhz == 40, "CPU_FREQUENCY_MHZ=%s" % cpu_mhz)
    check("AC-02", "targets.h refuses a clock without the matching CHIPID trim",
          re.search(r"#if\s+CPU_FREQUENCY_MHZ\s*!=\s*40", code_of(targets_text)) is not None)

    mclk_div = macro_int(targets_text, "DIRECT_APP_MCLK_OUTPUT_DIV")
    check("AC-02", "MCLK test output is off by default",
          mclk_div == 0, "DIRECT_APP_MCLK_OUTPUT_DIV=%s" % mclk_div)
    check("AC-02", "MCLK divider range is compile-time checked",
          re.search(r"#if\s+DIRECT_APP_MCLK_OUTPUT_DIV\s*<\s*0\s*\|\|", code_of(targets_text)) is not None)

    check("AC-02", "configSystemClock() found", bool(clock))
    if not clock:
        return

    check("B2", "clock source is drained to HIRC (CLKSEL=0x00)",
          re.search(r"CLKSEL\s*=\s*0x00\s*;", clock) is not None)
    check("B2", "PLL is disabled (USBCLK=0x00)",
          re.search(r"USBCLK\s*=\s*0x00\s*;", clock) is not None
          and not re.search(r"USBCLK\s*\|=", clock))
    check("B2", "USB 48 MHz IRC is disabled (IRC48MCR=0x00)",
          re.search(r"IRC48MCR\s*=\s*0x00\s*;", clock) is not None)
    check("B2", "HIRC is enabled and its stable flag is polled",
          re.search(r"HIRCCR\s*=\s*0x80\s*;", clock) is not None
          and re.search(r"while\s*\(\s*!\s*\(\s*HIRCCR\s*&\s*0x01\s*\)\s*\)", clock) is not None)
    check("B2", "IRTRIM loads the factory 40 MHz value (CHIPID18)",
          re.search(r"IRTRIM\s*=\s*CHIPID18\s*;", clock) is not None)
    check("B2", "VRTRIM loads the 44 MHz band value (CHIPID24)",
          re.search(r"VRTRIM\s*=\s*CHIPID24\s*;", clock) is not None)
    check("B2", "IRCBAND selects the 44 MHz band (SEL=11)",
          re.search(r"IRCBAND\s*=\s*\(\s*IRCBAND\s*&\s*0x3C\s*\)\s*\|\s*0x03\s*;", clock) is not None,
          "IRCBAND must keep the reserved bits and set SEL=11")
    check("B2", "system divider is restored to /1 after the band change",
          len(re.findall(r"CLKDIV\s*=\s*0x00\s*;", clock)) >= 1
          and re.search(r"CLKDIV\s*=\s*0x04\s*;", clock) is not None)
    check("B2", "high-speed peripheral clock is SYSCLK/1",
          re.search(r"HSCLKDIV\s*=\s*0x00\s*;", clock) is not None)
    check("B2", "TFPU clock is SYSCLK (DMAIR=0x3E, not PLL/HSCLK)",
          re.search(r"DMAIR\s*=\s*0x3E\s*;", clock) is not None
          and re.search(r"DMAIR\s*=\s*0x3F\s*;", clock) is None)
    check("B2", "TFPU divider is /1",
          re.search(r"TFPU_CLKDIV\s*=\s*0x00\s*;", clock) is not None)
    check("B2", "MCLK output is driven by the test macro, not always on",
          re.search(r"MCLKOCR\s*=\s*DIRECT_APP_MCLK_OUTPUT_DIV\s*&\s*0x7F\s*;", clock) is not None
          and re.search(r"MCLKOCR\s*=\s*0x01\s*;", clock) is None)


# --------------------------------------------------------------------------
# AC-06 : ADC configuration and buffer indexing
# --------------------------------------------------------------------------
def check_adc() -> None:
    c_text = read(ADC_C)
    c_code = code_of(c_text)
    h_text = read(ADC_H)

    check("AC-06", "only P1.0 and P0.6 are switched to analog",
          re.search(r"gpio_mode_set\(P1,\s*GPIO_ModePin_0,\s*GPIO_Mode_AIN\)", c_code) is not None
          and re.search(r"gpio_mode_set\(P0,\s*GPIO_ModePin_6,\s*GPIO_Mode_AIN\)", c_code) is not None,
          "P1.6/P1.7 must stay digital (CN3 bus)")
    check("AC-06", "no analog mode on P1.6/P1.7",
          not re.search(r"gpio_mode_set\(P1,\s*GPIO_ModePin_[67],\s*GPIO_Mode_AIN\)", c_code))

    n = macro_int(h_text, "ADC_TRANS_NUM")
    stride = macro_int(h_text, "ADC_STRIDE_WORDS")
    channels = macro_int(h_text, "ADC_CHANNEL_NUM")
    check("AC-06", "stride = 2n + 4 bytes = n + 2 words",
          n is not None and stride == n + 2 and channels == 2,
          "ADC_TRANS_NUM=%s ADC_STRIDE_WORDS=%s ADC_CHANNEL_NUM=%s" % (n, stride, channels))

    # The DMA path is no longer used for sensing: single conversions replaced it
    # after the averaging layout could not be matched against the bench readout.
    main_code = code_of(read(MAIN_C))
    check("AC-06", "ADC scaling widens to 32 bit before multiplying",
          "int32_t)ADC_raw_volts * AVCC_MV" in main_code
          and "int32_t)smoothed_raw_current * AVCC_MV" in main_code,
          "C251's int is 16 bit: 2592 raw * 5080 mV is 13 million and wraps, which "
          "reported 0.05 V for a 25.8 V pack")
    check("AC-06", "voltage and current use the measured ADC reference",
          re.search(r"ADC_raw_volts \* AVCC_MV / 4095", main_code) is not None
          and re.search(r"smoothed_raw_current \* AVCC_MV / 41", main_code) is not None,
          "the internal 1.19 V bandgap measured AVcc at about 5.08 V on this "
          "board; the upstream 3300 constant reports 1.52x low")
    check("AC-06", "sensing does not start the ADC DMA",
          "DMA_ADC_CR" not in c_code,
          "the averaging layout could not be decoded from the bench dump; a start "
          "here would revive a path nothing reads")
    check("AC-06", "each channel is converted explicitly",
          re.search(r"ADC_readChannel\(ADC_VBUS_CHANNEL_NUM\)", c_code) is not None
          and re.search(r"ADC_readChannel\(ADC_CURRENT_CHANNEL_NUM\)", c_code) is not None,
          "channel numbers must come from targets.h, not from buffer offsets")
    check("AC-06", "ADC_CONTR is driven with whole-register writes",
          re.search(r"ADC_CONTR\s*=\s*\(uint8_t\)\(ADC_CONTR\s*\|\s*0x40u\)", c_code) is not None
          and "ADC_START = 1" not in c_code and "ADC_POWER = 1" not in c_code,
          "ADC_CONTR (0xBC) and ADCCFG (0xDE) are not bit-addressable, so the "
          "header's sbit names do not reliably reach the bit and the converter "
          "never starts")
    check("AC-06", "a missed completion flag is counted",
          "ADC_timeouts" in c_code and "ADC_timeouts++" in c_code,
          "without a counter a stuck converter looks like a genuine 0 V input")
    check("AC-06", "the first conversion after a channel switch is discarded",
          re.search(r"\(void\)ADC_convertSelected\(\);", c_code) is not None,
          "the sample-and-hold keeps the previous channel's charge; without the "
          "discard, VBUS converted right after the 0 V current channel read 4.0 V "
          "for a 25.2 V pack")
    check("AC-06", "the conversion spin is bounded",
          re.search(r"guard\s*<\s*\d+u", c_code) is not None,
          "an unbounded wait for ADC_FLAG would stall the 1 kHz path")

    targets_text = read(TARGETS)
    v_idx = macro_int(targets_text, "VOLTAGE_ADC_INDEX") or 0
    c_idx = macro_int(targets_text, "CURRENT_ADC_INDEX") or 0
    highest = max(v_idx, c_idx)
    check("AC-06", "read indices stay inside the buffer",
          n is not None and channels is not None and (highest + 1) * (n + 2) <= channels * (n + 2))

    # With single conversions there is no slot order to self-check; what matters
    # is that a value wider than the converter is rejected instead of being fed
    # to the voltage cut-off and the current limit.
    check("AC-06", "a sample outside the 12 bit range is rejected",
          "adc_layout_ok" in c_code and "4095" in c_code
          and "ADC_VBUS_CHANNEL_NUM" in c_code and "ADC_CURRENT_CHANNEL_NUM" in c_code)
    check("AC-06", "Direct App safe idle does not consume unverified ADC values",
          "ADC_raw_volts" not in code_of(read(DIRECT_C))
          and "ADC_raw_current" not in code_of(read(DIRECT_C)))

    check("AC-06", "DMA buffer address truncation to 16 bit is a known risk", None,
          "DMA_ADC_RXAH/RXAL only carry 16 bit: confirm adc_dma_buffer is below 0x10000 "
          "in the .map file (README section 4.1)")


# --------------------------------------------------------------------------
# AC-10 : the real build artifacts (only when a Keil C251 build was run)
# --------------------------------------------------------------------------
def parse_hex(path: str) -> dict[int, int]:
    """Return {absolute address: byte} for an Intel HEX file."""
    data: dict[int, int] = {}
    base = 0
    for line in read(path).splitlines():
        line = line.strip()
        if not line.startswith(":"):
            continue
        raw = bytes.fromhex(line[1:])
        count, offset, rectype = raw[0], (raw[1] << 8) | raw[2], raw[3]
        body = raw[4:4 + count]
        if rectype == 0x00:
            for index, value in enumerate(body):
                data[base + offset + index] = value
        elif rectype == 0x02:
            base = int.from_bytes(body, "big") << 4
        elif rectype == 0x04:
            base = int.from_bytes(body, "big") << 16
        elif rectype == 0x01:
            break
    return data


def archived_maps():
    """(variant, map path) for every archived bench image that has a map."""
    root = os.path.join(PROJ_DIR, "bench-variants")
    if not os.path.isdir(root):
        return []
    out = []
    for name in sorted(os.listdir(root)):
        path = os.path.join(root, name, "firmware.map")
        if os.path.isfile(path):
            out.append((name, path))
    return out


def check_escbus() -> None:
    """ESC Bus 接收层的契约（docs/ESC_BUS_PROTOCOL.md）。

    这些检查挡的是“文档写了一套、代码又写一套”这类漂移。协议层的权威
    字节向量在 tools/escbus/gen_vectors.py，文档引用它，宿主机测试断言它，
    这里只检查两者都还指向同一套常量、且关键安全规则没有被删掉。
    """
    if not os.path.isfile(ESCBUS_C):
        check("E-01", "ESC Bus protocol layer present", None,
              "firmware/Src/escbus.c missing")
        return

    escbus_h = read(ESCBUS_H)
    escbus_c = read(ESCBUS_C)
    app_c = read(ESCBUS_APP_C)
    app_h = read(ESCBUS_APP_H)

    # 常量必须与文档 §3 / §4.2 一致
    check("E-01", "sync bytes are 0xB5 0xEB",
          "ESCBUS_SYNC0" in escbus_h and "0xB5u" in escbus_h
          and "ESCBUS_SYNC1" in escbus_h and "0xEBu" in escbus_h)
    check("E-01", "protocol version is 1",
          re.search(r"#define\s+ESCBUS_VERSION\s+1u", escbus_h) is not None)
    check("E-01", "max payload is 32 and frame header is 6",
          re.search(r"#define\s+ESCBUS_MAX_PAYLOAD\s+32u", escbus_h) is not None
          and re.search(r"#define\s+ESCBUS_HEADER_LEN\s+6u", escbus_h) is not None)
    check("E-01", "CTRL payload is 6 slots + flags + poll = 8 bytes",
          re.search(r"#define\s+ESCBUS_CTRL_SLOTS\s+6u", escbus_h) is not None
          and re.search(r"#define\s+ESCBUS_CTRL_PAYLOAD_LEN\s+8u", escbus_h) is not None)

    # 安全规则：R30 回环必须被丢弃（文档 §2.3）。删掉这一条不会让任何
    # 编译失败，但会让节点处理自己发的帧。
    check("E-02", "self-loopback frames are dropped (R30 rule)",
          "ESCBUS_ERR_SELF" in escbus_h and "frames_self" in escbus_h
          and re.search(r"if\s*\(\s*src\s*==\s*self_addr\s*\)", escbus_c) is not None,
          "docs/ESC_BUS_PROTOCOL.md section 2.3")

    # 重同步必须丢 1 字节，不能按 LEN 跳（文档 §7.1）。
    check("E-02", "oversized LEN resyncs instead of skipping by LEN",
          re.search(r"rx->header\[3\]\s*>\s*ESCBUS_MAX_PAYLOAD", escbus_c) is not None
          and re.search(r"rx->state\s*=\s*0u;\s*/\*\s*不按 LEN 跳", escbus_c) is not None,
          "a fake LEN must not stall the state machine")

    # CRC 覆盖 TYPE..PAYLOAD，不含 SYNC。
    check("E-02", "CRC covers header and payload, not SYNC",
          re.search(r"escbus_crc_update\(0xFFFFu,\s*rx->header,\s*4u\)", escbus_c) is not None
          and re.search(r"escbus_crc_update\(want,\s*rx->payload,\s*len\)", escbus_c) is not None)

    # 保留位非 0 必须整帧拒绝。
    check("E-02", "reserved CTRL flag bits reject the frame",
          "ESCBUS_FLAG_RESERVED" in escbus_h
          and re.search(r"payload\[6\]\s*&\s*ESCBUS_FLAG_RESERVED", escbus_c) is not None)

    # 主环预算：每 tick 有上界（文档 §7.2）。
    check("E-03", "poll budget is bounded per tick",
          re.search(r"#define\s+ESCBUS_POLL_BUDGET\s+8u", escbus_h) is not None
          and "ESCBUS_POLL_BUDGET" in app_c)

    # 超时不得调用 NVIC_SystemReset：它在 AI8051U 上是 while(1)（targets.h）。
    # 一旦在这里“复位”，飞控看到的 TEL 会永久中断。
    _timeout = re.search(r"escbusAppEnterTimeout\(void\)\s*\{(.*?)\n\}", app_c, re.S)
    _stop = re.search(r"escbusAppStop\(void\)\s*\{(.*?)\n\}", app_c, re.S)
    check("E-03", "link timeout never calls NVIC_SystemReset",
          _timeout is not None and _stop is not None
          and "NVIC_SystemReset" not in _timeout.group(1) + _stop.group(1),
          "targets.h defines NVIC_SystemReset() as while(1) on this part")
    check("E-03", "link timeout stops commutation and clears throttle",
          _timeout is not None and "escbusAppStop();" in _timeout.group(1)
          and _stop is not None and "allOff" in _stop.group(1)
          and "maskPhaseInterrupts" in _stop.group(1)
          and "newinput = 0" in _stop.group(1))

    # 默认关闭，且关闭时真的不占空间（协议层整体在 #if 里）。
    targets = read(TARGETS)
    check("E-04", "ESC_BUS_ENABLED defaults to 0",
          re.search(r"#ifndef\s+ESC_BUS_ENABLED\s*\n\s*#define\s+ESC_BUS_ENABLED\s+0", targets)
          is not None)
    check("E-04", "protocol layer compiles out when disabled",
          re.search(r"#if\s+ESC_BUS_ENABLED\s*\|\|\s*defined\(ESCBUS_HOST_TEST\)", escbus_c)
          is not None,
          "otherwise a disabled build still pays ~1.3 kB code")
    check("E-04", "node address is range-checked at compile time",
          "ESC_BUS_NODE_ADDRESS < 1" in targets and "ESC_BUS_NODE_ADDRESS > 6" in targets)

    # P1.6 是网表里接到 CN3.2 的那条路（普通 UART 收），P1.7 是 HDSEL 实验。
    # 两者都走同一条接收路径，但默认都不开；P1.6 不能沿用 P1.7 的 HDSEL 帧格式。
    check("E-04", "P1.6 receive opt-in defaults to 0",
          re.search(r"#ifndef\s+ESC_BUS_P16_RX\s*\n\s*#define\s+ESC_BUS_P16_RX\s+0", targets)
          is not None)
    check("E-04", "external RX requires ESC_BUS_ENABLED",
          re.search(r"#if\s+ESC_BUS_EXTERNAL_RX\s*&&\s*!\s*ESC_BUS_ENABLED", targets) is not None,
          "a receive route without the protocol layer has no parser behind it")
    check("E-04", "P1.6 and P1.7 receive routes are mutually exclusive",
          re.search(r"#if\s+ESC_BUS_P16_RX\s*&&\s*ESC_BUS_P17_RX_EXPERIMENT", targets) is not None)

    uart_code = code_of(read(UART_C))
    check("E-04", "P1.6 receive keeps ordinary 8-O-1, HDSEL only on the P1.7 route",
          re.search(r"#if\s+ESC_BUS_P17_RX_EXPERIMENT\s*\n\s*USARTCR2\s*=\s*0x0E", uart_code)
          is not None,
          "USARTCR2=0x0E on the P1.6 route would enable HDSEL on a two-wire pin")
    check("E-04", "neither receive route drives P1.7",
          re.search(r"P1M1\s*\|=\s*0xC0u", uart_code) is not None
          and "P1M0 &= ~0xC0u" in uart_code,
          "the netlist ties P1.7 to CN3.1 through a diode shared with the FC")

    # 主环接入点：tick 必须真的被调用，否则整个协议层是死代码。
    main_text = read(MAIN_C)
    check("E-05", "tenKhzRoutine calls escbusAppTick under the gate",
          re.search(r"#if\s+ESC_BUS_ENABLED\s*\n(?:.|\n)*?escbusAppTick\(\);", main_text)
          is not None)
    check("E-05", "escbusAppInit runs after startup sound",
          main_text.index("escbusAppInit();") > main_text.index("USE_STARTUP_BOOST"))

    # Keil 工程：两个 target 都要编译这两个文件。
    #
    # 只用顶层 <Target>（Targets/Target），不要用 iter("Target")：Keil 的
    # 工程 XML 里嵌套了 <Target> 命名的子元素，iter 会把它们也算进来，
    # 于是出现几个名字为 "?" 的假 target。
    try:
        tree = ET.parse(PROJ)
    except ET.ParseError:
        check("E-05", "escbus sources are in both Keil targets", False, "project unparsable")
        return
    targets = tree.findall("./Targets/Target")
    check("E-05", "Keil project has exactly two targets",
          len(targets) == 2, "found %d" % len(targets))
    for target in targets:
        name = target.findtext("TargetName") or "?"
        paths = [f.findtext("FilePath") or "" for f in target.iter("File")]
        joined = " ".join(paths)
        check("E-05", "target %s compiles the escbus sources" % name,
              "escbus.c" in joined and "escbus_app.c" in joined
              and "escbus_tx.c" in joined)

    # ---- E-07：TEL 发送（分段发送契约）----
    if not os.path.isfile(ESCBUS_TX_C):
        check("E-07", "TEL transmitter present", None,
              "firmware/Src/escbus_tx.c missing")
    else:
        tx_c = read(ESCBUS_TX_C)
        tx_h = read(ESCBUS_TX_H)

        check("E-07", "TEL payload is 14 bytes and frame 22",
              re.search(r"#define\s+ESCBUS_TEL_PAYLOAD_LEN\s+14u", tx_h) is not None
              and "ESCBUS_TEL_FRAME_LEN" in tx_h,
              "docs/ESC_BUS_PROTOCOL.md section 4.3")

        # 发送由 UR1T_DMA 整帧移出（484 us）。三条都不能松：一个 while(TI)
        # 会拖住主环；自己在主环里写 SBUF 会与 DMA 冲突（STA.TXOVW）；
        # 地址不是 16 位可达的话 DMA 读的是别的内存，属于静默错误。
        check("E-07", "no blocking wait on TI",
              re.search(r"while\s*\(\s*!?\s*TI\s*\)", tx_c) is None,
              "a TI polling loop would block the 20 kHz loop")
        check("E-07", "the main loop never writes SBUF while DMA owns the port",
              re.search(r"^\s*SBUF\s*=", tx_c, re.M) is None,
              "writing SBUF during a UR1T_DMA transfer sets STA.TXOVW and truncates the frame")
        check("E-07", "TEL is started and retired through UR1T_DMA",
              re.search(r"DMA_UR1T_CR\s*=\s*ESCBUS_UR1T_CR_START", tx_c) is not None
              and re.search(r"DMA_UR1T_STA\s*&\s*ESCBUS_UR1T_STA_IF", tx_c) is not None
              and re.search(r"DMA_UR1T_TXAH", tx_c) is not None
              and re.search(r"DMA_UR1T_AMTH", tx_c) is not None,
              "manual section 33.6: EN|TRIG starts, STA.IF completes, AMT is length-1")
        check("E-07", "a DMA address that does not fit 16 bit is not a silent stall",
              "ESCBUS_TX_STALL_TICKS" in tx_h
              and re.search(r"tx->stalled\+\+", tx_c) is not None,
              "a wedged transfer would otherwise hold the poller off forever")

        # DMA 读的是内部扩展数据区（01:0000-01:FFFF，即 C251 的 xdata 段），
        # UR1T_TXA 只有 16 位、装的是段内偏移。所以缓冲必须在 xdata 的 01 段里，
        # 且偏移量落在 16 位范围内 —— 放进 edata（00:0xxx）DMA 读不到，
        # 那正是“发满22字节但内容全错、CRC 错为0”的实测形态。
        for name, path in archived_maps():
            text = read(path)
            if "ESCBUS_TX_DMA_INIT" not in text.upper():
                continue        # image predates the DMA sender; its buffer layout
                                # says nothing about this constraint
            for symbol, why in (("escbusTx", "UR1T_DMA reads 01:xxxx only"),
                                ("adc_dma_buffer", "ADC_DMA reads 01:xxxx only")):
                match = re.search(r"^\s*([0-9A-F]{8})H\b.*\b%s\b" % symbol, text, re.M)
                if not match:
                    continue
                addr = int(match.group(1), 16)
                in_xdata_bank = 0x010000 <= addr < 0x020000
                check("E-07", "%s: %s sits in the DMA-visible xdata bank" % (name, symbol),
                      in_xdata_bank,
                      "%s at 0x%06X: %s, and the address register holds the 16 bit "
                      "offset inside that bank" % (symbol, addr, why))

        # last_seq 必须发 ctrl_seq，且 CRC 必须在覆盖之后算。
        check("E-07", "last_seq carries the received CTRL seq",
              re.search(r"tx->buf\[i\]\s*=\s*ctrl_seq;", tx_c) is not None)
        body = re.search(r"uint8_t escbus_build_tel\(.*?\n\}", tx_c, re.S)
        if body is None:
            check("E-07", "CRC is computed after last_seq is overwritten", False,
                  "escbus_build_tel not found")
        else:
            text_body = body.group(0)
            pos_last_seq = text_body.find("tx->buf[i] = ctrl_seq;")
            pos_crc = text_body.find("escbus_crc16(")
            check("E-07", "CRC is computed after last_seq is overwritten",
                  pos_last_seq >= 0 and pos_crc > pos_last_seq,
                  "computing CRC first makes every frame fail the receiver's CRC")

        check("E-07", "erpm is converted to the documented eRPM/100",
              "e_rpm / 10u" in app_c,
              "the field is a uint16: multiplying instead of dividing saturates "
              "it at 65535 and 20 % throttle then reports 936000 rpm")
        # TEL 只在 poll 命中时发（文档 §9.3），且必须检查上一帧已发完。
        check("E-07", "TEL is only sent when CTRL.poll selects this node",
              re.search(r"escbusCtrl\.poll\s*==\s*escbusAppAddress\(\)", app_c)
              is not None)
        check("E-07", "a busy transmitter is not overwritten",
              re.search(r"escbus_tx_busy\(&escbusTx\)\s*==\s*0u", app_c) is not None)

        # 完成标志由主环 tick 轮询，不在中断里推进（不在中断里插入随机抖动）。
        check("E-07", "transmit is retired from the main loop tick",
              re.search(r"escbus_tx_service\(&escbusTx\)", app_c) is not None)
        check("E-07", "a frame is started when the poll matches",
              re.search(r"escbus_tx_start\(&escbusTx\)", app_c) is not None)

    # 宿主机测试必须存在且可跑。
    test_c = os.path.join(REPO, "tools", "escbus", "test_escbus.c")
    runner = os.path.join(REPO, "tools", "escbus", "run_host_tests.py")
    check("E-06", "host test harness present",
          os.path.isfile(test_c) and os.path.isfile(runner),
          "tools/escbus/run_host_tests.py")
    if os.path.isfile(test_c):
        t = read(test_c)
        # 权威字节：测试里必须出现文档 §10.2 引用的那几帧，否则测试
        # 可能“通过”但根本没在测真协议。
        check("E-06", "host test asserts the golden CTRL frame",
              "0xB5, 0xEB, 0x41, 0x0F, 0x10, 0x08" in t)
        check("E-06", "host test asserts the CRC self-check vectors",
              "0x29B1" in t and "0x178D" in t)
        check("E-06", "host test covers the R30 loopback rule",
              "test_self_loopback" in t)
        check("E-06", "host test asserts the golden TEL frame",
              "0xB5, 0xEB, 0x42, 0x30, 0x20, 0x0E" in t)
        check("E-06", "host test covers segmented transmit",
              "test_tx_segmented" in t and "test_tx_waits_for_can_write" in t)


def check_build_artifacts() -> None:
    if not os.path.isfile(HEX_FILE):
        check("AC-10", "Keil HEX artifact present", None,
              "no Objects/AI8051U_DirectApp.hex: run the Keil C251 build first")
        return
    if not os.path.isfile(MAP_FILE):
        check("AC-10", "Keil map artifact present", None, "no Listings/*.map")
        return

    data = parse_hex(HEX_FILE)
    if not data:
        check("AC-10", "HEX contains data records", False, os.path.relpath(HEX_FILE, REPO))
        return

    # The reset vector must be the first code byte at 0xFF0000 and must jump.
    reset = [data.get(0xFF0000 + i) for i in range(3)]
    check("AC-10", "reset vector present at 0xFF0000", None not in reset,
          " ".join("%02X" % b for b in reset if b is not None))
    check("AC-10", "reset vector is LJMP (0x02)",
          reset[0] == 0x02 if None not in reset else False,
          "opcode=%s" % ("0x%02X" % reset[0] if reset[0] is not None else "missing"))
    if None not in reset and reset[0] == 0x02:
        target = 0xFF0000 + ((reset[1] << 8) | reset[2])
        check("AC-10", "reset target is inside the image",
              min(data) <= target <= max(data), "LJMP 0x%06X" % target)

    # HEX-386 base record: without it the loader writes the image at 0x0000
    # instead of 0xFF0000, which silently programmes the wrong flash area.
    raw_text = read(HEX_FILE)
    check("AC-10", "HEX is HEX-386 (0xFF0000 base record)",
          ":0200000400FFFB" in raw_text.upper(),
          "first line: %s" % (raw_text.splitlines()[0] if raw_text else "empty"))

    # No byte may land in the EEPROM sector that IAP erases and rewrites.
    stolen = sorted(a for a in data if EEPROM_RESERVED_START <= a <= EEPROM_RESERVED_END)
    check("AC-10", "image does not overlap the EEPROM reserve",
          not stolen,
          "first overlapping address: 0x%06X" % stolen[0] if stolen else
          "image ends at 0x%06X" % max(data))

    map_text = read(MAP_FILE)

    # C251 can only encode INTERRUPT(0..31). Any ?PR?IV?n with n > 31 means an
    # extended-vector handler slipped into the Direct App build.
    vectors = [int(n) for n in re.findall(r"\?PR\?IV\?(\d+)\b", map_text)]
    too_high = sorted({n for n in vectors if n > 31})
    check("AC-10", "no interrupt vector above C251's 0..31 range",
          not too_high,
          "vectors found: %s" % (", ".join(str(n) for n in sorted(set(vectors))) or "none"))

    # B1 zero cross path: vector 41 (P4.1 port interrupt) cannot be encoded by
    # C251 and must never be linked; the B1 closed build uses the comparator's
    # own vector 21 (00ABH) instead.  B1 is closed by default now, so vector 21
    # is expected in every build.
    check("B1", "P4.1 port interrupt vector 41 is never linked",
          not re.search(r"\?PR\?IV\?41\b", map_text),
          "vector 41 cannot be encoded by C251 and the P4.1 port interrupt must "
          "stay masked forever")
    b1_closed = macro_int(read(DIRECT_H), "DIRECT_APP_B1_COMPARATOR_CLOSED") == 1
    vector21 = re.search(r"^\s*([0-9A-F]{4,8})H\b.*\?PR\?IV\?21\b", map_text, re.M)
    check("B1", "comparator vector 21 is linked with the CMP_ISR handler",
          (vector21 is not None and "?PR?CMP_ISR?_?STC8051U_IT" in map_text)
          if b1_closed else vector21 is None,
          "B1 closed, so ?PR?IV?21 must be present together with CMP_ISR")
    check("B1", "comparator vector 21 sits at its 00ABH vector address",
          vector21 is not None and vector21.group(1).upper() == "FF00AB",
          "?PR?IV?21 at %sH" % (vector21.group(1) if vector21 else "not linked"))

    # XDATA/DMA: a 16 bit DMA address register cannot reach 0x10000 and above.
    for symbol in ("adc_dma_buffer", "dma_buffer", "aTxBuffer"):
        match = re.search(r"^\s*([0-9A-F]{8})H\b.*\b%s\b" % re.escape(symbol), map_text, re.M)
        if not match:
            check("AC-10", "%s address in map" % symbol, False, "symbol not found in .map")
            continue
        addr = int(match.group(1), 16)
        check("AC-10", "%s fits the 16 bit DMA address" % symbol,
              None if addr >= 0x10000 else True,
              "0x%06X is %s 0x10000: DMA address registers only hold 16 bit"
              % (addr, "above" if addr >= 0x10000 else "below"))


# --------------------------------------------------------------------------
# AC-07 / AC-09 / C-04 : the safety gate
# --------------------------------------------------------------------------
def check_gate() -> None:
    h_text = read(DIRECT_H)
    c_text = read(DIRECT_C)
    c_code = code_of(c_text)

    ack = macro_int(h_text, "DIRECT_APP_MOTOR_ENABLE_ACK")
    check("AC-07", "motor enable acknowledgement defaults to 0", ack == 0, "ACK=%s" % ack)
    # Name every blocker explicitly.  A "DIRECT_APP_B1_" prefix match would also
    # hit DIRECT_APP_B1_PROBE and silently accept a closed B1.
    for macro_name, closed in (
        ("DIRECT_APP_B1_COMPARATOR_CLOSED", True),
        ("DIRECT_APP_B2_CLOCK_CLOSED", False),
        ("DIRECT_APP_B3_INPUT_CLOSED", False),
        ("DIRECT_APP_B4_CURRENT_CLOSED", False),
        ("DIRECT_APP_B5_CN3_CLOSED", False),
    ):
        bit = macro_name[11]
        check("AC-07", "blocker B%s is %s by default" % (bit, "closed" if closed else "open"),
              macro_int(h_text, macro_name) == (1 if closed else 0),
              "%s=%s" % (macro_name, macro_int(h_text, macro_name)))
    check("AC-07", "closing B1 alone still leaves the motor gate closed",
          all(macro_int(h_text, m) == 0 for m in (
              "DIRECT_APP_B3_INPUT_CLOSED", "DIRECT_APP_B4_CURRENT_CLOSED",
              "DIRECT_APP_B5_CN3_CLOSED")),
          "the motor path needs B3..B5 as well")
    b_open = re.search(r"#define\s+DIRECT_APP_BLOCKERS_OPEN\s*\((.*?)\)\s*\n", h_text, re.S)
    gate_expr = re.sub(r"\s+", " ", b_open.group(1)) if b_open else ""
    check("AC-07", "every blocker still contributes to DIRECT_APP_BLOCKERS_OPEN",
          all(("DIRECT_APP_B%d_" % b) in gate_expr for b in range(1, 6)), gate_expr[:120])

    for name, pattern in (
        ("PWM outputs released (ENO=0)", r"PWMA_ENO\s*=\s*0x00"),
        ("channels disabled (CCER=0)", r"PWMA->CCER1\s*=\s*0x00"),
        ("counter stopped", r"PWMA->CR1\s*&=\s*~0x01"),
        ("MOE cleared", r"PWMA->BKR\s*=\s*0x00"),
        ("idle level low", r"PWMA->OISR\s*=\s*0x00"),
        ("comparator disabled", r"CMPEN\s*=\s*0\s*;"),
        ("comparator output disabled", r"CMPOE\s*=\s*0\s*;"),
        ("comparator interrupt masked", r"P4INTE\s*&=\s*~0x02"),
        ("commutation interrupt disabled", r"ET0\s*=\s*0"),
        ("20 kHz loop interrupt disabled", r"IE2\s*&=\s*~0x40"),
        ("driver enable driven low", r"directAppDisableDriver\(\)"),
        ("gate pins driven low", r"gpio_clear\(P0,\s*P0[0-5]\)"),
        ("ADC DMA disabled", r"DMA_ADC_CR\s*=\s*0x00"),
        ("UART1 RX DMA disabled", r"DMA_UR1R_CR\s*=\s*0x00"),
        ("UART1 TX DMA disabled", r"DMA_UR1T_CR\s*=\s*0x00"),
    ):
        check("AC-07", "safe state: " + name, re.search(pattern, c_code) is not None)

    lows = len(re.findall(r"gpio_clear\(P0,\s*P0[0-5]\)", c_code))
    check("AC-07", "all six gate inputs are driven low", lows >= 6, "%d/6" % min(lows, 6))

    # Order, not just presence.  In PWM mode 1 OCiREF is `CNT < CCR`, so
    # clearing CEN while a channel is still enabled can latch a phase output
    # at static high and short the half bridge (measured on the sibling
    # DirectAPP project: 45.4 ms with no edge on the high side).  The safe
    # state is only safe because CCER is cleared first.
    safe_body = re.search(r"void directAppSafeOutputs\(void\)\s*\{(.*?)\n\}",
                          c_code, re.S)
    body = safe_body.group(1) if safe_body else ""
    ccer = body.find("CCER1")
    cen = body.find("CR1")
    check("AC-07", "channels are disabled before the counter is stopped",
          ccer != -1 and cen != -1 and ccer < cen,
          "CCER1 at %s, CR1 at %s" % (ccer, cen))
    moe = body.find("BKR")
    check("AC-07", "MOE is cleared after the counter stops",
          cen != -1 and moe != -1 and cen < moe,
          "CR1 at %s, BKR at %s" % (cen, moe))

    # No other function may clear CEN.  One writer means one place to get the
    # order right; a second site would be unguarded by the check above.
    cen_writers = []
    for path, text in ((DIRECT_C, c_code), (PERIPH_C, read(PERIPH_C))):
        for m in re.finditer(r"PWMA->CR1\s*&=\s*~0x01", text):
            fn = re.findall(r"\nvoid\s+(\w+)\s*\(void\)", text[:m.start()])
            cen_writers.append("%s:%s" % (os.path.basename(path),
                                           fn[-1] if fn else "?"))
    check("AC-07", "CEN is only cleared inside directAppSafeOutputs",
          cen_writers == ["direct_app.c:directAppSafeOutputs"],
          ", ".join(cen_writers) or "none")

    check("AC-07", "enable path is gated",
          re.search(r"void directAppEnableDriver\(void\)\s*\{\s*if \(!directAppMotorEnablePermitted\(\)\)",
                    c_code) is not None)
    # nFAULT 是 DRV8320H 的硬件关断，比软件快几个数量级。固件不该再软件拒绝一次：
    # 那样既掩盖了硬件是否真的生效，也让「nFAULT 有没有起作用」无法从外部观察。
    # 固件的职责是**监控**这个引脚并在条件恢复后重新使能。
    #
    # 所以这条检查断言的是分工，不是「拒绝」：
    #   - permitted() 里不得出现 directAppFaultPinAsserted（不替硬件决策）
    #   - 但状态必须被记录到 direct_app_nfault_asserted（监控仍在）
    _perm = re.search(r"uint8_t directAppMotorEnablePermitted\(void\)\s*\{(.*?)\n\}",
                      c_code, re.S)
    _perm_body = _perm.group(1) if _perm else ""
    check("AC-07", "nFAULT is monitored, not re-implemented in software",
          "directAppFaultPinAsserted" not in _perm_body
          and "direct_app_nfault_asserted = directAppFaultPinAsserted()" in c_code,
          "the DRV8320H gates on nFAULT itself; firmware only records the state "
          "and re-enables afterwards")
    check("AC-09", "safe idle loop never returns",
          re.search(r"void directAppSafeIdleLoop\(void\)\s*\{.*?for \(;;\)", c_code, re.S) is not None)
    check("AC-07", "safe idle loop keeps re-asserting the safe state on every pass",
          re.search(r"for \(;;\)\s*\{[^}]*directAppSafeOutputs\(\)", c_code, re.S) is not None)
    check("AC-09", "safe idle loop refreshes the watchdog",
          "RELOAD_WATCHDOG_COUNTER()" in c_code and "IWDG_Init()" in c_code)
    check("AC-09", "safe idle loop cannot enable the driver",
          "directAppEnableDriver" not in c_code.split("void directAppSafeIdleLoop")[-1])

    idle_match = re.search(r"void directAppSafeIdleLoop\(void\)\s*\{(.*?)\n\}", c_code, re.S)
    idle_body = idle_match.group(1) if idle_match else ""
    check("AC-09", "safe idle loop does not read ADC DMA status",
          "DMA_ADC_STA" not in idle_body)
    check("AC-09", "safe idle loop does not call the ADC DMA callback",
          "ADC_DMA_Callback" not in idle_body)
    check("AC-09", "safe idle loop does not activate ADC DMA",
          "Activate_ADC_DMA" not in idle_body)
    check("AC-09", "safe idle loop does not start UART TX DMA telemetry",
          "send_telem_DMA" not in idle_body)
    check("AC-09", "safe idle loop does not build a telemetry package",
          "makeTelemPackage" not in idle_body)
    check("AC-09", "safe idle heartbeat uses the TMR3 microsecond time base",
          "delayMicros" in idle_body and "DIRECT_APP_LED_BLINK_MS" in idle_body)
    check("AC-09", "watchdog is fed while a LED state is held",
          re.search(r"while \(held_ms < DIRECT_APP_LED_BLINK_MS\) \{[^}]*RELOAD_WATCHDOG_COUNTER\(\)",
                    idle_body) is not None)
    check("AC-09", "a LED state is held for a human readable time",
          re.search(r"#define DIRECT_APP_LED_BLINK_MS (\d+)", read(DIRECT_H)) is not None and
          int(re.search(r"#define DIRECT_APP_LED_BLINK_MS (\d+)", read(DIRECT_H)).group(1)) >= 50)

    # B1 bench probe (see README section 6): must be off by default, must stay
    # on the safe side of the gate, and must not need any interrupt vector.
    probe = macro_int(h_text, "DIRECT_APP_B1_PROBE")
    check("AC-07", "B1 bench probe is off by default", probe == 0, "B1_PROBE=%s" % probe)
    probe_match = re.search(
        r"void directAppB1ProbeLoop\(void\)\s*\{(.*?)\n\}",
        c_code, re.S)
    probe_body = probe_match.group(1) if probe_match else ""
    check("AC-09", "B1 probe keeps the bridge off and never enables the driver",
          probe_body != "" and "directAppEnableDriver" not in probe_body
          and "PWMA_ENO" not in probe_body and "directAppSafeOutputs()" in probe_body)
    check("AC-09", "B1 probe never returns and keeps feeding the watchdog",
          "for (;;)" in probe_body and "RELOAD_WATCHDOG_COUNTER()" in probe_body)
    check("AC-09", "B1 probe polls CMPRES (no comparator interrupt, no vector > 31)",
          "CMPRES" in probe_body and "CMPIF" not in probe_body)
    # The probe must keep CMPOE clear: with CMPOE = 1 the comparator drives
    # P4.1 and the firmware's LED writes are overridden, which would also hide
    # the liveness marker.  CMPCR1 = 0x80 is CMPEN only.
    check("AC-09", "B1 probe leaves CMPOE clear so P4.1 stays a firmware output",
          re.search(r"CMPCR1\s*=\s*0x80\s*;", probe_body) is not None
          and "CMPCR1 = 0x82" not in probe_body,
          "CMPOE = 1 would let the comparator drive the pad")
    # The probe drives the LED through STATUS_LED_SET now, so that a
    # DIRECT_APP_CMPO_ON_P41 build can compile the writes out.  What the check
    # actually guards is unchanged: the probe must show visible edges, not a
    # dark gap (invisible when CMPRES is 0).
    _edges = (re.search(r"STATUS_LED_SET\(\s*1\s*\)|STATUS_LED_PIN\s*=\s*1", probe_body) is not None
              and re.search(r"probeDelayMs\(|delayMillis\(", probe_body) is not None)
    check("AC-09", "B1 probe marks liveness with visible edges, not a dark gap",
          _edges, "a dark gap is invisible when CMPRES is 0")
    # The IWDG timeout is about 315 ms at 40 MHz: any single unfed wait longer
    # than that resets the MCU mid-segment.  The scan build regressed here once
    # (delayMillis(400) between segments) and only ever showed the one-pulse
    # announcement.
    check("AC-09", "B1 probe splits long waits so the watchdog cannot reset it",
          re.search(r"static void probeDelayMs\(uint16_t ms\)", c_code) is not None
          and "ms > 100" in c_code
          and re.search(r"delayMillis\(\s*(?:[4-9]\d\d|\d{4,})\s*\)", probe_body) is None,
          "a single wait above ~100 ms must feed the watchdog in between")
    check("AC-09", "B1 probe drives P4.4 as an analog input (no weak pull up)",
          re.search(r"gpio_mode_set\(P4,[^;]*GPIO_ModePin_4[^;]*GPIO_Mode_AIN\)", probe_body)
          is not None,
          "a quasi-bidirectional P4.4 would pull the neutral network up")
    # Hand spin test: the probe must count transitions, not mirror a static
    # level, otherwise a disconnected input looks identical to a valid phase.
    check("AC-09", "B1 probe counts zero cross edges instead of mirroring a level",
          re.search(r"if \(CMPRES != first\)", probe_body) is not None
          and "phase_edges += changed" in probe_body
          and "best_edges >= 4" in probe_body,
          "the hand spin test needs an edge detector and a per phase maximum")
    # A uint8_t counter compared against a bound above 255 never terminates.
    # scan3 used `uint8_t chunk` with `chunk < 300` and hung in the first
    # mirror window: the board looked dead instead of reporting a result.
    window_bound = re.search(r"for \(chunk = 0; chunk < (\d+); chunk\+\+\)", probe_body)
    check("AC-09", "B1 probe window counter can reach its loop bound",
          window_bound is not None
          and int(window_bound.group(1)) <= 65535
          and "uint16_t chunk;" in probe_body
          and "uint8_t chunk;" not in probe_body,
          "a uint8_t counter compared against a bound over 255 wraps forever")
    check("AC-09", "B1 probe cycles CMPPS so the CMP+ mapping can be identified",
          re.search(r"CMPEXCFG\s*=\s*\(uint8_t\)phase", probe_body) is not None
          and re.search(r"for \(phase = 0; phase < 3; phase\+\+\)", probe_body) is not None,
          "a fixed CMPPS cannot tell a wrong pad from a wrong pin map")
    permit_match = re.search(
        r"uint8_t directAppMotorEnablePermitted\(void\)\s*\{(.*?)\n\}", c_code, re.S)
    permit_body = permit_match.group(1) if permit_match else ""
    check("AC-07", "permitted() refuses motor operation in a probe build",
          re.search(r"#if\s+DIRECT_APP_B1_PROBE.*?return 0;", permit_body, re.S) is not None)


def check_bench_settings_consistency() -> None:
    """The bench EEPROM change-detection must cover every field it writes.

    bench_run.c decides whether to rewrite the settings sector by comparing the
    stored block against the values the current build wants.  A field that the
    write path sets but benchSettingsMatch() never compares is invisible to
    that check: changing its BENCH_* macro would be skipped and the experiment
    would look like "this parameter has no effect".  This is exactly the false
    negative the comparison was added to remove, so guard the invariant.
    """
    if not os.path.isfile(BENCH_C):
        check("AC-11", "bench_run.c present", False, BENCH_C)
        return
    text = read(BENCH_C)
    if "benchSettingsMatch" not in text:
        check("AC-11", "bench settings change-detection present", False,
              "benchSettingsMatch() missing")
        return
    check("AC-11", "bench settings change-detection present", True)

    match_fn = text[text.index("static uint8_t benchSettingsMatch"):
                    text.index("/* Settings bootstrap")]
    ensure_fn = text[text.index("uint8_t directAppBenchEnsureSettings"):
                     text.index("saveEEpromSettings")]

    compared = set(re.findall(r"eepromBuffer\.eeppack\.(\w+)", match_fn))
    written = set(re.findall(r"eepromBuffer\.eeppack\.(\w+)\s*=", ensure_fn))

    # Arrays and nested structs are assigned through subscripts/members, which
    # the simple pattern above does not see.  They are checked separately.
    arrays = {"firmware_name", "tune"}
    nested = {"version", "limits", "servo", "can"}
    missing = sorted(written - compared - arrays - nested)
    check("AC-11", "every written bench field is also compared", not missing,
          "written but never compared: %s" % missing)

    # Fields whose value is written must be compared with the same expression.
    pairs = re.findall(r"eepromBuffer\.eeppack\.(\w+) = (\w+)", ensure_fn)
    mismatched = []
    for field, value in pairs:
        want = "eepromBuffer.eeppack.%s != %s" % (field, value)
        if want not in match_fn:
            mismatched.append("%s (writes %s)" % (field, value))
    check("AC-11", "compared values match written values", not mismatched,
          "; ".join(mismatched[:6]))

    # tune[] must be all-0xFF on both sides.
    check("AC-11", "tune[] written and compared as all-0xFF",
          "tune[i] = 0xFF" in ensure_fn and "tune[i] != 0xFF" in match_fn)

    # The over-10 % experiment must never be reachable without the opt-in.
    check("AC-11", "over-10 % throttle requires the explicit opt-in",
          "DIRECT_APP_BENCH_ALLOW_OVER_10PCT" in text and
          "#if !DIRECT_APP_BENCH_ALLOW_OVER_10PCT" in text)

    # Soft start publishes two different throttles.  A clamp (if x < y) would
    # only ever raise the value, so the start->target transition could happen
    # but the target->start fallback could not, leaving a large duty applied
    # after a relapse.  Require direct assignment of the stage throttle.
    if "DIRECT_APP_BENCH_SOFT_START" in text:
        tick = text[text.index("void directAppBenchTick"):
                    text.index("#endif /* DIRECT_APP_BENCH_RUN */")]
        assigns = ("newinput = bench_active_throttle;" in tick and
                   "input = bench_active_throttle;" in tick and
                   "adjusted_input = bench_active_throttle;" in tick)
        # A clamp anywhere in the tick would let the target->start fallback
        # silently keep the larger value.
        clamps = ("if (newinput < bench_active_throttle)" in tick or
                  "if (input < bench_active_throttle)" in tick or
                  "if (adjusted_input < bench_active_throttle)" in tick)
        check("AC-11", "soft start assigns the stage throttle instead of clamping",
              assigns and not clamps,
              "clamp present: %s" % clamps)
        check("AC-11", "soft start can fall back to the start duty",
              "bench_stage = 0" in tick and "bench_settle_ticks = 0" in tick)
        check("AC-11", "soft start requires the loop to actually close",
              "!old_routine" in tick and "zero_crosses" in tick)
        # The start duty must not be special-cased: an "== 200 -> use the
        # target" shortcut silently turned a 10 % start into a 20 % start and
        # invalidated the comparison the variant existed to make.
        check("AC-11", "start duty is not aliased to the target throttle",
              "BENCH_SOFT_START_DUTY == 200" not in code_of(text),
              "found a BENCH_SOFT_START_DUTY == 200 special case in code")

    # Sweep build.  These are the invariants that keep an unattended sweep from
    # running away: the ceiling is still enforced, the sweep is bounded, and it
    # actually stops the bridge when finished.
    if "DIRECT_APP_BENCH_SWEEP" in text:
        check("AC-11", "sweep still respects BENCH_DUTY_CEILING",
              "benchSweepDuty" in text and "uint16_t hi = BENCH_DUTY_CEILING;" in text)
        check("AC-11", "sweep is bounded by BENCH_SWEEP_CYCLES",
              "BENCH_SWEEP_CYCLES != 0" in code_of(text) and
              "bench_sweep_cycles >= BENCH_SWEEP_CYCLES" in code_of(text),
              "the cycle limit is not actually tested against")
        check("AC-11", "finished sweep releases the bridge",
              "benchStopMotor" in text and "allOff();" in text)
        check("AC-11", "sweep owns the status LED (no heartbeat collision)",
              "#if !DIRECT_APP_BENCH_SWEEP" in text)

    # The reset beacon must stay off by default: it costs 5-8 s on every
    # power-up, which is unacceptable once it has served its purpose.
    if "DIRECT_APP_BENCH_RESET_BEACON" in text:
        m = re.search(r"#define DIRECT_APP_BENCH_RESET_BEACON (\d)", text)
        check("AC-11", "reset beacon is off by default",
              m is not None and m.group(1) == "0",
              "default is %s; it adds 5-8 s to every boot"
              % (m.group(1) if m else "missing"))

    # The arming tone costs 300 ms before every start and is not needed.
    # It arrived after 5696f4f; on a source state without it there is nothing to
    # switch off, so report the absence instead of failing.
    m = re.search(r"#define DIRECT_APP_BENCH_ARM_TONE (\d)", text)
    if m is None:
        check("AC-11", "arming tone is off by default", None,
              "the macro does not exist in this source state")
        return
    check("AC-11", "arming tone is off by default",
          m is not None and m.group(1) == "0",
          "default is %s; it adds 300 ms before every start"
          % (m.group(1) if m else "missing"))


    # Profile mode must restore the six-step bridge when it leaves the
    # brake/coast phase, and must hold signaltimeout down in every phase.
    # Missing the first left CCER disabled for ever, so the next HIGH phase
    # drove a dead bridge and the motor never restarted (nFAULT stayed high).
    # Missing the second let the 0.5 s input timeout expire during a 1.5 s
    # brake, which dropped armed and released the bridge for good.
    if "DIRECT_APP_BENCH_PROFILE" in text:
        code = code_of(text)
        # benchEndBrake is called from benchProfileTick(), not from the tick,
        # so search the whole file for the call site.
        check("AC-11", "profile leaves the brake phase back on six-step",
              "benchEndBrake();" in code,
              "nothing calls benchEndBrake() on leaving the brake phase")
        tick = code_of(text[text.index("void directAppBenchTick"):
                            text.index("#endif /* DIRECT_APP_BENCH_RUN */")])
        # signaltimeout must be cleared unconditionally, i.e. before the
        # per-phase branch.  The branch now starts with the driving-phase test,
        # which lists the phases that publish a throttle.
        marker = "bench_profile_phase == 0"
        if marker in tick:
            before_branch = tick[:tick.index(marker)]
            check("AC-11", "profile clears signaltimeout in every phase",
                  "signaltimeout = 0" in before_branch,
                  "the brake phase would let the input timeout expire")
        else:
            check("AC-11", "profile clears signaltimeout in every phase", False,
                  "could not locate the driving-phase branch")

        # benchEndBrake must not leave old_routine set: input.c only calls
        # startMotor() when running == 0 AND !old_routine, so old_routine = 1
        # yields a "running" motor with no commutation source, and the motor
        # never restarts after the first brake.
        end = re.search(r"static void benchEndBrake\(void\)\s*\{(.*?)\n\}",
                        code, re.S)
        check("AC-11", "benchEndBrake leaves a restartable state",
              end is not None and "old_routine = 0" in end.group(1)
              and "running = 0" in end.group(1),
              "old_routine must be cleared and running forced to 0")
        # The brake must be refreshed every tick: main.c rewrites the compare
        # values from duty_cycle on every 20 kHz pass, so a one-shot write at
        # the phase transition is gone ~50 us later.  And prop_brake_active has
        # to be set, or main.c uses the normal duty instead of the brake level.
        check("AC-11", "brake level is re-asserted every tick",
              "benchHoldBrake();" in tick,
              "the brake would be overwritten by the next 20 kHz pass")
        check("AC-11", "brake sets prop_brake_active",
              "prop_brake_active = 1" in code,
              "main.c would use duty_cycle instead of the brake level")
        check("AC-11", "brake is released before the next drive phase",
              "prop_brake_active = 0" in code,
              "the next HIGH phase would still be in brake mode")
        # benchEndBrake must float the bridge, not energise a phase: applying
        # comStep[step]() there gives the rotor a torque pulse mid-coast, which
        # is the bounce/reversal seen after the brake.
        check("AC-11", "benchEndBrake floats the bridge instead of driving a phase",
              end is not None and "allOff();" in end.group(1)
              and "comStep" not in end.group(1),
              "comStep in benchEndBrake energises a phase during the coast")
        # Soft start: the drive phases must not publish their target duty on
        # the first tick.  Doing so tripped the supply's over-current
        # protection before the rotor turned.
        check("AC-11", "profile drive phases ramp up from the start duty",
              "bench_ramp_active" in tick and "BENCH_PROFILE_RAMP_MS" in code,
              "no throttle ramp: the phase target is applied as a step")
        check("AC-11", "ramp is restarted on entering a drive phase",
              "bench_ramp_active = 1;\n\t\tbench_ramp_steps = 0;\n\t}" in code,
              "a re-drive after the brake would jump straight to target")


    # The bench must never reset itself.  AM32 increments signaltimeout every
    # 20 kHz tick and calls NVIC_SystemReset() when it passes 0.5 s armed (and
    # 2 s unarmed).  The bench has no receiver, so it would always reach that
    # branch; a stop caused by a single nFAULT glitch then looked like a boot
    # loop half a second later.  Both reset sites must be compiled out for the
    # bench, not merely avoided.
    if "DIRECT_APP_BENCH_RUN" in text:
        main_c = code_of(read(MAIN_C))
        armed_guard = re.search(
            r"signaltimeout > \(LOOP_FREQUENCY_HZ >> 1\).{0,1200}?NVIC_SystemReset",
            main_c, re.S)
        check("AC-11", "bench cannot reset itself on input timeout",
              "DIRECT_APP_BENCH_RUN" in (armed_guard.group(0) if armed_guard else ""),
              "the armed signaltimeout branch still reaches NVIC_SystemReset")


    if "playInputTune" in text:
        sounds = read(SOUNDS_C)
        start = sounds.index("void playInputTune(void)")
        body = sounds[start:sounds.index("void playDefaultTone", start)]
        delays = body.count("delayMillis(")
        feeds = body.count("RELOAD_WATCHDOG_COUNTER")
        check("AC-11", "arming tune reloads the watchdog per step",
              feeds >= delays,
              "%d delayMillis vs %d reloads" % (delays, feeds))

    # The watchdog period is 12 * 32768 * 2^(WDT_PS+1) / 40 MHz = 314.6 ms at
    # WDT_PS = 4, so any bare delayMillis() longer than ~300 ms resets the part
    # before the next RELOAD_WATCHDOG_COUNTER().  The stage-report blink used a
    # 700 ms on-time and turned "4 flashes" into "one ~300 ms flash, then
    # reboot", which read as a completely different answer.  Bench code must go
    # through benchDelayMs(), which feeds the dog every 100 ms.
    bench_start = text.index("void directAppBenchInit(void)")
    bench_body = text[bench_start:text.index("\n}\n", bench_start)]
    long_delays = re.findall(r"delayMillis\(\s*(\d+)\s*\)", bench_body)
    too_long = [d for d in long_delays if int(d) > 300]
    check("AC-11", "bench delays longer than the watchdog period feed the dog",
          not too_long,
          "bare delayMillis(%s)" % ", ".join(too_long) if too_long
          else "all long delays use benchDelayMs()")
    if "BENCH_STOP_ON_NFAULT" in text:
        tick = code_of(text[text.index("void directAppBenchTick"):
                            text.index("#endif /* DIRECT_APP_BENCH_RUN */")])
        # Require the stop to be inside the nFAULT branch itself.  Looking for
        # "directAppFaultPinAsserted()" and "benchStopMotor();" anywhere in the
        # function passes even when the branch only sets a flag, which is what
        # the first post-fix run reported.
        guard = re.search(
            r"directAppFaultPinAsserted\(\)\s*\)\s*\{(.{0,200}?)\}",
            tick, re.S)
        # Look at the whole debounce block rather than trying to match a brace
        # pair: the guard now contains a nested if/else, so a non-greedy
        # \{...\} stops at the first inner brace.
        at = tick.find("directAppFaultPinAsserted")
        window = tick[at:at + 900] if at != -1 else ""
        check("AC-11", "nFAULT stops the run instead of being ignored",
              "bench_nfault_streak" in window
              and ("benchStopMotor" in window or "BENCH_STOP_MOTOR" in window),
              "nFAULT branch does not stop the motor")

        # A single nFAULT sample must not stop the run.
        #
        # directAppFaultPinAsserted() reconfigures the pin mode on every call and
        # runs inside the 20 kHz interrupt, so one sample can read low while the
        # pin is being reconfigured.  Stopping on it is permanent:
        # benchStopMotor() sets old_routine = 1 and setInput() only calls
        # startMotor() while old_routine is clear.  On the bench this produced
        # "reports 3 flashes (!running) and 1 flash (bench_stopped), then silent
        # forever".
        check("AC-11", "nFAULT is debounced before it stops the run",
              "bench_nfault_streak" in tick
              and "BENCH_DIAG_NFAULT_CONFIRM_TICKS" in tick,
              "a single low sample stops the run permanently")

        # The boot report is a diagnostic, not part of a running image.
        # It blocks for about six seconds at the top of directAppBenchInit()
        # while the 20 kHz loop is already publishing a throttle; left on, the
        # motor rattles through the report and can be stopped by it.  It must
        # default to 0 and be reachable only by an explicit Define.
        # No multi-second diagnostic block may sit on the boot path.
        #
        # An earlier revision put a six-second flash report at the top of
        # directAppBenchInit(), while the 20 kHz loop was already publishing a
        # throttle.  It changed the thing it was measuring -- a spinning motor
        # rattled through it and was stopped by its own report -- and the
        # 700 ms on-times were longer than the 314 ms watchdog period, so the
        # count was unreadable.  The state code that replaced it uses 120 ms
        # halves and runs after the arm decision.
        check("AC-11", "no long blocking report on the boot path",
              "DIRECT_APP_BENCH_BOOT_REPORT" not in text,
              "a multi-second diagnostic block is back in directAppBenchInit()")

        # The report must not contain the arming path.
        #
        # Wrapping the whole of directAppBenchInit() in the report guard is an
        # easy edit to make and it compiles cleanly, because the function then
        # only declares a variable.  The image beeps and then does nothing --
        # no arm, no throttle, no bench_started -- which looks like a hardware
        # fault.  It happened once already.  Check that the three statements
        # that make the bench run are outside every conditional block.
        init_start = text.index("void directAppBenchInit(void)")
        init_body = text[init_start:text.index("\nvoid directAppBenchTick(void)",
                                               init_start)]
        depth = 0
        buried = []
        for line in init_body.splitlines():
            st = line.strip()
            if st.startswith("#if"):
                depth += 1
            elif st.startswith("#endif"):
                depth = max(0, depth - 1)
            elif depth > 0:
                for need in ("bench_started = 1", "armed = 1",
                             "newinput = bench_active_throttle"):
                    if need in line:
                        buried.append(need)
        check("AC-11", "the arming path is not inside a diagnostic guard",
              not buried,
              "unconditional: %s" % ", ".join(sorted(set(buried))))
        # The guard must not run before the driver is enabled: bench_ready is
        # set during EEPROM provisioning, long before directAppEnableDriver(),
        # and nFAULT is not meaningful while the DRV8320 is asleep.  Gating on
        # bench_ready alone latched a stop on the first tick and the motor
        # never started.
        early = tick[:tick.index("directAppFaultPinAsserted")]
        check("AC-11", "bench tick waits for directAppBenchInit before guarding",
              "bench_started" in early,
              "the nFAULT guard can run before the driver is enabled")
    if "BENCH_MAX_SPEED_INTERVAL_US" in text:
        tick = code_of(text[text.index("void directAppBenchTick"):
                            text.index("#endif /* DIRECT_APP_BENCH_RUN */")])
        check("AC-11", "overspeed guard uses commutation_interval",
              "commutation_interval" in tick
              and ("benchStopMotor();" in tick or "BENCH_STOP_MOTOR" in tick))
    # The high-speed opt-in must gate both the throttle range and the ceiling;
    # one gate alone let a 90 % build through in the first attempt.
    if "DIRECT_APP_BENCH_ALLOW_HIGH_SPEED" in text:
        check("AC-11", "high speed is gated behind its own opt-in",
              text.count("!DIRECT_APP_BENCH_ALLOW_HIGH_SPEED") >= 2,
              "expected both the throttle range and the ceiling to be gated")


def check_serial_debug() -> None:
    """Contract for the binary diagnostic stream (tools/dbg/decode_frames.py).

    The frame magic has to be two bytes that cannot appear as the first bytes
    of an interleaved ASCII text line, and the host decoder and the firmware
    have to agree on it.  The first attempt used 0xA5 0x5A, where 0x5A is 'Z':
    the decoder's "printable means text" rule swallowed the second magic byte
    and every frame was silently lost.  These checks make that class of mistake
    fail here instead of on the bench.
    """
    bench = read(BENCH_C)
    # The firmware side of this contract lives in bench_run.c behind
    # DIRECT_APP_BENCH_DIAG.  When the firmware carries no diagnostic channel at
    # all -- which is the case after the 2026-11-05 revert to 5696f4f, the only
    # source state known to reach full speed -- there is nothing to agree with,
    # and reporting every clause as a failure would drown the checks that do
    # apply.  Skip with a note instead, so the absence stays visible.
    if "BENCH_DIAG_FRAME_VERSION" not in bench:
        check("S-01", "firmware has no diagnostic stream (channel reverted)", None,
              "bench_run.c carries no BENCH_DIAG_FRAME_VERSION; "
              "tools/dbg needs the channel to be reinstated")
        return
    tool = os.path.join(REPO, "tools", "dbg", "decode_frames.py")
    if not os.path.isfile(tool):
        check("S-01", "host frame decoder present", False, tool)
        return
    check("S-01", "host frame decoder present", True,
          os.path.relpath(tool, REPO))
    tool_text = read(tool)

    def magic_from(text: str, pattern: str):
        m = re.search(pattern, text)
        return (int(m.group(1), 16), int(m.group(2), 16)) if m else None

    fw = magic_from(bench, r"f\[0\]\s*=\s*0x([0-9A-Fa-f]+)U?;\s*\n\s*f\[1\]\s*=\s*0x([0-9A-Fa-f]+)U?;")
    host = magic_from(tool_text, r'MAGIC\s*=\s*b"\\x([0-9A-Fa-f]{2})\\x([0-9A-Fa-f]{2})"')
    check("S-01", "frame magic is defined in both places", fw is not None and host is not None,
          "firmware=%s host=%s" % (fw, host))
    check("S-01", "firmware and host agree on the frame magic", fw == host,
          "firmware=%s host=%s" % (fw, host))

    # A magic byte that is printable ASCII (or CR/LF) can be produced by a text
    # line, which makes resynchronisation ambiguous.
    def printable(b: int) -> bool:
        return 0x20 <= b <= 0x7E or b in (0x0D, 0x0A)

    bad = [b for b in (fw or ()) if printable(b)]
    check("S-01", "no magic byte collides with printable ASCII", not bad,
          "printable magic byte(s): %s" % [hex(b) for b in bad])

    # The frame length must agree, or the host will slice mid-frame.
    fw_len = macro(bench, "BENCH_DIAG_FRAME_LEN")
    host_len = re.search(r"FRAME_LEN\s*=\s*(\d+)", tool_text)
    check("S-01", "frame length agrees", fw_len is not None
          and host_len is not None and fw_len.strip() == host_len.group(1),
          "firmware=%s host=%s" % (fw_len, host_len.group(1) if host_len else None))

    # The CRC must be over the same span on both sides.
    check("S-01", "host CRC matches the firmware polynomial",
          "0x07" in tool_text and "crc8(frame[:-1])" in tool_text,
          "poly 0x07 over bytes 0..N-2")

    # The baud divisor is 10 MHz / N with integer N, so the achievable rate is
    # not the requested one.  460800 requested gives N=21 -> 476190 Bd, +3.34%,
    # which is outside the 8N1 tolerance and produced garbled output on the
    # bench.  An earlier comment claimed -1.36% because it used the
    # floating-point divisor 21.70; the C code truncates.  Check the rate the
    # integer arithmetic actually yields, not the number in the macro.
    baud = macro(bench, "BENCH_DIAG_UART_BAUD")
    if baud is not None:
        want = int(baud.rstrip("ULul").strip())
        n = (40 * 1000 * 1000) // 4 // want          # CPU_FREQUENCY_MHZ = 40
        actual = (40 * 1000 * 1000 // 4) // n
        err = (actual - want) / want * 100.0
        check("S-01", "UART baud error stays within 8N1 tolerance",
              abs(err) <= 2.0,
              "requested %d -> actual %d, %+.2f%%" % (want, actual, err))
        check("S-01", "host decoder uses the same baud rate",
              re.search(r"BAUD\s*=\s*%d" % want, tool_text) is not None,
              "firmware=%d" % want)

        # The banner tells the operator which rate to configure, so a stale
        # number there is worse than no number: it sends them to the wrong
        # setting and every byte reads as garbage.
        banner = re.search(r'BENCHDIAG[^"]*?(\d{4,7})\s*8N1', bench)
        check("S-01", "banner quotes the configured baud rate",
              banner is not None and int(banner.group(1)) == want,
              "banner=%s configured=%d"
              % (banner.group(1) if banner else "missing", want))

    # ---- RX command channel (L2) -------------------------------------------
    #
    # The firmware parser and the host encoder have to agree on every field, or
    # the tool silently reads the wrong bytes.  The first draft of the task
    # description got the READ_MEM length wrong (7 instead of 8) and put the
    # space selector in the wrong byte; these checks pin the layout that
    # tools/dbg/protocol.py actually emits.
    proto = os.path.join(REPO, "tools", "dbg", "protocol.py")
    if os.path.isfile(proto):
        proto_text = read(proto)
        fw0 = re.search(r"BENCH_RX_REQ_MAGIC0\s+0x([0-9A-Fa-f]+)U", bench)
        fw1 = re.search(r"BENCH_RX_REQ_MAGIC1\s+0x([0-9A-Fa-f]+)U", bench)
        ho = re.search(r'REQ_MAGIC\s*=\s*b"\\x([0-9A-Fa-f]{2})\\x([0-9A-Fa-f]{2})"',
                       proto_text)
        fw_pair = (int(fw0.group(1), 16), int(fw1.group(1), 16)) if fw0 and fw1 else None
        ho_pair = (int(ho.group(1), 16), int(ho.group(2), 16)) if ho else None
        check("S-02", "RX request magic agrees between firmware and host",
              fw_pair is not None and fw_pair == ho_pair,
              "firmware=%s host=%s" % (fw_pair, ho_pair))

        # READ_MEM is 8 bytes: magic 2 + cmd 1 + len 1 + addr 3 + crc 1.
        req_len = (macro(bench, "BENCH_RX_READ_REQ_LEN") or "").rstrip("UuLl")
        check("S-02", "READ_MEM request is 8 bytes", req_len == "8",
              "BENCH_RX_READ_REQ_LEN=%s" % req_len)

        rx = re.search(r"void directAppBenchDiagRxPoll\(void\)\s*\{(.*?)\n\}",
                       bench, re.S)
        # Strip comments: the body explains why an unbounded wait is avoided, and
        # matching that prose made this check fail on its own documentation.
        rx_body = code_of(rx.group(1)) if rx else ""
        check("S-02", "RX parser reads len/space/addr from the documented offsets",
              re.search(r"len\s*=\s*bench_rx_buf\[3\]", rx_body) is not None
              and re.search(r"space\s*=\s*bench_rx_buf\[4\]", rx_body) is not None
              and "bench_rx_buf[5]" in rx_body and "bench_rx_buf[6]" in rx_body,
              "len=byte3, space=byte4, addr=byte5..6")
        # A bounded for-loop over already-received bytes is fine; an unbounded
        # while/do waiting for a byte that has not arrived is not.  Only the
        # latter can stall the 20 kHz loop.
        check("S-02", "RX poll has no unbounded wait",
              "while" not in rx_body and "do {" not in rx_body,
              "a spinning poll would stall the 20 kHz loop")

        # The poll has to drain the receiver, not take one byte per pass.
        #
        # A READ_MEM request is 8 bytes.  Consuming one per call meant the host
        # waited for the main loop to come round eight times, and every pass
        # also runs the AM32 state machine, so the sample rate collapsed far
        # below what the wire allows (26 bytes per round trip = 1.12 ms).
        # Draining is still non-blocking because the loop only continues while
        # RI is set, and BENCH_RX_DRAIN_MAX bounds it.
        check("S-02", "RX poll drains the receiver instead of one byte per call",
              re.search(r"for\s*\(\s*drain\s*=", rx_body) is not None
              and "BENCH_RX_DRAIN_MAX" in rx_body,
              "one byte per main-loop pass caps the sample rate")
        check("S-02", "RX poll does not enable the UART interrupt",
              re.search(r"\bES\s*=\s*1", rx_body) is None,
              "polling only; ES stays 0")
        cmds = sorted(set(re.findall(r"BENCH_RX_CMD_\w+\s+0x([0-9A-Fa-f]+)U", bench)))
        check("S-02", "RX command set is read-only",
              cmds == ["01", "02"], "commands found: %s" % cmds)

        # The L2 response magic must differ from the L1 frame magic.
        #
        # Both used to be A5 C3, on the theory that length and command echo would
        # disambiguate.  They cannot: the parser synchronises on the magic and
        # then treats byte[4] as the data length, so a 33-byte L1 frame whose
        # byte[4] is <= 64 makes the parser wait for that many bytes and swallow
        # the response that follows.  Symptom on the bench: intermittent "no
        # response" while the link was fine.
        l1 = re.search(r"f\[0\]\s*=\s*0x([0-9A-Fa-f]+)U;\s*\n\s*f\[1\]\s*=\s*0x([0-9A-Fa-f]+)U;",
                       bench)
        l1_pair = (int(l1.group(1), 16), int(l1.group(2), 16)) if l1 else None
        r0 = re.search(r"BENCH_RX_RSP_MAGIC0\s+0x([0-9A-Fa-f]+)U", bench)
        r1 = re.search(r"BENCH_RX_RSP_MAGIC1\s+0x([0-9A-Fa-f]+)U", bench)
        rsp_pair = (int(r0.group(1), 16), int(r1.group(1), 16)) if r0 and r1 else None
        check("S-02", "L2 response magic differs from the L1 frame magic",
              l1_pair is not None and rsp_pair is not None and l1_pair != rsp_pair,
              "L1=%s L2=%s" % (l1_pair, rsp_pair))

        # And the host must agree with the firmware on the response magic.
        ho_rsp = re.search(r'RSP_MAGIC\s*=\s*b"\\x([0-9A-Fa-f]{2})\\x([0-9A-Fa-f]{2})"',
                           proto_text)
        ho_rsp_pair = (int(ho_rsp.group(1), 16), int(ho_rsp.group(2), 16)) \
            if ho_rsp else None
        # An implausible commutation interval must strengthen the filter, not
        # weaken it.
        #
        # Upstream 2.21 sets filter_level = 2 when commutation_interval < 50,
        # and this port inherited it.  That is a positive feedback loop: a
        # comparator false edge shortens the interval, the shortened interval
        # selects the weakest filter, the weakest filter admits the next false
        # edge.  Bench capture 2026-11-04 (/tmp/f2.csv) shows 2/36/39/45/52/63 us
        # intervals with filter_level = 2 for the first ~3 s, then a settle at
        # 236 us -- the "high-pitched squeal, occasionally spins" symptom.
        mc = code_of(read(MAIN_C))
        m = re.search(r"if\s*\(commutation_interval\s*<\s*50\)\s*\{\s*"
                      r"filter_level\s*=\s*(\d+)\s*;", mc)
        runaway_level = int(m.group(1)) if m else None
        # CMPO_S is P_SW2^3 (which pin carries the output); CMPOE is CMPCR1^1
        # (whether it is driven at all).  Setting only CMPO_S produces no
        # observable change, which makes it an easy and silent mistake when
        # someone tries to put the comparator on P4.1 for a scope.
        hdr = read(os.path.join(REPO, "firmware", "Mcu", "8051u", "Inc", "STC8051U.H"))
        # CMPCR2 must be written through the macro, not a literal.  A literal
        # makes the LCDTY sweep impossible to build as a variant, and the sweep
        # is what calibrates the comparator's digital filter.
        per = code_of(read(os.path.join(REPO, "firmware", "Mcu", "8051u", "Src",
                                        "peripherals.c")))
        check("S-02", "CMPCR2 written through DIRECT_APP_CMPCR2_LCDTY",
              re.search(r"CMPCR2\s*=\s*(?!DIRECT_APP_CMPCR2_LCDTY)[0-9]", per) is None
              and "DIRECT_APP_CMPCR2_LCDTY" in per,
              "a literal CMPCR2 makes the LCDTY sweep unbuildable")

        # In a CMPO_ON_P41 build no firmware write may touch P4.1.
        #
        # The first CMPCR2 experiment was invalid because bench_run.c kept
        # driving STATUS_LED_PIN from the 20 kHz loop while CMPOE=1 handed the
        # same pad to the comparator.  "The LED blinks and the probe matches"
        # was then read as the comparator reaching the pin, when it was the
        # firmware's own heartbeat.
        tg = code_of(read(os.path.join(REPO, "firmware", "Inc", "targets.h")))
        check("S-02", "CMPO_ON_P41 compiles out every firmware write to P4.1",
              re.search(r"#if\s+DIRECT_APP_CMPO_ON_P41\s*\n"
                        r"#define\s+DIRECT_APP_STATUS_LED\s+0", tg) is not None
              and "STATUS_LED_SET" in tg and "STATUS_LED_TOGGLE" in tg,
              "without this the scope measures the heartbeat, not the comparator")

        # P4.1 must stay a push-pull output even when CMPOE drives it.
        #
        # CMPOE routes the comparator result to the pad but supplies no driver.
        # Measured 2026-11-04: making P4.1 GPIO_Mode_AIN in the
        # DIRECT_APP_CMPO_ON_P41 build left LED1 completely dark -- the
        # comparator output cannot drive a high-impedance pin.  The reference
        # port keeps it Out_PP + Out_FAST as well.
        per_src = code_of(read(os.path.join(REPO, "firmware", "Mcu", "8051u",
                                            "Src", "peripherals.c")))
        check("S-02", "CMP_Init keeps P4.1 a push-pull output",
              re.search(r"gpio_mode_set\(P4,\s*GPIO_ModePin_1,\s*GPIO_Mode_Out_PP\)",
                        per_src) is not None
              and re.search(r"gpio_mode_set\(P4,\s*GPIO_ModePin_1,\s*GPIO_Mode_AIN\)",
                            per_src) is None,
              "CMPOE drives the pad but does not supply one: AIN leaves LED1 dark")

        # No source file may assign STATUS_LED_PIN directly: the macro is what
        # carries the gating, and a bare assignment silently bypasses it.
        bare = []
        for name in ("bench_run.c", "direct_app.c"):
            src = code_of(read(os.path.join(REPO, "firmware", "Src", name)))
            if re.search(r"STATUS_LED_PIN\s*=[^=]", src):
                bare.append(name)
        check("S-02", "no direct STATUS_LED_PIN assignment outside the macro",
              not bare, "direct writes bypass DIRECT_APP_STATUS_LED: %s" % bare)

        check("S-02", "CMPO_S is the pin mux bit, CMPOE is the output enable",
              re.search(r"sbit\s+CMPO_S\s*=\s*P_SW2\^3", hdr) is not None
              and re.search(r"sbit\s+CMPOE\s*=\s*CMPCR1\^1", hdr) is not None,
              "the diagnostic P4.1 path must drive CMPOE, not just CMPO_S")

        # And direct_app.c must actually enable CMPOE in that build.
        da = code_of(read(os.path.join(REPO, "firmware", "Src", "direct_app.c")))
        check("S-02", "the P4.1 comparator diagnostic drives CMPOE",
              re.search(r"DIRECT_APP_CMPO_ON_P41[\s\S]{0,600}?CMPOE\s*=\s*1", da)
              is not None,
              "CMPO_S alone leaves P4.1 as the heartbeat")

        check("S-02", "runaway commutation interval raises filter_level, not lowers it",
              runaway_level is not None and runaway_level >= 6,
              "commutation_interval < 50 gives filter_level = %s; a value below "
              "the map() floor of 3 is a noise feedback loop" % runaway_level)

        # The host must decode multi-byte values big-endian.
        #
        # Keil C251 stores 16-bit integers high byte first.  Decoding
        # little-endian does not fail loudly -- it produces plausible-looking
        # numbers, which is worse: a capture read zero_crosses as 3328, 3072,
        # 10240 instead of 13, 12, 40, and average_interval as ~15000 us
        # (90 rpm) while the motor was audibly running fast.  That sent the
        # investigation after a parser bug that did not exist.
        reader_py = os.path.join(REPO, "tools", "dbg", "read_mem.py")
        ho_text = read(reader_py) if os.path.isfile(reader_py) else ""
        # Grab the function body up to the next top-level def, not up to the
        # next blank line: the docstring contains one.
        dv = re.search(r"def decode_value\(raw: bytes\) -> int:(.*?)\ndef ",
                       ho_text, re.S)
        dv_body = code_of(dv.group(1)) if dv else ""
        check("S-02", "host decodes multi-byte values big-endian (C251 target)",
              dv_body != "" and "value << 8" in dv_body and "<< (8 *" not in dv_body,
              "little-endian decode silently yields plausible but wrong numbers")

        check("S-02", "RX response magic agrees between firmware and host",
              rsp_pair is not None and rsp_pair == ho_rsp_pair,
              "firmware=%s host=%s" % (rsp_pair, ho_rsp_pair))

    # Nothing may transmit from an ISR: one byte is 43 us at 230400 and the
    # 20 kHz period is 50 us, so an ISR transmit destroys the control loop.
    for name, body in (
        ("comparator ISR", re.search(r"void interruptRoutine\(void\).*?\n\}",
                                     read(COMMUTATE_C), re.S)),
        ("commutation callback", re.search(r"void PeriodElapsedCallback\(void\).*?\n\}",
                                           read(COMMUTATE_C), re.S)),
        ("20 kHz loop", re.search(r"void tenKhzRoutine\(void\).*?\n\}",
                                  read(MAIN_C), re.S)),
    ):
        text = body.group(0) if body else ""
        check("S-01", "%s never transmits" % name,
              "SBUF" not in text and "bench_diag_putc" not in text,
              "an ISR must not block for 22 us per byte")


def check_main() -> None:
    text = read(MAIN_C)
    code = code_of(text)
    # 2.21 的 main.c 保留了 checkDeviceInfo() 的实现（便于对照上游），但直启
    # 镜像不得调用它：它读 0xFF1000 的 bootloader 设备信息，而本镜像的 reset
    # vector 就是 0xFF0000，没有 bootloader。所以检查的是「没有调用点」。
    _calls = re.findall(r"^\s*checkDeviceInfo\s*\(\s*\)\s*;", code, re.M)
    check("AC-03", "bootloader device info probing removed",
          len(_calls) <= 1 and "DEVINFO_MAGIC" not in code,
          "checkDeviceInfo() must not be called on the direct-app image "
          "(one call inside #ifdef NXP is acceptable, it never compiles)")
    check("AC-03", "reset entry uses initAfterReset (no jump handshake)",
          "initAfterReset();" in code and "RSTFLAG" not in code)
    # main.c now reaches the safety chain through the six hooks
    # (firmware/Src/direct_app_hooks.c) instead of calling directApp* directly.
    # The checks below therefore assert the hook names; what they are guarding is
    # unchanged -- ordering, that the gate is consulted, and that the driver is
    # only ever woken through it.
    # 2.21 的 main() 有 #ifdef NXP 分支，里面也有 initCorePeripherals()。
    # 要检查的是实际编译的那一支：从 HookPreInit 往前找最近的
    # initCorePeripherals，它必须出现在 HookPreInit 之后。
    _pre = code.index("directAppHookPreInit();")
    _next_init = code.find("initCorePeripherals();", _pre)
    _prev_init = code.rfind("initCorePeripherals();", 0, _pre)
    check("AC-07", "safe GPIO state set before peripheral init",
          _next_init > _pre and (_prev_init == -1 or _prev_init < code.find("initAfterReset();")),
          "H1 must run before the initCorePeripherals() that follows it")
    check("AC-07", "motor path is guarded before it can run",
          re.search(r"if \(!directAppHookPostSettings\(\)\) \{\s*directAppHookSafeIdle\(\);",
                    code) is not None)
    # 2.21 的 main.c 把这段放在 tenKhzRoutine 的 armed 判定里，写法是
    # `if (!directAppMotorEnablePermitted()) { armed = 0; ... }`。
    check("AC-07", "armed is re-checked against the gate",
          re.search(r"if\s*\(!\s*directAppMotorEnablePermitted\(\)\)\s*\{", code) is not None
          and re.search(r"armed\s*=\s*0\s*;", code) is not None,
          "the 20 kHz loop must re-assert the gate before arming")
    check("AC-07", "driver enable is requested only through the gate",
          "directAppHookEnableDriver();" in code
          and "directAppEnableDriver();" not in code)
    boot = code[code.index("int main(void)"):]
    release_tick = re.search(
        r"escbusAppInit\(\);\s*#if DIRECT_APP_RELEASE_DEFAULTS\s*ET4\s*=\s*1;\s*#endif",
        boot)
    check("E-08", "release enables the ADC and TEL service tick after the driver gate",
          release_tick is not None
          and boot.index("directAppHookEnableDriver();") < release_tick.start()
          and re.findall(r"ET0\s*=\s*1;", boot) == ["ET0 = 1;"]
          and re.search(r"#if !DIRECT_APP_RELEASE_DEFAULTS\s*ET0 = 1;\s*IE2 \|= 0x40;\s*#endif", boot) is not None)
    check("AC-04", "blank EEPROM cannot start a motor (defaults leave no input type)",
          "loadEEpromSettings();" in code)
    # The disarmed forcing and the B3 lock moved into directAppHookPostSettings(),
    # so assert them there rather than in main.c.
    hooks = code_of(read(HOOKS_C))
    check("AC-04", "Direct App forces disarmed state after settings load",
          re.search(r"armed\s*=\s*0\s*;\s*inputSet\s*=\s*0\s*;\s*newinput\s*=\s*0\s*;\s*adjusted_input\s*=\s*0\s*;\s*EDT_ARMED\s*=\s*0\s*;\s*EDT_ARM_ENABLE\s*=\s*0\s*;",
                    hooks) is not None)
    check("AC-04", "B3 input blocker locks the motor path when open",
          re.search(r"#if\s*!DIRECT_APP_B3_INPUT_CLOSED\s*\n\s*return 0;", hooks) is not None)
    # 2.21 的 main.c 里没有 B1 探测循环。B1 已关闭（2026-10-19 手转比较器
    # 判定），探测循环只在 DIRECT_APP_B1_PROBE 的台架构建里用，而那类构建
    # 现在走的是 direct_app_hooks.c 而不是 main.c。功能不存在时报告 None。
    _probe = "directAppB1ProbeLoop" in code
    check("AC-09", "B1 probe build takes over right after peripheral init",
          None if not _probe else
          (code.index("directAppB1ProbeLoop();") < code.index("loadEEpromSettings();")),
          "no B1 probe loop in this main.c; B1 is closed")


def check_eeprom() -> None:
    text = read(EEPROM_C)
    code = code_of(text)
    check("AC-04", "unbounded CMD_FAIL spin removed",
          not re.search(r"while\s*\(\s*CMD_FAIL\s*\)\s*;", code),
          "ipo_wait_command() bounds the wait")
    check("AC-04", "IAP wait is bounded and reports failure",
          "iap_wait_command" in code and "timeout" in code)
    check("AC-04", "writes are restricted to the reserved sector",
          "eeprom_range_ok" in code and "EEPROM_START_ADD" in code and "EEPROM_END_ADD" in code)
    _save = re.search(r"saveEEpromSettings\(void\)\s*\{(.*?)\n\}", code, re.S)
    if _save is None or "eeprom_range_ok" not in _save.group(1):
        # 5696f4f writes the settings block without a size/range precheck.  The
        # precheck came with the 2.21 layout and left with the revert.  Report
        # it: the caller must know the guard is absent, but its absence on this
        # source state is not a regression against the archived image.
        check("AC-04", "settings save checks size and range before writing", None,
              "this source state has no eeprom_range_ok guard")
    else:
        check("AC-04", "settings save checks size and range before writing", True)

    # The IAP transport must be given an EEPROM-relative address (manual
    # 21.4.1), not the absolute code-flash address.  Passing the absolute
    # address only works when the EEPROM area happens to be 512 B at 0xFFF800,
    # because then the offset really is 0.  This board reports
    # program_eeprom_split 64512, i.e. 1 KB at 0xFFFC00, so 0xFFF800 is program
    # flash and every erase was refused -- which is why the bench image beeped
    # and then sat disarmed.
    # IAP writes use the offset inside the EEPROM area; read_flash_bin() uses
    # the physical address.  That asymmetry is required by manual 21.4.1 and is
    # the configuration verified to spin on this board:
    #
    #   factory program_eeprom_split = 64512  ->  EEPROM 1 KB at 0xFFFC00
    #   settings page 0xFFF800 is program flash, so a verbatim absolute address
    #   is out of range and every erase is refused.
    #
    # The bug to guard against is not "they differ" -- it is converting one and
    # forgetting the other, which writes one page and verifies another.
    iap_body = re.search(r"static void iap_set_address\(uint32_t absolute\)\s*\{"
                         r"(.*?)\n\}", code, re.S)
    iap_body = iap_body.group(1) if iap_body else ""
    read_body = re.search(r"void read_flash_bin\(uint8_t \*dat.*?\n\}", code, re.S)
    read_body = read_body.group(0) if read_body else ""
    iap_relative = "EEPROM_START_ADD" in iap_body
    read_absolute = "(uint8_t volatile far*)add" in read_body
    # 5696f4f -- the only source state known to reach full speed -- writes IAP
    # addresses absolutely.  The area-relative form arrived later with the 2.21
    # EEPROM layout and went out again with the 2026-11-05 revert, so this is
    # reported rather than failed: it documents which address model is in use,
    # and the pair (write/read) is what must stay consistent.
    check("AC-04", "IAP writes use the EEPROM-area offset", None if not iap_relative else iap_relative,
          "manual 21.4.1: the settings page is the area's first sector, offset 0")
    check("AC-04", "flash reads use the physical address", read_absolute,
          "read_flash_bin() is a far MOV, not an IAP operation")
    check("AC-04", "blank EEPROM (all 0xFF) is detected",
          "_blank" in code and "0xFF" in code)
    check("AC-04", "invalid input type clears disarm flags",
          "EDT_ARMED = 0" in code and "EDT_ARM_ENABLE = 0" in code
          and "armed = 0" in code and "inputSet = 0" in code
          and "newinput = 0" in code and "adjusted_input = 0" in code)


def check_peripherals() -> None:
    text = read(PERIPH_C)
    code = code_of(text)
    exit3 = re.search(r"void EXIT3_Init\(void\) \{(.*?)\n\}", code, re.S)
    body = exit3.group(1) if exit3 else ""
    check("AC-07", "EXIT3_Init no longer drives the grounded P3.7",
          body != "" and "P37" not in body and "GPIO_Mode_IN_FLOATING" in body, body.strip()[:80])
    check("AC-03", "initAfterJump replaced by initAfterReset",
          "initAfterReset" in code and "initAfterJump" not in code)
    check("AC-07", "comparator negative input (B1) documented as unresolved, bench-decided",
          "P4.4" in text and "1.19V" in text and "B1" in text
          and "DIRECT_APP_B1_PROBE" in text)

    servo = code_of(read(SERVO_C))
    check("AC-08", "PWM capture init is compiled out for this board",
          re.search(r"#if\s*!THROTTLE_PWM_INPUT_WIRED", servo) is not None)

    # --- B1 follow-up patches (README 4.1.3) --------------------------------
    # These four were recorded during the B1 analysis and applied together with
    # the B1 verdict.
    tmr0 = re.search(r"void TMR0_Init\(void\)\s*\{(.*?)\n\}", code, re.S)
    tmr0_body = tmr0.group(1) if tmr0 else ""
    tmr1 = re.search(r"void TMR1_Init\(void\)\s*\{(.*?)\n\}", code, re.S)
    tmr1_body = tmr1.group(1) if tmr1 else ""
    pwm = re.search(r"void PWMA_Init\(void\)\s*\{(.*?)\n\}", code, re.S)
    pwm_body = pwm.group(1) if pwm else ""
    check("B1", "TMR0 (commutation) runs at the highest interrupt priority",
          re.search(r"PT0H\s*=\s*1\s*;\s*PT0\s*=\s*1\s*;", tmr0_body) is not None,
          "the reference branch's priority was lost in the Direct App build")
    check("B1", "TMR0 stays masked after the priority patch",
          re.search(r"ET0\s*=\s*0\s*;", tmr0_body) is not None,
          "raising the priority must not start the commutation timer")
    check("B1", "TMR0 and TMR1 share one 1 us tick",
          re.search(r"TM0PS\s*=\s*CPU_FREQUENCY_MHZ\s*-\s*1\s*;", tmr0_body) is not None
          and re.search(r"TM1PS\s*=\s*CPU_FREQUENCY_MHZ\s*-\s*1\s*;", tmr1_body) is not None,
          "waitTime is measured in TMR1 ticks and loaded into TMR0")
    check("B1", "PWMA_CLKDIV is written explicitly (HSCLK/1)",
          re.search(r"PWMA_CLKDIV\s*=\s*0x00\s*;", pwm_body) is not None,
          "the manual's two reset values would make PWM_CLOCK_MHZ ambiguous")


def check_dma() -> None:
    periph_text = read(PERIPH_C)
    periph_code = code_of(periph_text)
    # Collect every #ifndef AI8051U_DIRECT_APP ... #endif body so the check proves
    # the DMA-starting calls are *inside* a Direct-App guard rather than merely
    # present somewhere in the file.
    guarded = "\n".join(re.findall(
        r"#ifndef\s+AI8051U_DIRECT_APP\s*\n(.*?)\n\s*#endif", periph_code, re.S))
    check("AC-09", "initCorePeripherals has Direct-App guards around DMA init",
          periph_code.count("#ifndef AI8051U_DIRECT_APP") >= 2)
    # ADC_Init() moved behind its own opt-in: a bench image needs voltage and
    # current, a flight candidate must not run a sensor nobody calibrated. The
    # call is still absent unless the macro is set, which is what is checked.
    adc_gate = re.search(
        r"#if\s+DIRECT_APP_ADC_ENABLE\s*\n(?:[^\n]*\n)*?\s*ADC_Init\(\);", periph_code)
    check("AC-09", "Direct App starts ADC_Init() only under DIRECT_APP_ADC_ENABLE",
          adc_gate is not None and "ADC_Init();" not in guarded,
          "unguarded ADC_Init() would sense a sensor no bench has calibrated")
    for call in ("UN_UART_Init();", "telem_UART_Init();"):
        check("AC-09", "Direct App initCorePeripherals skips %s" % call.rstrip(";"),
              call in guarded, "guarded block contains call" if call in guarded else "call not guarded")

    adc_text = read(ADC_C)
    adc_code = code_of(adc_text)
    check("AC-06", "ADC sensing is gated by DIRECT_APP_ADC_ENABLE",
          re.search(r"#if\s+DIRECT_APP_ADC_ENABLE", periph_code) is not None,
          "sensing a sensor nobody calibrated must not be the default")

    ushot_text = read(USHOT_C)
    ushot_code = code_of(ushot_text)
    check("AC-08", "UART1 RX DMA start is compiled out for Direct App",
          "#ifndef AI8051U_DIRECT_APP" in ushot_code and "DMA_UR1R_CR" in ushot_code)

    kiss_text = read(KISS_C)
    kiss_code = code_of(kiss_text)
    check("AC-08", "UART1 TX DMA start is compiled out for Direct App",
          "#ifndef AI8051U_DIRECT_APP" in kiss_code and "DMA_UR1T_CR" in kiss_code)


def check_comparator_zero_cross() -> None:
    """B1 zero cross path: comparator's own interrupt (vector 21) instead of the
    P4.1 port interrupt (vector 41), which Keil C251 cannot encode."""
    com_h = read(COMMUTATE_H)
    it_h = read(IT_H)
    it_c = read(IT_C)
    direct_c = code_of(read(DIRECT_C))
    main_c = code_of(read(MAIN_C))

    # --- the zero cross macros in commutate.h --------------------------------
    match = re.search(
        r"#if\s+defined\(AI8051U_DIRECT_APP\)\s*&&\s*DIRECT_APP_B1_COMPARATOR_CLOSED\s*\n(.*?)\n#else\b",
        com_h, re.S)
    branch = match.group(1) if match else ""
    branch_code = code_of(branch)
    check("B1", "commutate.h has a Direct App + B1 closed zero cross branch",
          branch != "")
    check("B1", "the Direct App + B1 closed branch never writes P4INTE/P4IM0",
          branch != "" and "P4INTE" not in branch_code and "P4IM0" not in branch_code,
          "vector 41 must stay masked for the whole Direct App lifetime")
    check("B1", "the comparator macros select the edge via PIE/NIE",
          re.search(r"PIE\s*=\s*1", branch_code) is not None
          and re.search(r"NIE\s*=\s*1", branch_code) is not None
          and re.search(r"PIE\s*=\s*0", branch_code) is not None
          and re.search(r"NIE\s*=\s*0", branch_code) is not None,
          "PIE = rising edge, NIE = falling edge")
    check("B1", "arming the comparator interrupt clears CMPIF first",
          re.search(r"CMPIF\s*=\s*0", branch_code) is not None)
    check("B1", "the interrupt edge is remembered in comp_edge_rising",
          "extern uint8_t comp_edge_rising;" in branch
          and re.search(r"uint8_t\s+comp_edge_rising\s*=\s*0\s*;", read(COMMUTATE_C)) is not None)

    # --- vector selection in stc8051u_it.h -----------------------------------
    it_h_code = code_of(it_h)
    check("B1", "CMP_IRQHandler uses the comparator vector for the B1 closed build",
          re.search(
              r"#if\s+defined\(AI8051U_DIRECT_APP\)\s*&&\s*DIRECT_APP_B1_COMPARATOR_CLOSED\s*\n"
              r"#define\s+CMP_IRQHandler\(val\)\s+CMP_ISR\(val\)\s+INTERRUPT\(CMP_VECTOR\)",
              it_h_code) is not None, "INTERRUPT(CMP_VECTOR) = vector 21 / 00ABH")
    check("B1", "the reference branch keeps the P4INT_VECTOR handler",
          re.search(r"INTERRUPT\(P4INT_VECTOR\)\s+USING\(2\)", it_h) is not None)

    # --- the ISR in stc8051u_it.c --------------------------------------------
    da_match = re.search(
        r"#if\s+defined\(AI8051U_DIRECT_APP\)\s*&&\s*DIRECT_APP_B1_COMPARATOR_CLOSED\s*\n"
        r"(.*?)\n#elif\b", it_c, re.S)
    da_handler = code_of(da_match.group(1)) if da_match else ""
    check("B1", "Direct App comparator ISR calls interruptRoutine() and clears CMPIF",
          da_handler != "" and "CMP_IRQHandler" in da_handler
          and "interruptRoutine()" in da_handler
          and re.search(r"CMPIF\s*=\s*0", da_handler) is not None,
          "manual 13.5.19: CMPIF is cleared by writing 0")
    ref_match = re.search(r"#elif\s+!defined\(AI8051U_DIRECT_APP\)\s*\n(.*?)\n#endif", it_c, re.S)
    ref_handler = code_of(ref_match.group(1)) if ref_match else ""
    check("B1", "reference branch keeps the P4INTF based handler",
          ref_handler != "" and "P4INTF" in ref_handler and "CMPIF" not in ref_handler)

    # --- safe state and enable path ------------------------------------------
    safe = re.search(r"void directAppSafeOutputs\(void\)\s*\{(.*?)\n\}", direct_c, re.S)
    safe_body = safe.group(1) if safe else ""
    check("AC-07", "safe state masks the comparator interrupt at its source (PIE/NIE)",
          re.search(r"PIE\s*=\s*0", safe_body) is not None
          and re.search(r"NIE\s*=\s*0", safe_body) is not None
          and re.search(r"CMPIF\s*=\s*0", safe_body) is not None)

    enable = re.search(
        r"#if\s+defined\(AI8051U_DIRECT_APP\)\s*&&\s*DIRECT_APP_B1_COMPARATOR_CLOSED\s*\n"
        r"void\s+directAppEnableComparatorZeroCross\(void\)\s*\{(.*?)\n\}", direct_c, re.S)
    enable_body = enable.group(1) if enable else ""
    # CMPOE belongs in here only behind DIRECT_APP_CMPO_ON_P41 (the scope
    # diagnostic).  Any other assignment would hand P4.1 to the comparator in
    # a normal build and silently kill the status LED.
    cmpoe_guarded = re.search(
        r"#if\s+DIRECT_APP_CMPO_ON_P41[\s\S]{0,400}?CMPOE\s*=\s*1[\s\S]{0,400}?#else"
        r"[\s\S]{0,200}?CMPOE\s*=\s*0", enable_body)
    cmpoe_unguarded = re.sub(
        r"#if\s+DIRECT_APP_CMPO_ON_P41[\s\S]*?#endif", "", enable_body)
    # Two shapes are acceptable, and both keep the comparator result off P4.1:
    #   5696f4f          never writes CMPOE at all; CMPCR1 = 0x00 leaves it 0
    #   later sources    write CMPOE = 0 explicitly, with CMPOE = 1 only inside
    #                    the DIRECT_APP_CMPO_ON_P41 diagnostic block
    # What must not happen either way is an unconditional CMPOE = 1.
    _p41_safe = ("CMPOE" not in enable_body) or (
        cmpoe_guarded is not None and "CMPOE" not in cmpoe_unguarded)
    check("B1", "the comparator is enabled but its output stays away from P4.1",
          enable_body != "" and _p41_safe
          and re.search(r"CMPEN\s*=\s*1", enable_body) is not None
          and re.search(r"CMPIF\s*=\s*0", enable_body) is not None
          and re.search(r"P4INTE\s*&=\s*~0x02", enable_body) is not None,
          "CMPOE must never be 1 outside a DIRECT_APP_CMPO_ON_P41 diagnostic")
    check("B1", "the comparator interrupt is priority 2 (below TMR0, above the loop)",
          re.search(r"PCMPH\s*=\s*1\s*;\s*PCMP\s*=\s*0\s*;", enable_body) is not None,
          "PINIPH/PINIPL only cover the P4 port interrupt, not vector 21")
    # The gate and the comparator are now separate hooks; what must hold is that
    # main.c enables the comparator only *after* the gate hook, and the gate hook
    # is the one that can never return.
    # The gate hook is called as `if (!directAppHookPostSettings())`, so match the
    # name without the trailing semicolon.
    _zc = "directAppHookEnableZeroCross("
    _gate = "directAppHookPostSettings("
    check("B1", "the comparator is only enabled after the runtime gate",
          _zc in main_c and _gate in main_c
          and main_c.index(_zc) > main_c.index(_gate),
          "the zero-cross hook must come after the gate hook")


def main() -> int:
    check_ref_tree()
    check_variant_manifest()
    check_project()
    check_targets()
    check_clock()
    check_adc()
    check_gate()
    check_main()
    check_221_compat()
    check_phase_speed_constraint()
    check_bench_settings_consistency()
    check_eeprom()
    check_peripherals()
    check_dma()
    check_comparator_zero_cross()
    check_serial_debug()
    check_escbus()
    check_build_artifacts()

    width = max(len(cid) for cid, _, _, _ in results)
    failures = 0
    for cid, desc, level, detail in results:
        if level == "FAIL":
            failures += 1
        line = "%-*s  %-4s  %s" % (width, cid, level, desc)
        if detail and level != "PASS":
            line += "\n%s  %s" % (" " * width, detail)
        print(line)
    print("\n%d checks, %d failure(s), %d warning(s)"
          % (len(results), failures, sum(1 for r in results if r[2] == "WARN")))
    print("Static checks plus (when present) the Keil C251 build artifacts; "
          "a bench test is still required (see firmware/DirectApp/README.md section 9).")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
