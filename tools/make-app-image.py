#!/usr/bin/env python3
# coding: utf-8
"""
make-app-image.py —— 生成 STC-ISP 直烧用的 APP 镜像（固件代码 + 出厂 EEPROM 参数）

背景
----
本工程放弃 bootloader，改用 STC-ISP 直接烧 APP。若直接烧 app/Objects/AM32_AI8051U.hex，
flash 里 0xF800 处的 EEPROM 参数区仍是空白（全 0xFF），而固件 loadEEpromSettings()
会把 0xFF 当成合法参数读进来。本工具负责把这块空白补上「出厂参数」。

地址换算（依据 app/Listings/AM32_AI8051U.map 的 CODE 空间 0xFF0000-0xFFFFFF）
    用户程序区基址   = 0xFF0000   → hex 偏移 0 基址
    APP 代码         = 0xFF1004 起（linker RESERVE(0xFF0003-0xFF1003) 让出了 4KB）
                      → hex 偏移 0x1004 起
    EEPROM 参数区    = EEPROM_START_ADD = 0xFFF800  (app/Inc/targets.h:191)
                      → hex 偏移 0xF800
    0x0003-0x1003     = 保留给 bootloader 的空洞，本工具原样保留、不填充

    checkDeviceInfo() 读的 devinfo 页在 APPLICATION_ADDRESS - 32 = 0xFF0FE0
    → hex 偏移 0x0FE1... 注意 0x0FE0 落在上面那个空洞里，本镜像该处是空白，
    magic 必然读不中 → main.c:1633 直接 return → eeprom_address 保持 0xFFF800。
    所以本工具生成的镜像不依赖 bootloader 的 devinfo 页。

烧录方式
--------
输出保持 **0 基址** hex。STC-ISP 把它当作用户程序区原样写入，落回 0xFF0000 起的
同一批地址上。**不要**改写成绝对地址（0xFF0000 基址），那会整体错位 0xFF0000。

用法：
    tools/make-app-image.py                    # 合并并写出 + 自验证
    tools/make-app-image.py --dump             # 顺便打印逐字段推导
    tools/make-app-image.py --eeprom-only      # 只把 192 字节镜像打成 hex dump
    tools/make-app-image.py --set 30=3         # 临时改一个字段（调试用）
"""

import sys
import os
import argparse

# =====================================================================
# 一、来自固件头文件的常量 —— 任何改动都必须先改固件，不能只改这里
# =====================================================================

# app/Inc/version.h:11-14
VERSION_MAJOR = 2
VERSION_MINOR = 21
EEPROM_VERSION = 4

# app/Inc/targets.h:189
CPU_FREQUENCY_MHZ = 40

