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

    # ---- 8. 忙等必须喂看门狗 ----
    # delayMicros() 是 while(!T3IF); 纯空转，一次狗都不喂。看门狗超时约 9.8ms，
    # 而 flash(5) 约 1.1s、heartbeat 250ms，都在 IWDG_Init() 之后。不喂 = 必被复位，
    # 表现成「闪到第 5 下就断掉重来」，很容易误判成固件崩溃。
    funcs = strip_comments(read(os.path.join(REPO, "app", "Src", "functions.c")))
    dm = re.search(r"void delayMicros\(uint32_t micros\)\s*\{(.*?)\n\}", funcs, re.S)
    add("delayMicros 本身不喂狗（所以 led_delay_ms 必须喂）",
        dm is not None and "RELOAD_WATCHDOG" not in dm.group(1))
    led_code2 = strip_comments(led)
    dm2 = re.search(r"static void led_delay_ms\(uint16_t ms\)\s*\{(.*?)\n\}",
                    led_code2, re.S)
    # 这两条已由下面的「12. 阶段 LED 不得依赖 Timer3」取代：
    # led_delay_ms 已不再调用 delayMicros，改为纯空转 + 每单位喂狗。
    del dm2
    per_pos = main_code.index("IWDG_Init();")
    for nm in ("boot_led_flash(5)", "boot_led_heartbeat()"):
        p2 = main_code.find(nm)
        add("%s 排在 IWDG_Init 之后（狗已开）" % nm,
            p2 >= 0 and p2 > per_pos, "偏移 %s vs %s" % (p2, per_pos))

    # ---- 9. 活性探针必须真的驱动 P3.0 ----
    lp = re.search(r"void liveness_probe\(void\)\s*\{(.*)",
                   strip_comments(read(LED_C)), re.S)
    add("liveness_probe 存在", lp is not None)
    if lp:
        body = lp.group(1)
        add("liveness_probe 驱动 P30 与 P31", "P30" in body and "P31" in body)
        add("liveness_probe 是死循环（不返回）", "while (1)" in body)
    lv = re.search(r"#define\s+ESC_LIVENESS\s+(\d+)",
                   read(os.path.join(REPO, "app", "Inc", "boot_led.h")))
    add("ESC_LIVENESS 默认 0", bool(lv) and lv.group(1) == "0")

    # ---- 10. 时钟选择必须真的落到 IRC48M 且与 CPU_FREQUENCY_MHZ 一致 ----
    # 原实现使能了 IRC48M 却从没把它选成系统时钟（CLKSEL 的 MCK2SEL 停在
    # 复位值 00 = HIRC），也从没写过 CLKDIV，于是实际频率和 targets.h 声明的
    # 值差了将近 7 倍，而所有定时器预分频都按那个声明推算。
    periph_code = strip_comments(read(PERIPH))
    csc = re.search(r"void configSystemClock\(void\)\s*\{(.*?)\n\}",
                    periph_code, re.S)
    add("configSystemClock 里写了 CLKSEL", csc is not None and "CLKSEL =" in csc.group(1))
    add("configSystemClock 里写了 CLKDIV", csc is not None and "CLKDIV =" in csc.group(1))
    # 内部时钟锁定：全固件不得启用外部晶振，且必须显式关掉它
    allc = []
    for root, _, files in os.walk(os.path.join(REPO, "app")):
        if "Objects" in root or "Listings" in root:
            continue
        for f in files:
            if f.endswith((".c", ".h")):
                try:
                    allc.append(strip_comments(read(os.path.join(root, f))))
                except Exception:
                    pass
    src_all = "\n".join(allc)
    add("XOSCCR=0xC0 只在 configSystemClock 里出现（启动外部晶振）",
        len(re.findall(r"XOSCCR\s*=\s*0x[Cc]0", src_all)) == 1)
    add("configSystemClock 里 P_SW2=0x80（官方顺序：先开 XFR 再设时钟）",
        csc is not None and re.search(r"P_SW2\s*=\s*0x80", csc.group(1)) is not None)
    # 官方顺序是 P_SW2(=EAXFR) -> CKCON -> WTST -> XOSCCR。
    # 少了 EAXFR 就访问不了 0x7EFE.. 的 XFR，而 XOSCCR/CLKSEL/CLKDIV
    # 全部在 XFR 里 —— 顺序错了等于整个时钟配置被静默丢弃。
    if csc:
        seg = csc.group(1)
        ps = re.search(r"P_SW2\s*=\s*0x80", seg)
        xo = re.search(r"XOSCCR\s*=\s*0x[Cc]0", seg)
        add("EAXFR(P_SW2=0x80) 排在 XOSCCR 之前",
            bool(ps and xo and ps.start() < xo.start()),
            "P_SW2@%s vs XOSCCR@%s" % (ps.start() if ps else "-", xo.start() if xo else "-"))
    add("不再单独置 HSIOCK(会指向未配置的 PLL)",
        csc is not None and not re.search(r"CLKSEL\s*\|=\s*\(\s*1\s*<<\s*6", csc.group(1)))
    # CLKSEL 位域：B3-B2 = MCK2SEL[1:0]（主时钟源），B1-B0 = MCKSEL[1:0]。
    # 手册 8.6.4 的 IRC48M 范例给 0x0c，本板有 40MHz 晶振，官方
    # clock_init() 给 0x01 选外部晶振。写成 0x0c 会把主时钟切到本工程
    # 并未配置的内部振荡器上，表现为所有引脚恒定、与「固件没跑」无法区分。
    ckm = re.search(r"CLKSEL\s*=\s*0x([0-9a-fA-F]+)", csc.group(1)) if csc else None
    cv = int(ckm.group(1), 16) if ckm else None
    mck2 = (cv >> 2) & 3 if cv is not None else None
    mcks = cv & 3 if cv is not None else None
    add("CLKSEL=0x01（官方 clock_init：选外部晶振）", cv == 0x01,
        "0x%s -> MCK2SEL=%s MCKSEL=%s" % (ckm.group(1) if ckm else "?", mck2, mcks))
    add("不是手册 8.6.4 的 IRC48M 写法 0x0c", cv != 0x0c,
        "0x0c 会切到本板未配置的内部振荡器")
    add("configSystemClock 启动外部晶振 XOSCCR=0xC0",
        csc is not None and re.search(r"XOSCCR\s*=\s*0x[Cc]0", csc.group(1)) is not None)
    ckd = re.search(r"CLKDIV\s*=\s*0x([0-9a-fA-F]+)", csc.group(1)) if csc else None
    div = int(ckd.group(1), 16) if ckd else None
    add("CLKDIV=0（不分频 -> 40MHz）", div == 0, "CLKDIV=%s" % (div,))
    tgt = read(os.path.join(REPO, "app", "Inc", "targets.h"))
    freq = re.search(r"#define\s+CPU_FREQUENCY_MHZ\s+(\d+)", strip_comments(tgt))
    mhz = int(freq.group(1)) if freq else None
    # ⚠ 括号位置：曾写成 `48 // div if div else None`，而 div=0 时整个表达式
    #   取 None，导致「一致」这条自己判成不一致。div=0 表示不分频，
    #   实际频率就是 48 —— 条件表达式必须括在除法外面。
    actual = 40          # 外部晶振 40MHz，CLKDIV=0
    add("CPU_FREQUENCY_MHZ = 40（外部晶振）", mhz == actual,
        "宏=%s, 实际=%s" % (mhz, actual))

    # ---- 11. EAXFR 必须在任何 XFR 写之前置位 ----
    # gpio_mode_set() 写的 P3M0/P3M1/P3SR 都在 0x7EFE.. 的 XFR 空间。
    # EAXFR=0 时这些写被硬件丢弃，函数照样返回成功，引脚纹丝不动 ——
    # 没有编译告警、没有运行时错误，示波器上只有恒定电平。
    # EAXFR 就是 P_SW2^7（厂商头 stc8051u_32bit.h:268）。
    add("EAXFR = P_SW2^7（厂商头定义）",
        re.search(r"sbit\s+EAXFR\s*=\s*P_SW2\^7",
                  read(os.path.join(REPO, "app", "Mcu", "8051u", "Inc",
                                    "stc8051u_32bit.h"))) is not None)
    m_code = strip_comments(read(os.path.join(REPO, "app", "Src", "main.c")))
    mpos = m_code.find("EAXFR = 1")
    add("main() 里有 EAXFR = 1", mpos >= 0, "偏移 %d" % mpos)
    lpos = m_code.find("liveness_probe();")
    if mpos >= 0 and lpos >= 0:
        add("EAXFR = 1 排在 liveness_probe() 之前",
            mpos < lpos, "EAXFR@%d vs probe@%d" % (mpos, lpos))
    # P3M0/P3M1 是直接 SFR（0xB2/0xB3），但 P3PU=0x7EFE13、P3SR=0x7EFE23 在 XFR
    # 空间，所以 gpio_mode_set 仍然碰得到 XFR，EAXFR 必须先开。
    vhdr = read(os.path.join(REPO, "app", "Mcu", "8051u", "Inc", "stc8051u_32bit.h")).lower()
    add("gpio_mode_set 涉及的端口寄存器里确有 XFR 地址",
        "0x7efe13" in vhdr and "0x7efe23" in vhdr,
        "P3PU=0x7EFE13 / P3SR=0x7EFE23")

    # ---- 12. 阶段 LED 的代码不得依赖 Timer3 ----
    # boot_led_flash(1) 排在 initCorePeripherals() 之前，而 TMR3_Init() 在
    # initCorePeripherals() 里。此时 T4T3M 还是复位值 0000、TM3PS 未配，
    # delayMicros() 等不到 T3IF，第一次闪灯就卡死，LED 停在常亮。
    # 现场现象是「P3.1 有方波但 LED 不闪」——liveness_probe 走的是纯空转延时，
    # 唯一差别就是这个。已改成纯空转，必须锁住。
    bl = strip_comments(read(LED_C))
    add("boot_led 不调用 delayMicros（Timer3 那时还没配）",
        "delayMicros" not in bl, "找到 %d 处" % bl.count("delayMicros"))
    add("led_delay_ms 用纯空转延时",
        re.search(r"static void led_delay_ms\(uint16_t ms\)\s*\{[^}]*for\s*\(",
                  bl, re.S) is not None)
    ld = re.search(r"static void led_delay_unit\(void\)\s*\{(.*?)\n\}", bl, re.S)
    add("每个延时单位内喂狗", ld is not None and "RELOAD_WATCHDOG" in ld.group(1))
    # 单位长度必须 < 看门狗超时 9.8ms。100000 次空转实测 363ms -> 2000 次 ≈ 7.3ms
    if ld:
        ao = re.search(r"for \(a = 0; a < (\d+); a\+\+\)", ld.group(1))
        bo = re.search(r"for \(b = 0; b < (\d+); b\+\+\)", ld.group(1))
        if ao and bo:
            iters = int(ao.group(1)) * int(bo.group(1))
            est = iters * 363.0 / 100000.0
            add("延时单位 < 看门狗超时 9.8ms", est < 9.8,
                "%d 次空转 ≈ %.1fms" % (iters, est))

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
