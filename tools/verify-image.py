#!/usr/bin/env python3
# coding: utf-8
"""
verify-image.py —— 离线校验镜像特征，回答「芯片里烧的是哪一份」

为什么需要：调试口不通的时候，最容易浪费的一整轮是「其实烧错了文件」。
本工具不碰硬件，直接对 hex 做可判定的特征检查，任何一条不过就非 0 退出，
可以挂进构建脚本或 CI。

它不能证明「芯片里确实是这份镜像」（那要读回 flash），
但能证明「这份镜像该有的东西都在」—— 也就是先排除掉
「构建产物本身就缺功能」这一整类原因。

用法：
    tools/verify-image.py                       # 校验 ledblink（bring-up 默认）
    tools/verify-image.py --variant diag
    tools/verify-image.py --variant bench
    tools/verify-image.py --variant safe
    tools/verify-image.py --all

退出码：0 全部通过  1 有检查未过
"""
import sys
import os
import argparse

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)

SYNC0, SYNC1 = 0xA5, 0x5A

VARIANTS = {
    "safe":     ("AM32",         "AM32_AI8051U"),
    "diag":     ("AM32_DIAG",    "AM32_AI8051U_diag"),
    "ledblink": ("AM32_LEDBLINK", "AM32_AI8051U_ledblink"),
    "bench":    ("AM32_BENCH",   "AM32_AI8051U_bench"),
}


def parse_intel_hex(path):
    """返回 {地址: 字节}，只保留实际记录的行。"""
    data = {}
    base = 0
    with open(path, encoding="ascii", errors="replace") as f:
        for line in f:
            line = line.strip()
            if not line:
                continue
            if not line.startswith(":"):
                continue
            body = line[1:]
            count = int(body[0:2], 16)
            addr = int(body[2:6], 16)
            rtype = int(body[6:8], 16)
            payload = body[8:8 + count * 2]
            if rtype == 0x04:                      # 扩展线性地址
                base = int(payload, 16) << 16
                continue
            if rtype == 0x02:                      # 扩展段地址
                base = int(payload, 16) << 4
                continue
            if rtype != 0x00:
                continue
            for i in range(count):
                data[base + addr + i] = int(payload[2 * i:2 * i + 2], 16)
    return data


def even_parity_ok(flags):
    return bin(flags).count("1") % 2 == 0


class Check(object):
    def __init__(self):
        self.rows = []

    def add(self, name, ok, detail=""):
        self.rows.append((name, ok, detail))

    def report(self):
        width = max(len(r[0]) for r in self.rows)
        for name, ok, detail in self.rows:
            print("  %s %-*s %s" % ("OK  " if ok else "FAIL", width, name, detail))
        bad = [r for r in self.rows if not r[1]]
        print()
        print("  %d/%d 通过" % (len(self.rows) - len(bad), len(self.rows)))
        return not bad


def verify(variant):
    target, out = VARIANTS[variant]
    path = os.path.join(REPO, "app", "Objects", out + ".hex")
    c = Check()
    print("=" * 68)
    print(" %s  ->  %s" % (variant, out + ".hex"))
    print("=" * 68)
    if not os.path.isfile(path):
        print("  文件不存在。先跑 tools/build-app.sh %s" % variant)
        return False
    d = parse_intel_hex(path)
    c.add("hex 非空", len(d) > 1000, "%d 字节已记录" % len(d))

    # 复位向量：地址 0 处必须是 LJMP（0x02）
    c.add("复位向量 0x0000 是 LJMP", d.get(0) == 0x02,
          "0x%02X" % d.get(0, 0))

    # Timer11 向量 = 0x0000 + 8*67 + 3 = 0x021B
    # C251 只生成 <=31 的向量，67 靠 interrupt_vectors.asm 的跳板
    c.add("Timer11 跳板在 0x021B", d.get(0x021B) == 0x02,
          "0x%02X" % d.get(0x021B, 0))
    c.add("Timer11 跳板目标 0x00FB", d.get(0x021C) == 0x00 and d.get(0x021D) == 0xFB,
          "%02X %02X" % (d.get(0x021C, 0), d.get(0x021D, 0)))

    # P4 端口中断跳板 = 8*41+3 = 0x014B -> 0x006B
    c.add("P4 中断跳板在 0x014B", d.get(0x014B) == 0x02, "0x%02X" % d.get(0x014B, 0))
    c.add("P4 中断跳板目标 0x006B", d.get(0x014C) == 0x00 and d.get(0x014D) == 0x6B,
          "%02X %02X" % (d.get(0x014C, 0), d.get(0x014D, 0)))

    # 上电自愈的常量：固件写 0xFF 到整页 192 字节。
    # 直接在代码里找 192 这个立即数不现实（到处都是），改为确认 EEPROM
    # 地址 0xF800 不在镜像里 —— 纯 APP 架构下参数页由固件自愈写。
    c.add("镜像不含 EEPROM 段(0xF800)", not any(0xF800 <= a <= 0xF8C0 for a in d),
          "最高地址 0x%06X" % (max(d) if d else 0))

    # 变体特有。blob 先无条件构造：safe 变体也要用它查拒绝串，
    # 放在 if 里面会让 safe 走到下面时 NameError。
    blob = bytes(bytearray(d[a] for a in sorted(d) if a < 0xF800))

    if variant in ("diag", "ledblink", "bench"):
        # 调试台在跑：banner 文本必须在 const 区
        c.add("banner 文本存在", b"dbg=" in blob and b"pwr=" in blob, "")
        c.add("hello 握手命令存在", b"hello" in blob, "")
        c.add("hb 命令存在", b"hb=" in blob or b"hb off" in blob, "")
    if variant in ("safe", "diag", "ledblink"):
        c.add("安全构建：spin 拒绝串存在", b"spin blocked" in blob, "")
    if variant == "ledblink":
        # boot_led.c 里没有任何字符串（纯引脚操作），hex 里查不到痕迹。
        # 唯一能离线判定的硬证据是体积：LED 代码已链接 => 必然比 diag 大。
        # 段名级别的确证要看 app/Listings/AM32_AI8051U_ledblink.map 里的
        # ?PR?BOOT_LED_FLASH? 段，那需要 map 而非 hex。
        diag = os.path.join(REPO, "app", "Objects", "AM32_AI8051U_diag.hex")
        if os.path.isfile(diag):
            c.add("比 diag 镜像大(LED 代码已链接)",
                  len(d) > len(parse_intel_hex(diag)),
                  "%d vs %d 字节" % (len(d), len(parse_intel_hex(diag))))
    if variant == "bench":
        c.add("台架：arming 应答串存在", b"arming" in blob, "")

    print()
    return c.report()


def main():
    ap = argparse.ArgumentParser(description="离线校验镜像特征")
    ap.add_argument("--variant", choices=sorted(VARIANTS))
    ap.add_argument("--all", action="store_true")
    args = ap.parse_args()
    if not args.variant and not args.all:
        args.variant = "ledblink"
    names = sorted(VARIANTS) if args.all else [args.variant]
    ok = True
    for n in names:
        ok &= verify(n)
        print()
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