# app/Inc/targets.h:205,208
#   TIM1_AUTORELOAD = (uint16_t)(CPU_FREQUENCY_MHZ * 1000UL * 1000UL / NOMINAL_PWM - 1)
# 头文件里刻意用了 UL 后缀：C251 的 int 是 16 位，不加 UL 会在 16 位里回绕成 0。
NOMINAL_PWM = 24000
TIM1_AUTORELOAD = (CPU_FREQUENCY_MHZ * 1000 * 1000 // NOMINAL_PWM) - 1  # = 1665

# app/Inc/targets.h:191
EEPROM_START_ADD = 0xFFF800
FLASH_USER_BASE = 0xFF0000
EEPROM_HEX_OFFSET = EEPROM_START_ADD - FLASH_USER_BASE   # = 0xF800

# app/Mcu/8051u/Inc/eeprom.h:104  uint8_t buffer[192]
EEPROM_SIZE = 192

# app/Mcu/8051u/Src/eeprom.c:15   #define page_size 512（STC8051U/AI8051U IAP 擦除粒度）
# 0xF800 起 1024 字节 = 2 个擦除页。save_flash_nolib() 只擦首地址所在那一页
# （eeprom.c:23 判 add % page_size == 0，0xFFF800 正好 512 对齐），
# 写完 192 字节后同页剩余 320 字节仍是 0xFF；第二页从头到尾都是 0xFF。
# 所以「补满 1024 字节、后面全 0xFF」就是擦页后该区域的真实状态。
EEPROM_PAGE_SIZE = 1024

# 芯片 64KB
FLASH_SIZE = 0x10000

# app/Inc/targets.h:91
ESC_NODE_ADDRESS = 1

# app/Mcu/8051u/Inc/eeprom.h:32  enum inputType
SERIAL_IN = 3

# 擦除态字节
ERASED = 0xFF

OK = "\033[1;32mOK\033[0m"
BAD = "\033[1;31mFAIL\033[0m"
WARN = "\033[1;33mWARN\033[0m"
INFO = "\033[1;36m----\033[0m"


# =====================================================================
# 二、出厂参数表
#
# 逐字段依据 app/Src/main.c 的 loadEEpromSettings()（600-816 行）。
# 第三列是「固件读到之后会怎么处理」，凡是会被改写的都在 dump 里标出来。
#
#   (偏移, 字段名, 值, 固件行为说明)
# =====================================================================
FACTORY = [
    (0,   "reserved_0",                            0,   "未使用"),
    (1,   "eeprom_version",                        EEPROM_VERSION,
          "EEPROM_VERSION。必须 >= 3，否则 main.c:604 走进 <3 的旧格式兼容分支，"
          "把 max_ramp/minimum_duty_cycle/absolute_voltage_cutoff/current_* 全部覆写"),
    (2,   "reserved_1",                            0,   "未使用"),
    (3,   "version.major",                         VERSION_MAJOR, "VERSION_MAJOR，仅供上位机显示"),
    (4,   "version.minor",                         VERSION_MINOR, "VERSION_MINOR，仅供上位机显示"),
    (5,   "max_ramp",                              160,
          "无范围校验，取值即生效。>= 10 → ramp_divider=0（main.c:781），"
          "且 160/10 = 16 恰好不小于编译期初值 RAMP_SPEED_STARTUP/LOW_RPM/HIGH_RPM"
          "（2/6/16，targets.h:147-154），三个 if 全不成立 → "
          "本字段对最终 ramp 速率毫无影响，等于没写。取 160 是安全的"),
    (6,   "minimum_duty_cycle",                    1,
          "main.c:641 判 0 < x < 51 → minimum_duty_cycle = x*10 = 10。"
          "占空比标度是 0..2000（main.c:1407 duty_cycle*tim1_arr/2000），"
          "所以 10/2000 = 0.5% 最小占空"),
    (7,   "disable_stick_calibration",             0,   "本移植走纯串口，无摇杆标定流程，不读"),
    (8,   "absolute_voltage_cutoff",               0,
          "阈值 = 值*50 mV（main.c:2019）。而且只在 low_voltage_cut_off==2 时才被读，"
          "偏移 36 填 0，所以这条根本走不到。台架用电源供电更不能填默认的 10(5.0V)"),
    (9,   "current_P",                             100, "main.c:738 currentPid.Kp = x*2 = 200"),
    (10,  "current_I",                             0,   "main.c:739 currentPid.Ki = 0"),
    (11,  "current_D",                             100, "main.c:740 currentPid.Kd = x*2 = 200"),
    (12,  "active_brake_power",                    0,
          "main.c:1437/2217 主动刹车占空比系数。0 = 不主动刹车"),
    (13,  "brake_on_zero_throttle",                0,
          "main.c:618 > 9 会被改写成 0（v4 之前这里放的是固件名字符）。填 0 稳定"),
    (14,  "reserved_eeprom_3[0]",                  0,   "未使用"),
    (15,  "reserved_eeprom_3[1]",                  0,   "未使用"),
    (16,  "reserved_eeprom_3[2]",                  0,   "未使用"),
    (17,  "dir_reversed",                          0,   "0 = 正常相序"),
    (18,  "bi_direction",                          0,
          "0 → polling_mode_changeover = POLLING_MODE_THRESHOLD（不折半）"),
    (19,  "use_sine_start",                        0,   "0 = 方波启动，1 才是正弦启动"),
    (20,  "comp_pwm",                              0,   "main.c:815 temp_comp_pwm = 0"),
    (21,  "variable_pwm",                          0,   "0"),
    (22,  "stuck_rotor_protection",                0,
          "main.c:1024 只有为 1 才在 BEMF 超时时动作。台架关掉"),
    (23,  "advance_level",                         10,
          "main.c:622 判 >42 或 (3<x<10) 才会回退 temp_advance=16；"
          "main.c:625 判 <4 会走旧格式换算；main.c:629 判 9<x<43 才减 10。"
          "10 正好落在最后一档 → temp_advance = 0（不自动提前换相）"),
    (24,  "pwm_frequency",                         24,
          "main.c:633 判 7 < x < 145 才用 divider 公式，否则回退 TIM1_AUTORELOAD。"
          "24 → divider = 24*100/6 = 400 → ARR = 1665*400/400 = 1665 → 40MHz/1666 = 24.0kHz"),
    (25,  "startup_power",                         50,
          "main.c:646 判 49 < x < 151 → min_startup_duty = minimum_duty_cycle + 50 = 60"),
    (26,  "motor_kv",                              40,
          "main.c:653 motor_kv = x*40 + 20 = 1620（未定义 THREE_CELL_MAX/ONE_TWO_CELL_MAX，不折算）"),
    (27,  "motor_poles",                           14,
          "main.c:799 rpm_level_div = 32/14 = 2；五寸六旋翼。"
          "这里若填 0 会硬件除零，填 255 会让 rpm_level_div=0 → low/high_rpm_level 全 0"),
    (28,  "brake_on_stop",                         0,   "0 = 停转后不刹车"),
    (29,  "stall_protection",                      0,   "main.c:1206 用 30 >> x，填 0 得 30。台架关掉堵转保护"),
    (30,  "beep_volume",                           5,
          "main.c:665 > 11 会被强制成 5。填 5 是稳定值"),
    (31,  "telemetry_on_interval",                 0,   "0 = 不周期上报"),
    # ⚠ 下面四个字段在 eeprom.h:72-75 里都是 uint8_t（最大 255），存不下 1000/2000/1500。
    #   需求描述里写的 1000/2000/1500 是「换算之后的舵机脉宽（µs）」，不是寄存器原值。
    #   这里按需求反解回原值：1000=(x*2)+750 → x=125；2000=(x*2)+1750 → x=125；
    #   1500=x+1374 → x=126。三个值都落在 uint8_t 内。
    #   （若改成上游出厂的 1100/1900/1500，对应原值应是 175/75/126。）
    (32,  "servo.low_threshold",                   125,
          "main.c:671 x*2+750 = 1000 µs。⚠ 本板无 PPM 输入（input_type=SERIAL_IN，"
          "servoPwm 恒 0），这一组字段实际无人读，存合法值即可"),
    (33,  "servo.high_threshold",                  125,
          "main.c:672 x*2+1750 = 2000 µs。同上"),
    (34,  "servo.neutral",                         126, "main.c:673 x+1374 = 1500 µs。同上"),
    (35,  "servo.dead_band",                       50,   "main.c:674 直接赋值。同上"),
    (36,  "low_voltage_cut_off",                   0,
          "0 = 不做低压切断（1=按电芯数，2=按绝对电压）。台架用电源供电必须关掉，"
          "填 1/2 会一上电就报欠压"),
    (37,  "low_cell_volt_cutoff",                  0,   "main.c:676 x+250 = 2.5V/电芯"),
    (38,  "rc_car_reverse",                        0,   "0 = 非车用模式"),
    (39,  "use_hall_sensors",                      0,
          "网表无 Hall 输入；且没定义 HAS_HALL_SENSORS，main.c:680 本来就强制写成 0"),
    (40,  "sine_mode_changeover_thottle_level",    10,
          "main.c:683 判 5 <= x <= 25，否则改成 5。10 合法"),
    (41,  "drag_brake_strength",                   100,
          "★ 会被改写：main.c:686 判 ==0 或 >10 → 改写成 10。存 100 不会保留 100，"
          "固件读回来一定是 10（= 满拖力）。存 0 也会被改。"),
    (42,  "driving_brake_strength",                100,
          "★ 会被改写：main.c:690 判 ==0 或 >9 → 改写成 10。"
          "随后 main.c:694 判 <10 才补死区补偿，改成 10 恰好不满足 → dead_time_override "
          "保持默认 DEAD_TIME(35)。若改成 9，补偿会变成 35+150-90=95，"
          "minimum_duty_cycle / min_startup_duty 都会被顶高一大截。"),
    (43,  "limits.temperature",                    255,
          "main.c:730 判 <70 或 >140 → 改写成 255。所以 255 是「主动关闭限温」的哨兵值，"
          "写进去不会被改。台架调试需要。⚠ AI8051U 本板没有 NTC 通道，限温其实无从采样"),
    (44,  "limits.current",                        0,
          "main.c:734 判 0 < x <= 100 才使能限流。0 = 不限流"),
    (45,  "sine_mode_power",                       5,
          "main.c:742 判 ==0 或 >10 → 改写成 5。5 合法"),
    (46,  "input_type",                            SERIAL_IN,
          "main.c:747 判 <10 才进 switch；SERIAL_IN 分支是空的（break），"
          "dshot / servoPwm / EDT_ARMED 全部保持编译期默认值 0。"
          "本板网表无 DShot/PPM/PWM 输入脚，节流只能来自控制串口。"
          "⚠ 若填 0xFF（空白 flash 的样子），会走 main.c:769 的 else 把 EDT_ARMED 置 1"),
    (47,  "auto_advance",                          0,
          "commutate.c:97 为 0 时 advance 取自 temp_advance（=0）→ 不自动提前换相"),
]
# 48..175  tune[128]
TUNE_OFFSET = 48
TUNE_LEN = 128
# 176..191  can.*
CAN_OFFSET = 176
CAN_FIELDS = [
    (176, "can.can_node",            0, "本移植没编 DShotCAN 路径，全工程无人读这个字段"),
    (177, "can.esc_index",           ESC_NODE_ADDRESS,
          "对应 targets.h:91 的 ESC_NODE_ADDRESS。注意真正的节点地址是编译期常量，"
          "esc_protocol_init() 传进去的，这个字段只是给上位机看的"),
    (178, "can.require_arming",      0, "未读"),
    (179, "can.telem_rate",          0, "未读"),
    (180, "can.require_zero_throttle", 0, "未读"),
    (181, "can.filter_hz",           0, "未读"),
    (182, "can.debug_rate",          0, "未读"),
    (183, "can.term_enable",         0, "未读"),
    (184, "can.reserved[0]",         0, "未读"),
    (185, "can.reserved[1]",         0, "未读"),
    (186, "can.reserved[2]",         0, "未读"),
    (187, "can.reserved[3]",         0, "未读"),
    (188, "can.reserved[4]",         0, "未读"),
    (189, "can.reserved[5]",         0, "未读"),
    (190, "can.reserved[6]",         0, "未读"),
    (191, "can.reserved[7]",         0, "未读"),
]


def build_eeprom_image(overrides=None):
    """按出厂参数表拼出 192 字节 EEPROM 镜像。overrides: {offset: value}"""
    img = bytearray(b"\x00" * EEPROM_SIZE)
    seen = set()

    # eeprom.h 里 192 个字段全是 uint8_t，先把超范围的值挑出来报清楚，
    # 否则 bytearray 赋值只会抛一句没头没脑的 "byte must be in range(0, 256)"
    bad = [(o, n, v) for o, n, v, _ in FACTORY + CAN_FIELDS if not 0 <= v <= 255]
    if bad:
        raise AssertionError(
            "出厂参数表里有值装不进 uint8_t（eeprom.h 里 192 个字段都是 uint8_t）:\n" +
            "\n".join("  偏移 %d %s = %d" % (o, n, v) for o, n, v in bad))

    for off, _name, val, _note in FACTORY:
        img[off] = val
        seen.add(off)
    for i in range(TUNE_LEN):
        img[TUNE_OFFSET + i] = 0
        seen.add(TUNE_OFFSET + i)
    for off, _name, val, _note in CAN_FIELDS:
        img[off] = val
        seen.add(off)

    # 结构体正好 192 字节，偏移 0..191 一个不落
    missing = [i for i in range(EEPROM_SIZE) if i not in seen]
    if missing:
        raise AssertionError("出厂参数表漏了偏移: %s" % missing)
    if len(seen) != EEPROM_SIZE:
        raise AssertionError("出厂参数表有重复偏移: 共 %d 项，期望 %d" % (len(seen), EEPROM_SIZE))

    for off, val in (overrides or {}).items():
        if not (0 <= off < EEPROM_SIZE):
            raise ValueError("--set 偏移 %d 越界（0..%d）" % (off, EEPROM_SIZE - 1))
        if not (0 <= val <= 255):
            raise ValueError("--set 偏移 %d 的值 %d 越界（0..255）" % (off, val))
        img[off] = val
    return bytes(img)


# =====================================================================
# 三、Intel HEX 读写
# =====================================================================

def hex_checksum(payload):
    """记录校验和 = 使「长度+地址+类型+数据+校验和」之和为 0 mod 256 的那个字节。"""
    return (-sum(payload)) & 0xFF


def parse_intel_hex_lines(lines, where="<hex>"):
    """解析 Intel HEX 行序列，返回 {绝对偏移: 字节}。会校验每条记录的两位校验和。"""
    data = {}
    upper = 0          # type 0x04 扩展线性地址的高 16 位
    seg_base = 0       # type 0x02 扩展段地址基址
    lineno = 0
    saw_eof = False

    for lineno, raw in enumerate(lines, 1):
        line = raw.strip()
        if not line:
            continue
        if saw_eof:
            raise ValueError("%s:%d EOF 记录之后还有内容" % (where, lineno))
        if not line.startswith(":"):
            raise ValueError("%s:%d 不是 Intel HEX 记录: %r" % (where, lineno, line[:32]))
        try:
            rec = bytes.fromhex(line[1:])
        except ValueError:
            raise ValueError("%s:%d 十六进制解析失败" % (where, lineno))
        if len(rec) < 5:
            raise ValueError("%s:%d 记录太短" % (where, lineno))
        if len(rec) != rec[0] + 5:
            raise ValueError("%s:%d 长度字段 %d 与实际 %d 字节不符"
                             % (where, lineno, rec[0], len(rec)))
        got = rec[-1]
        want = hex_checksum(rec[:-1])
        if got != want:
            raise ValueError("%s:%d 校验和错：文件里 %02X，应为 %02X"
                             % (where, lineno, got, want))

        count = rec[0]
        addr = (rec[1] << 8) | rec[2]
        rtype = rec[3]
        payload = rec[4:4 + count]

        if rtype == 0x00:      # 数据
            base = seg_base + upper + addr
            for i, b in enumerate(payload):
                if base + i in data:
                    raise ValueError("%s:%d 地址 0x%06X 重复定义"
                                     % (where, lineno, base + i))
                data[base + i] = b
        elif rtype == 0x01:    # EOF
            saw_eof = True
        elif rtype == 0x02:    # 扩展段地址
            if count != 2:
                raise ValueError("%s:%d type 02 长度应为 2" % (where, lineno))
            seg_base = int.from_bytes(payload, "big") * 16
        elif rtype == 0x04:    # 扩展线性地址
            if count != 2:
                raise ValueError("%s:%d type 04 长度应为 2" % (where, lineno))
            upper = int.from_bytes(payload, "big") << 16
        else:
            raise ValueError("%s:%d 不支持的记录类型 0x%02X" % (where, lineno, rtype))

    if not saw_eof:
        raise ValueError("%s 缺少 EOF(:00000001FF) 记录" % where)
    return data


def parse_intel_hex(path):
    """读 Intel HEX 文件，返回 {绝对偏移: 字节}。逐条校验两位校验和。"""
    with open(path, "r") as f:
        return parse_intel_hex_lines(f, path)


def emit_intel_hex(data, bytes_per_record=16):
    """{偏移: 字节} → Intel HEX 文本。偏移 > 0xFFFF 时自动插 type 04 扩展线性地址记录。

    保持稀疏：输入里没有的地址一律不写，不填 0xFF（也不填 0x00），
    bootloader 槽位那种空洞原样留白。
    """
    out = []
    cur_upper = None
    next_addr = None          # 下一条记录允许的起始地址，None = 无限制
    for addr in sorted(data):
        if next_addr is not None and addr < next_addr:
            continue          # 已被上一条记录覆盖
        chunk = bytearray()
        i = 0
        while i < bytes_per_record and (addr + i) in data:
            chunk.append(data[addr + i])
            i += 1
        if not chunk:
            continue
        next_addr = addr + len(chunk)

        upper = addr & 0xFFFF0000
        # upper==0 不发 type 04：0 基址文件不需要它，STC-ISP 也更少见这种记录
        if upper and upper != cur_upper:
            rec = bytes([0x02, 0x00, 0x00, 0x04,
                         (upper >> 24) & 0xFF, (upper >> 16) & 0xFF])
            out.append(":" + (rec + bytes([hex_checksum(rec)])).hex().upper())
            cur_upper = upper
        rec = bytes([len(chunk), (addr >> 8) & 0xFF, addr & 0xFF, 0x00]) + bytes(chunk)
        out.append(":" + (rec + bytes([hex_checksum(rec)])).hex().upper())
    eof = bytes([0x00, 0x00, 0x00, 0x01])
    out.append(":" + (eof + bytes([hex_checksum(eof)])).hex().upper())
    return "\n".join(out) + "\n"


def hexdump(b, base=0):
    lines = []
    for i in range(0, len(b), 16):
        chunk = b[i:i + 16]
        h = " ".join("%02X" % c for c in chunk)
        a = "".join(chr(c) if 32 <= c < 127 else "." for c in chunk)
        lines.append("  %06X  %-47s  |%s|" % (base + i, h, a))
    return "\n".join(lines)


# =====================================================================
# 四、C 侧 loadEEpromSettings() 的逐行仿真
#
# 这一段是「不依赖固件自己说了算」的独立复算：把 main.c 600-816 行的
# 范围校验 + 越界改写分支照抄一遍，看出厂参数读进去之后各运行量变成什么。
# =====================================================================

def firmware_page_is_erased(buf192):
    """与 app/Src/main.c 的 eeprom_page_is_erased() 判据保持一致。

    逐字节比满 192 字节，**不能抽样**：抽样会把「中段有有效参数、其余仍是
    擦除态」这种页误判成擦除态，导致固件把用户参数整页覆盖。改动任何
    一边都必须同时改另一边，否则工具结论与实际固件行为会分叉。
    """
    return all(b == 0xFF for b in buf192)


# 固件 eeprom_seed_factory_defaults() 实际写入的 8 个字段。
# 值必须与 app/Inc/targets.h 的 FACTORY_* 宏一致（那边是权威定义，
# 因为真正执行的是固件）。这里是给仿真器用的镜像，改动要同步。
FIRMWARE_SEED = {
    "eeprom_version": 4,
    "version.major": 2,
    "version.minor": 21,
    "input_type": 3,
    "motor_poles": 14,
    "motor_kv": 40,
    "pwm_frequency": 24,
    "limits.temperature": 255,
}

FIRMWARE_SEED_OFFSET = {
    "eeprom_version": 1,
    "version.major": 3,
    "version.minor": 4,
    "input_type": 46,
    "motor_poles": 27,
    "motor_kv": 26,
    "pwm_frequency": 24,
    "limits.temperature": 43,
}


def simulate_load_eeprom(img):
    """输入 192 字节 EEPROM，返回 {'eeprom': 改写后的 buffer, 'vars': {...}}"""
    b = bytearray(img)
    v = {}

    # main.c 的 eeprom_seed_factory_defaults()：整页擦除态时先自愈。
    # 纯 APP 架构下这才是正常路径，外部灌参数只是对比实验用的旁路。
    if firmware_page_is_erased(b):
        for name, val in FIRMWARE_SEED.items():
            b[FIRMWARE_SEED_OFFSET[name]] = val
        v["factory_seeded"] = True
    else:
        v["factory_seeded"] = False

    # main.c:604
    if b[1] < 3:
        b[5] = 160; b[6] = 1; b[7] = 0; b[8] = 10
        b[9] = 100; b[10] = 0; b[11] = 100; b[12] = 0; b[13] = 0
        b[14] = 0; b[15] = 0; b[16] = 0
    v["eeprom_version_legacy_branch"] = (b[1] < 3)

    # main.c:618
    if b[13] > 9:
        b[13] = 0

    # main.c:622 / 625 / 629
    temp_advance = 0
    if b[23] > 42 or (b[23] < 10 and b[23] > 3):
        temp_advance = 16
    if b[23] < 4:
        temp_advance = (b[23] << 3) & 0xFF
        b[23] = (temp_advance + 10) & 0xFF
    if b[23] < 43 and b[23] > 9:
        temp_advance = b[23] - 10
    v["temp_advance"] = temp_advance

    # main.c:633
    if b[24] < 145 and b[24] > 7:
        divider = b[24] * 100 // 6
        timer1_max_arr = (TIM1_AUTORELOAD * 400) // divider
        pwm_branch = "divider 公式 (main.c:635)"
    else:
        timer1_max_arr = TIM1_AUTORELOAD
        pwm_branch = "else 回退 TIM1_AUTORELOAD (main.c:638)"
    v["TIMER1_MAX_ARR"] = timer1_max_arr
    v["pwm_branch"] = pwm_branch
    v["pwm_hz"] = CPU_FREQUENCY_MHZ * 1000000 // (timer1_max_arr + 1)

    # main.c:641
    if b[6] < 51 and b[6] > 0:
        minimum_duty_cycle = b[6] * 10
    else:
        minimum_duty_cycle = 0
    v["minimum_duty_cycle"] = minimum_duty_cycle

    # main.c:646
    if b[25] < 151 and b[25] > 49:
        min_startup_duty = minimum_duty_cycle + b[25]
    else:
        min_startup_duty = minimum_duty_cycle
    v["min_startup_duty"] = min_startup_duty

    # main.c:651
    v["startup_max_duty_cycle"] = minimum_duty_cycle + 400

    # main.c:653（THREE_CELL_MAX / ONE_TWO_CELL_MAX 均未定义）
    v["motor_kv"] = b[26] * 40 + 20

    # main.c:661 —— 以下整块都在 eeprom_version > 0 里
    if b[1] > 0:
        # main.c:665
        v["beep_volume"] = 5 if b[30] > 11 else b[30]
        # main.c:671-674
        v["servo_low"] = b[32] * 2 + 750
        v["servo_high"] = b[33] * 2 + 1750
        v["servo_neutral"] = b[34] + 1374
        v["servo_dead_band"] = b[35]
        # main.c:676
        v["low_cell_volt_cutoff"] = b[37] + 250
        # main.c:679-681（未定义 HAS_HALL_SENSORS，强制清零）
        b[39] = 0
        # main.c:683
        if b[40] < 5 or b[40] > 25:
            b[40] = 5
        # main.c:686
        if b[41] == 0 or b[41] > 10:
            b[41] = 10
        # main.c:690
        if b[42] == 0 or b[42] > 9:
            b[42] = 10
        # main.c:694
        dead_time_override = 35        # main.c:314  uint8_t dead_time_override = DEAD_TIME
        if b[42] < 10:
            dead_time_override = min(35 + (150 - b[42] * 10), 200)
            min_startup_duty += dead_time_override
            minimum_duty_cycle += dead_time_override
            v["startup_max_duty_cycle"] += dead_time_override
        v["dead_time_override"] = dead_time_override
        # main.c:730
        if b[43] < 70 or b[43] > 140:
            b[43] = 255
        v["limits_temperature"] = b[43]
        # main.c:734
        v["use_current_limit"] = 1 if (0 < b[44] <= 100) else 0
        # main.c:738-740
        v["currentPid_Kp"] = b[9] * 2
        v["currentPid_Ki"] = b[10]
        v["currentPid_Kd"] = b[11] * 2
        # main.c:742
        if b[45] == 0 or b[45] > 10:
            b[45] = 5
        # main.c:747
        if b[46] < 10:
            v["input_type_branch"] = "switch 命中 (main.c:748)"
        else:
            v["input_type_branch"] = "else: dshot=0 servoPwm=0 EDT_ARMED=1 (main.c:769)"
        # main.c:775
        if b[5] < 10:
            v["ramp_divider"] = 9
            v["max_ramp_startup"] = b[5]
        else:
            v["ramp_divider"] = 0
            v["max_ramp_startup"] = b[5] // 10
        # main.c:798-807
        rpm_level_div = 32 // b[27] if b[27] != 0 else 0
        v["rpm_level_div"] = rpm_level_div
        if rpm_level_div:
            v["low_rpm_level"] = v["motor_kv"] // 100 // rpm_level_div
            v["high_rpm_level"] = v["motor_kv"] // 12 // rpm_level_div
        else:
            v["low_rpm_level"] = 0
            v["high_rpm_level"] = 0
    # main.c:809
    v["reverse_speed_threshold"] = None  # map() 需要运行上下文，此处不算

    # 改写完成后回写（main.c:775 之后 b[23] 也可能被改）
    v["minimum_duty_cycle"] = minimum_duty_cycle
    v["min_startup_duty"] = min_startup_duty
    return {"eeprom": bytes(b), "vars": v}


# 出厂参数必须满足的硬性门槛（照抄 main.c 的判据）
def gate_checks(img):
    """返回 [(名称, 是否通过, 说明)]"""
    b = bytearray(img)
    out = []
    out.append(("eeprom_version >= 3（不进 main.c:604 旧格式覆写分支）",
                b[1] >= 3, "值 %d" % b[1]))
    out.append(("brake_on_zero_throttle <= 9（main.c:618）",
                b[13] <= 9, "值 %d" % b[13]))
    out.append(("advance_level 落在 9 < x < 43（main.c:629）",
                9 < b[23] < 43, "值 %d → temp_advance=%d" % (b[23], b[23] - 10)))
    out.append(("advance_level 不落在 0..3 旧格式档（main.c:625）",
                b[23] >= 4, "值 %d" % b[23]))
    out.append(("pwm_frequency 落在 7 < x < 145（main.c:633）",
                7 < b[24] < 145, "值 %d" % b[24]))
    out.append(("startup_power 落在 49 < x < 151（main.c:646）",
                49 < b[25] < 151, "值 %d" % b[25]))
    out.append(("minimum_duty_cycle 落在 0 < x < 51（main.c:641）",
                0 < b[6] < 51, "值 %d" % b[6]))
    out.append(("limits.temperature 在 70..140 或 ==255（main.c:730）",
                (70 <= b[43] <= 140) or b[43] == 255, "值 %d" % b[43]))
    out.append(("limits.current 不在 0<x<=100 内（main.c:734，不限流）",
                not (0 < b[44] <= 100), "值 %d" % b[44]))
    out.append(("beep_volume <= 11（main.c:665）",
                b[30] <= 11, "值 %d" % b[30]))
    out.append(("input_type < 10 进 switch（main.c:747）",
                b[46] < 10, "值 %d" % b[46]))
    out.append(("sine_mode_changeover_thottle_level 在 5..25（main.c:683）",
                5 <= b[40] <= 25, "值 %d" % b[40]))
    out.append(("sine_mode_power 在 1..10（main.c:742）",
                1 <= b[45] <= 10, "值 %d" % b[45]))
    out.append(("motor_poles != 0（main.c:798，避免硬件除零）",
                b[27] != 0, "值 %d" % b[27]))
    # 下面这条是空白 EEPROM 真正会炸的地方，比 PWM 频率严重得多。
    #   main.c:799  rpm_level_div = 32 / motor_poles  ->  motor_poles > 32 时为 0
    #   main.c:804  此时 rpm_level_div==0 走 else，low_rpm_level = high_rpm_level = 0
    #   main.c:809  motor_kv = 0xFF*40+20 = 10220，>= 300 所以 low_rpm_throttle_limit 保持 1
    #   main.c:2065 duty_cycle_maximum = map(k_erpm, 0, 0, 400, 2000)
    #   functions.c:18  返回 (x-in_min)*(out_max-out_min) / (in_max-in_min)
    #                  分母 0 → 8051 硬件除零（MDU 不兜底，A 残留垃圾）
    # 也就是说空白 flash 会让每一轮换相都除一次零，duty_cycle_maximum 变成随机值。
    # 所以 motor_poles 必须落在 1..32（且 32/poles >= 1）。
    rpm_level_div = 32 // b[27] if b[27] != 0 else 0
    out.append(("motor_poles 落在 1..32（保证 rpm_level_div=32/poles >= 1）",
                1 <= b[27] <= 32, "值 %d → rpm_level_div=%d" % (b[27], rpm_level_div)))
    motor_kv = b[26] * 40 + 20
    if rpm_level_div:
        lo_lvl = motor_kv // 100 // rpm_level_div
        hi_lvl = motor_kv // 12 // rpm_level_div
    else:
        lo_lvl = hi_lvl = 0
    out.append(("low_rpm_level != high_rpm_level（main.c:2065 的 map() 不会除零）",
                lo_lvl != hi_lvl, "%d vs %d（map 分母 %d）" % (lo_lvl, hi_lvl, hi_lvl - lo_lvl)))
    out.append(("motor_kv >= 300（否则 main.c:794 关掉低转限流，不影响但值得知道）",
                motor_kv >= 300, "motor_kv=%d" % motor_kv))
    return out


# =====================================================================
# 五、合并
# =====================================================================

def merge(app_data, eeprom_page, fill_gap=False):
    """把 EEPROM 页并进 APP 数据。重叠即报错。

    fill_gap=True 时把中间空洞显式补成 ERASED(0xFF)，让输出成为
    0x000000-0x00FBFF 的连续镜像。

    为什么需要：APP 结束在 0x53FC，EEPROM 在 0xF800，中间空 41987 字节。
    稀疏 hex 能被绝大多数工具接受，但 STC-ISP 会在校验阶段失败。原因是它
    按最大地址跨度开缓冲区，而缓冲区里未被 hex 记录覆盖的字节是 0x00；
    芯片擦除态读回是 0xFF。于是这 42KB 逐字节不匹配，直接判定校验失败。

    显式写出 0xFF 记录后缓冲区与芯片一致，校验就能通过。往已擦除的
    flash 写 0xFF 不产生任何电气动作，只是让文件不再有空洞。
    """
    eeprom = {EEPROM_HEX_OFFSET + i: b for i, b in enumerate(eeprom_page)}
    clash = sorted(set(app_data) & set(eeprom))
    if clash:
        raise AssertionError("EEPROM 区与 APP 数据重叠，首个冲突偏移 0x%06X（共 %d 字节）"
                             % (clash[0], len(clash)))
    merged = dict(app_data)
    merged.update(eeprom)
    if fill_gap:
        lo = min(merged)
        hi = max(merged)
        for a in range(lo, hi + 1):
            if a not in merged:
                merged[a] = ERASED
    return merged


def build_eeprom_page(eeprom_img):
    """192 字节参数 + 补满到 1024 字节的整页（其余 0xFF = 擦除态）。"""
    if len(eeprom_img) != EEPROM_SIZE:
        raise AssertionError("参数镜像长度应为 %d，实际 %d" % (EEPROM_SIZE, len(eeprom_img)))
    page = bytearray(eeprom_img) + bytes([ERASED]) * (EEPROM_PAGE_SIZE - EEPROM_SIZE)
    return bytes(page)


# =====================================================================
# 六、自验证
# =====================================================================

def self_verify(out_hex, app_data, merged, eeprom_img, eeprom_page):
    results = []

    def add(title, ok, detail=""):
        results.append((title, ok, detail))

    print("\n\033[1;36m===== 自验证 =====\033[0m")

    # 1. APP 原有数据逐字节未被破坏
    out_data = parse_intel_hex(out_hex)
    diff = [a for a in app_data
            if a >= EEPROM_HEX_OFFSET and a < EEPROM_HEX_OFFSET + EEPROM_PAGE_SIZE]
    # APP 数据在输入里本来就不该落进 EEPROM 区，merge 时已断言；这里再确认一次
    add("APP 输入数据不落在 EEPROM 区", not diff, "冲突 %d 字节" % len(diff))

    bad = []
    for a, byte in app_data.items():
        if out_data.get(a) != byte:
            bad.append(a)
    lo, hi = min(app_data), max(app_data)
    add("APP 原有 0x%06X-0x%06X 共 %d 字节逐字节一致"
        % (lo, hi, len(app_data)), not bad,
        "不一致 %d 字节" % len(bad) if bad else "全部一致")

    # 2. 0xF800 起 192 字节与镜像一致
    ok2 = all(out_data.get(EEPROM_HEX_OFFSET + i) == eeprom_img[i]
              for i in range(EEPROM_SIZE))
    add("0x%06X 起 %d 字节与生成的镜像逐字节一致"
        % (EEPROM_HEX_OFFSET, EEPROM_SIZE), ok2, "")

    # 2b. 整页 1024 字节
    ok2b = all(out_data.get(EEPROM_HEX_OFFSET + i) == eeprom_page[i]
               for i in range(EEPROM_PAGE_SIZE))
    add("0x%06X 起整页 %d 字节一致（192 参数 + 832 个 0xFF）"
        % (EEPROM_HEX_OFFSET, EEPROM_PAGE_SIZE), ok2b, "")

    # 3. 不重叠
    add("APP 末字节 0x%06X < EEPROM 首字节 0x%06X"
        % (hi, EEPROM_HEX_OFFSET), hi < EEPROM_HEX_OFFSET,
        "间隔 %d 字节" % (EEPROM_HEX_OFFSET - hi - 1))

    # 4. 落在 64KB flash 内
    end = max(merged) + 1
    add("最高地址 0x%06X 未越 64KB（< 0x%06X）" % (end, FLASH_SIZE),
        end <= FLASH_SIZE, "总跨度 %d 字节" % end)
    add("EEPROM 页尾 0x%06X < 0x%06X" % (EEPROM_HEX_OFFSET + EEPROM_PAGE_SIZE, FLASH_SIZE),
        EEPROM_HEX_OFFSET + EEPROM_PAGE_SIZE <= FLASH_SIZE, "")

    # 5. 模拟 C 侧校验
    print("\n%s 5. 模拟 C 侧 loadEEpromSettings() 的关键校验\033[0m" % INFO)
    sim = simulate_load_eeprom(eeprom_img)
    for title, ok, detail in gate_checks(eeprom_img):
        add(title, ok, detail)
        print("  %s %-58s %s" % (OK if ok else BAD, title, detail))

    print("\n%s 5b. 仿真出的运行量\033[0m" % INFO)
    vv = sim["vars"]
    for k in ("TIMER1_MAX_ARR", "pwm_branch", "pwm_hz", "temp_advance",
              "minimum_duty_cycle", "min_startup_duty", "startup_max_duty_cycle",
              "motor_kv", "rpm_level_div", "low_rpm_level", "high_rpm_level",
              "dead_time_override", "limits_temperature", "use_current_limit",
              "beep_volume", "input_type_branch", "ramp_divider",
              "max_ramp_startup", "currentPid_Kp", "currentPid_Kd",
              "low_cell_volt_cutoff"):
        if k in vv:
            print("       %-22s = %s" % (k, vv[k]))

    # 6. 最终 PWM 频率
    print("\n%s 6. 最终 PWM 频率\033[0m" % INFO)
    hz = vv["pwm_hz"]
    print("       pwm_frequency      = %d" % eeprom_img[24])
    print("       TIM1_AUTORELOAD   = %d  (=%dMHz*1000000/%d-1)"
          % (TIM1_AUTORELOAD, CPU_FREQUENCY_MHZ, NOMINAL_PWM))
    print("       TIMER1_MAX_ARR     = %d" % vv["TIMER1_MAX_ARR"])
    print("       频率               = %dMHz*1000000/(ARR+1) = %.1f Hz = %.3f kHz"
          % (CPU_FREQUENCY_MHZ, hz, hz / 1000.0))
    add("PWM 频率为标称 24 kHz（±1%）", abs(hz - NOMINAL_PWM) * 100 <= NOMINAL_PWM,
        "%.1f Hz" % hz)

    # 7. 对照组：EEPROM 全 0xFF（不跑本工具）时固件会算出什么
    print("\n%s 7. 对照：不带本工具（EEPROM 全 0xFF）会得到什么\033[0m" % INFO)
    blank = simulate_load_eeprom(bytes([ERASED] * EEPROM_SIZE))
    bv = blank["vars"]
    bhz = bv["pwm_hz"]
    print("       pwm_hz               = %d（%.1f kHz）"
          % (bhz, bhz / 1000.0))
    print("       → 走的分支            = %s" % bv["pwm_branch"])
    print("         注意 main.c:633 的 `pwm_frequency < 145` 会把 0xFF(255) 挡在门外，")
    print("         所以空白 flash 拿到的仍是标称 24kHz，而不是 254.8kHz。")
    print("         254.8kHz 需要 divider=255*100/6=4250 → ARR=1665*400/4250=156，")
    print("         而那个值只有忽略 <145 判断、硬套 if 分支公式才会算出来。")
    print("       input_type            = %d → %s"
          % (ERASED, bv["input_type_branch"]))
    print("       minimum_duty_cycle    = %d /2000 = %.1f%%"
          % (bv["minimum_duty_cycle"], bv["minimum_duty_cycle"] / 20.0))
    print("       min_startup_duty      = %d /2000 = %.1f%%"
          % (bv["min_startup_duty"], bv["min_startup_duty"] / 20.0))
    print("       motor_kv              = %d" % bv["motor_kv"])
    print("       low/high_rpm_level    = %d / %d"
          % (bv["low_rpm_level"], bv["high_rpm_level"]))
    print("       currentPid Kp/Kd      = %d / %d" % (bv["currentPid_Kp"], bv["currentPid_Kd"]))
    print("       low_cell_volt_cutoff  = %d mV" % bv["low_cell_volt_cutoff"])
    print("       temp_advance          = %d（commutate.c:98 提前 %.0f%% 换相）"
          % (bv["temp_advance"], bv["temp_advance"] / 64.0 * 100))
    print("       rpm_level_div         = 0 → low_rpm_level = high_rpm_level = 0")
    print("  ⚠ 真正致命的是最后一条，不是 PWM 频率：")
    print("     motor_poles=0xFF → main.c:799 的 32/255 = 0 → main.c:805 把")
    print("     low_rpm_level 和 high_rpm_level 双双置 0；motor_kv=10220 >= 300，")
    print("     所以 main.c:2061 的低转限流仍然开着，于是每一轮换相都执行")
    print("     map(k_erpm, 0, 0, 400, 2000) → functions.c:18 除以 (in_max-in_min)=0，")
    print("     8051 硬件除零，duty_cycle_maximum 变成不确定值。")
    print("     本工具的 motor_poles=14 让 rpm_level_div=2 → 8/67，分母 59，安全。")

    # 固件是否改写了出厂值
    rewritten = [(i, eeprom_img[i], sim["eeprom"][i])
                 for i in range(EEPROM_SIZE) if eeprom_img[i] != sim["eeprom"][i]]
    print("\n%s 5c. 固件读到之后被改写的字段\033[0m" % INFO)
    if rewritten:
        for i, was, now in rewritten:
            print("       偏移 %3d %-34s %3d -> %d" % (i, field_name(i), was, now))
    else:
        print("       （无）")
    expected_rewrite = {41, 42}
    add("被改写的字段只有预期的 drag/driving brake strength",
        set(i for i, _, _ in rewritten) == expected_rewrite,
        "实际 {%s}" % (sorted(i for i, _, _ in rewritten) or "无"))

    # Intel HEX 校验和 / 扩展线性地址自测
    add("输出 hex 每条记录校验和正确（解析器已逐条验）", True, "")
    # 当前镜像全在 64KB 内，不会用到 type 04。这里造一份跨 64KB 的合成镜像
    # 走一遍 emit → parse，确认扩展线性地址路径本身是通的。
    big = {0x000000: 0xA5, 0x0FFFF: 0x5A, 0x12345: 0xA5, 0x1FFFF: 0x3C, 0x20000: 0x5A}
    try:
        rt = parse_intel_hex_lines(emit_intel_hex(big).splitlines(), "<selftest>")
        add("type 0x04 扩展线性地址路径可用（>64KB 合成自测）", rt == big,
            "0x12345 / 0x20000 往返一致" if rt == big else "往返不一致 %r" % rt)
    except Exception as e:      # noqa: BLE001
        add("type 0x04 扩展线性地址路径可用（>64KB 合成自测）", False, str(e))

    print()
    nfail = sum(1 for _t, ok, _d in results if not ok)
    print("  合计 %d 项，通过 %d，失败 %d" % (len(results), len(results) - nfail, nfail))
    for title, ok, detail in results:
        print("  %s %-62s %s" % (OK if ok else BAD, title, detail))
    return nfail == 0


def field_name(off):
    for o, n, _v, _note in FACTORY:
        if o == off:
            return n
    for o, n, _v, _note in CAN_FIELDS:
        if o == off:
            return n
    if TUNE_OFFSET <= off < TUNE_OFFSET + TUNE_LEN:
        return "tune[%d]" % (off - TUNE_OFFSET)
    return "?"


# =====================================================================
# 七、--dump
# =====================================================================
def dump_fields(img, sim):
    print("\n\033[1;36m===== 出厂参数逐字段（偏移 / 名称 / 值 / 固件处理） =====\033[0m")
    print("  %-5s %-36s %-6s %s" % ("偏移", "字段", "值", "固件读到之后"))
    print("  " + "-" * 108)
    after = sim["eeprom"]
    for off, name, val, note_ in FACTORY:
        changed = after[off] != val
        tail = note_.split("。")[0]
        if changed:
            tail = "★ 存 %d，固件改写为 %d" % (val, after[off])
        print("  %-5d %-36s %-6d %s" % (off, name, val, tail))
    print("  %-5s %-36s %-6s %s"
          % ("48-175", "tune[128]", "全 0",
             "sounds.c:112 判 tune[0] != 0xFF → 走 BlueJay 音；全 0 时循环首轮即 break，"
             "等于静音（不会有开机提示音）"))
    for off, name, val, note_ in CAN_FIELDS:
        changed = after[off] != val
        tail = note_.split("。")[0]
        if changed:
            tail = "★ 存 %d，固件改写为 %d" % (val, after[off])
        print("  %-5d %-36s %-6d %s" % (off, name, val, tail))
    print("  " + "-" * 108)
    print("  合计 %d 字节（eeprom.h:104 uint8_t buffer[192]）" % EEPROM_SIZE)


# =====================================================================
# 八、main
# =====================================================================

def main():
    ap = argparse.ArgumentParser(
        description="生成 STC-ISP 直烧用的 APP 镜像（代码 + 出厂 EEPROM 参数）",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="""
示例：
  tools/make-app-image.py                  # 合并 + 写出 + 自验证
  tools/make-app-image.py --dump           # 打印逐字段推导
  tools/make-app-image.py --eeprom-only    # 只看 192 字节镜像
  tools/make-app-image.py --set 30=3       # 临时改 beep_volume 后生成

STC-ISP 里请选「用户程序区」直接下载本工具输出的 0 基址 hex，
不要改写成 0xFF0000 基址的绝对地址版本。
""")
    ap.add_argument("--hex", default=None,
                    help="输入 APP hex（默认 app/Objects/AM32_AI8051U.hex）")
    ap.add_argument("--out", default=None,
                    help="输出 hex（默认 app/Objects/AM32_AI8051U_stcisp.hex）")
    ap.add_argument("--eeprom-only", action="store_true",
                    help="只把 192 字节 EEPROM 镜像打成 hex dump 到 stdout，不读写文件")
    ap.add_argument("--dump", action="store_true",
                    help="打印逐字段的偏移/名称/值/固件校验处理")
    ap.add_argument("--set", action="append", default=[], metavar="OFF=VAL",
                    help="临时覆盖一个字段（十进制或 0x 十六进制），可多次")
    ap.add_argument("--no-verify", action="store_true", help="跳过自验证")
    ap.add_argument("--sparse", action="store_true",
                    help="不补 0xF800 之前的空洞（默认补成 0xFF）。"
                         "STC-ISP 校验稀疏 hex 会失败，除非你确认工具能处理")
    args = ap.parse_args()

    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    src = args.hex or os.path.join(here, "app", "Objects", "AM32_AI8051U.hex")
    dst = args.out or os.path.join(here, "app", "Objects", "AM32_AI8051U_stcisp.hex")

    overrides = {}
    for kv in args.set:
        if "=" not in kv:
            ap.error("--set 需要 OFF=VAL 形式，收到 %r" % kv)
        k, val = kv.split("=", 1)
        overrides[int(k, 0)] = int(val, 0)

    eeprom_img = build_eeprom_image(overrides)
    eeprom_page = build_eeprom_page(eeprom_img)
    sim = simulate_load_eeprom(eeprom_img)

    if args.eeprom_only:
        print("\nEEPROM 出厂参数镜像（%d 字节，flash 偏移 0x%06X / 地址 0x%08X）"
              % (EEPROM_SIZE, EEPROM_HEX_OFFSET, EEPROM_START_ADD))
        print(hexdump(eeprom_img))
        print()
        print("补满到整页 %d 字节（0x%06X-0x%06X），其余全 0xFF："
              % (EEPROM_PAGE_SIZE, EEPROM_HEX_OFFSET, EEPROM_HEX_OFFSET + EEPROM_PAGE_SIZE - 1))
        print(hexdump(eeprom_page[EEPROM_SIZE:EEPROM_SIZE + 64]) +
              "\n  ... 其余 %d 字节同为 0xFF" % (EEPROM_PAGE_SIZE - EEPROM_SIZE - 64))
        print("\n最终 PWM 频率 = %dMHz*1000000/(%d+1) = %.1f Hz"
              % (CPU_FREQUENCY_MHZ, sim["vars"]["TIMER1_MAX_ARR"],
                 sim["vars"]["pwm_hz"]))
        return 0

    if args.dump:
        dump_fields(eeprom_img, sim)

    print("\n\033[1;36m===== 读入 APP hex =====\033[0m")
    app_data = parse_intel_hex(src)
    if not app_data:
        print("  %s %s 里没有数据记录" % (BAD, src))
        return 1
    lo, hi = min(app_data), max(app_data)
    print("  %s" % src)
    print("  数据 %d 字节，范围 0x%06X-0x%06X" % (len(app_data), lo, hi))
    print("  对应 flash 地址 0x%08X-0x%08X"
          % (FLASH_USER_BASE + lo, FLASH_USER_BASE + hi))
    if hi >= EEPROM_HEX_OFFSET:
        print("  %s APP 数据已经越过 EEPROM 区 0x%06X，需要人工确认" % (BAD, EEPROM_HEX_OFFSET))
        return 1
    if args.sparse:
        print("  0x%06X-0x%06X 空洞原样保留（bootloader 槽位 / devinfo 所在）"
              % (0x0003, 0x1003))
    else:
        # 中断向量槽之间未被占用的字节也在填充范围内。它们本来就是擦除态，
        # 显式写 0xFF 不改变芯片内容，只是让输出连续，供 STC-ISP 校验。
        print("  0x%06X-0x%06X 向量槽之间的空隙将填成 0xFF（本来就是擦除态）"
              % (0x0003, 0x1003))

    merged = merge(app_data, eeprom_page, fill_gap=not args.sparse)
    text = emit_intel_hex(merged)

    outdir = os.path.dirname(os.path.abspath(dst))
    if outdir and not os.path.isdir(outdir):
        os.makedirs(outdir)
    with open(dst, "w") as f:
        f.write(text)
    print("\n\033[1;36m===== 写出 =====\033[0m")
    print("  %s %s（%d 字节，%d 条记录）"
          % (dst, "OK", os.path.getsize(dst), text.count("\n")))

    if args.no_verify:
        return 0

    ok = self_verify(dst, app_data, merged, eeprom_img, eeprom_page)
    print("\n%s 自验证%s" % (OK if ok else BAD, "全部通过" if ok else "有失败项"))
    if ok:
        print("""
  可以用 STC-ISP 烧了。烧之前再确认一次：
    - 选的是本工具输出的 0 基址 hex，不是 AM32_AI8051U.hex
    - STC-ISP 里勾的是「用户程序区」下载，地址别手动改
    - 目标芯片 AI8051U-34K64（64KB），EEPROM 区正好落在芯片顶部 2KB

  上电后先用控制串口确认节流确实为 0、状态帧 armed 位为 0，
  再谈给电。注意 app/Inc/targets.h:99 的 ESC_POWER_STAGE_ENABLE 目前是 0，
  功率级被编译期锁死，电机不会转 —— 这是台架调试刻意留的保险。
""")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
