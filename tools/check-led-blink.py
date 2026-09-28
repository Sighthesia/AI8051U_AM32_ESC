#!/usr/bin/env python3
# coding: utf-8
"""
check-led-blink.py —— 阶段 LED 的静态正确性检查

背景：阶段 LED 曾经完全不亮，原因不是硬件，是两个纯粹的代码错误，而两个都
不会让编译报任何东西：

  1. 极性写反。LED 回路是 P4.1 -> LED1.1 ... LED1.2 -> R25 -> GND，
     所以高电平点亮，第一版写成了低电平点亮。
  2. 没关比较器的输出驱动器。CMP_Init() 写 CMPEN=CMPOE=1 和 CMPO_S=1，
     硬件的 CMPO 输出在驱动 P4.1，GPIO 写进去被覆盖。
  3. 顺序反了。boot_led_init() 抢引脚的动作若排在 initCorePeripherals()
     之前，CMP_Init() 会把 CMPOE/CMPO_S 又写回去，前面的设置全白做。

三条都是「代码看起来完全正确、编译零告警、硬件毫无反应」的类型。所以这里
把它们变成会失败的检查，而不是留在注释里靠人记住。

用法：tools/check-led-blink.py    退出码 0 通过 / 1 有问题
"""
import sys
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
LED_C = os.path.join(REPO, "app", "Src", "boot_led.c")
MAIN_C = os.path.join(REPO, "app", "Src", "main.c")
PERIPH = os.path.join(REPO, "app", "Mcu", "8051u", "Src", "peripherals.c")

rows = []


def add(name, ok, detail=""):
    rows.append((name, ok, detail))


def read(p):
    with open(p, encoding="utf-8") as f:
        return f.read()


def strip_comments(src):
    """去掉 C 注释，只留真正的代码。

    ⚠ 这不是洁癖。上一版检查用 boot_led_init() 的字面正则找调用点，
    结果匹配到的是 main() 里那段说明文字里的 "boot_led_init()"，于是把「删掉
    第二次抢引脚」这个真 bug 判成了通过 —— 检查自己漏报了。注释里提到函数名
    在这个仓库里太常见了（每处都写了为什么），不剥掉就一定会误判。
    """
    out = []
    i, n = 0, len(src)
    while i < n:
        if src.startswith("/*", i):
            j = src.find("*/", i + 2)
            i = n if j < 0 else j + 2
        elif src.startswith("//", i):
            j = src.find("\n", i)
            i = n if j < 0 else j
        else:
            out.append(src[i])
            i += 1
    return "".join(out)


def main():
    for p in (LED_C, MAIN_C, PERIPH):
        if not os.path.isfile(p):
            print("缺文件：%s" % p)
            return 1
    led = read(LED_C)
    main_c = read(MAIN_C)
    periph = read(PERIPH)

    # ---- 1. 极性 ----
    led_code = strip_comments(led)
    on = re.search(r"#define\s+LED_PIN_ON\s+(\d)", led_code)
    off = re.search(r"#define\s+LED_PIN_OFF\s+(\d)", led_code)
    add("极性宏存在", bool(on and off))
    if on and off:
        # LED1.2 -> R25 -> GND，电流必须从 P4.1 灌进 LED1.1，高电平点亮
        add("LED 高电平点亮", on.group(1) == "1" and off.group(1) == "0",
            "ON=%s OFF=%s" % (on.group(1), off.group(1)))

    # ---- 2. 抢引脚：必须清 CMPOE / CMPO_S，且必须保留 CMPEN ----
    body = led_code[led_code.index("void boot_led_init"):]
    body = body[:body.index("\n}")]
    add("boot_led_init 里清 CMPOE", re.search(r"CMPOE\s*=\s*0", body) is not None)
    add("boot_led_init 里清 CMPO_S", re.search(r"CMPO_S\s*=\s*0", body) is not None)
    add("boot_led_init 不关 CMPEN",
        re.search(r"CMPEN\s*=\s*0", body) is None,
        "关掉它就没有 CMPRES，过零会失效")

    # ---- 3. 顺序：最后一次 boot_led_init 必须在 initCorePeripherals 之后 ----
    main_code = strip_comments(main_c)
    if "#else\n    initAfterJump();" in main_code:
        b = main_code[main_code.index("#else\n    initAfterJump();"):]
        per = b.index("initCorePeripherals();")
        leds = [m.start() for m in re.finditer(r"boot_led_init\(\)", b)]
        add("main() 里有 boot_led_init", bool(leds))
        if leds:
            add("最后一次抢引脚排在 CMP_Init 之后", leds[-1] > per,
                "偏移 %d vs %d" % (leds[-1], per))

    # ---- 4. CMP_Init 的确会重新抢占（说明 3 里的检查不是多余的）----
    cmp_init = periph[periph.index("void CMP_Init"):]
    cmp_init = cmp_init[:cmp_init.index("\n}")]
    sets_oe = re.search(r"CMPOE\s*=\s*1", cmp_init) is not None
    sets_route = re.search(r"CMPO_S\s*=\s*1", cmp_init) is not None
    add("CMP_Init 会重开 CMPOE（顺序检查的前提）", sets_oe,
        "CMP_Init 若不抢引脚，就不必重复调 boot_led_init")
    add("CMP_Init 会重设 CMPO_S", sets_route)

    # ---- 5. 阶段序列必须是 1..5 ----
    calls = re.findall(r"boot_led_flash\((\d+)\)", main_code)
    add("阶段序列是 1,2,3,4,5", calls[:5] == ["1", "2", "3", "4", "5"],
        "实际 %s" % (calls[:6],))

    # ---- 6. 默认必须关 ----
    hdr = read(os.path.join(REPO, "app", "Inc", "boot_led.h"))
    d = re.search(r"#define\s+ESC_BOOT_LED\s+(\d+)", hdr)
    add("ESC_BOOT_LED 默认 0", bool(d) and d.group(1) == "0",
        "忙等会阻塞主循环，接电机前必须关")

    # ---- 7. 心跳必须慢到不啃换相 ----
    hb = re.search(r"#define\s+HEARTBEAT_ON_MS\s+(\d+)", led_code)
    add("心跳亮时长 <= 300ms", bool(hb) and int(hb.group(1)) <= 300,
        "%s ms" % (hb.group(1) if hb else "?"))

    w = max(len(r[0]) for r in rows)
    print("=" * 68)
    print(" 阶段 LED 静态检查")
    print("=" * 68)
    for name, ok, detail in rows:
        print("  %s %-*s %s" % ("OK  " if ok else "FAIL", w, name, detail))
    bad = [r for r in rows if not r[1]]
    print()
    print("  %d/%d 通过" % (len(rows) - len(bad), len(rows)))
    return 0 if not bad else 1


if __name__ == "__main__":
    sys.exit(main())
