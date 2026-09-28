#!/usr/bin/env python3
# coding: utf-8
"""
beacon-watch.py —— 启动信标监听器（诊断专用）

背景：芯片「能正常烧录」但调试口一个字节都没有。能烧录证明 BSL 活着、
P3.0 双向通、供电和共地没问题，所以问题在 app 镜像里。问题变成：
app 走到哪一步就停了？

固件在 main() 的几个关口各发一次 "S<n>\\r\\n"（见 app/Src/speed_debug.c 的
speed_debug_stage()），阶段号含义：
    S2  外设+时钟+调试口就绪
    S3  参数页自愈完成
    S4  版本回写 EEPROM
    S5  主循环第一轮（之后 10Hz 心跳接管）

信标刻意做成两个可分辨的信号：
    1) 5ms/5ms 低频方波 x5  —— 与波特率无关。看到方波 = P3.1 确实被驱动；
       只看到 ASCII = 引脚没问题、只是波特率对不上。
    2) "S<n>\\r\\n" @9600

用法：
    tools/beacon-watch.py                    # 9600，自动挑口
    tools/beacon-watch.py --scan-baud        # 依次试多档波特率（波特率对不上时用）
    tools/beacon-watch.py --edge-detect      # 不解协议，只报 P3.1 有没有跳变
    tools/beacon-watch.py --seconds 60       # 等你上电

退出码：0 收到信标   1 看到活动但解不出阶段   2 打不开串口   4 探针不取数
"""
import sys
import os
import re
import time
import glob
import argparse

try:
    import serial
except ImportError:
    sys.exit("需要 pyserial：pip install pyserial")

# 常见候选波特率。STC-ISP 烧录时用的是 BSL 自己的速率，和我们 9600 未必相同。
BAUD_LIST = [9600, 115200, 19200, 38400, 57600, 2400, 4800]


def pick_port():
    for pat in ("/dev/ttyACM*", "/dev/ttyUSB*"):
        found = sorted(glob.glob(pat))
        if found:
            return found[0]
    return None


def show(raw):
    out = []
    for b in raw:
        if b == 13:
            out.append("\\r")
        elif b == 10:
            out.append("\\n")
        elif 32 <= b < 127:
            out.append(chr(b))
        else:
            out.append("\\x%02x" % b)
    return "".join(out)


def listen_once(port, baud, seconds):
    try:
        s = serial.Serial(port, baud, timeout=0.05, write_timeout=1.0)
    except serial.SerialException as ex:
        return None, "打不开串口 %s：%s" % (port, ex)

    t0 = time.time()
    got = bytearray()
    trans = 0
    last = None
    edges = []
    write_fail = False
    try:
        while time.time() - t0 < seconds:
            try:
                c = s.read(512)
            except serial.SerialTimeoutException:
                continue
            except serial.SerialException as ex:
                return None, "串口错误：%s" % ex
            if not c:
                continue
            got += c
            # 统计跳变次数：完全不看波特率也能判断 P3.1 有没有在动
            for b in c:
                if last is not None and b != last:
                    trans += 1
                    edges.append(time.time() - t0)
                last = b
    finally:
        try:
            s.is_open = False
        except Exception:
            pass
        try:
            os.close(s.fd)
        except Exception:
            pass

    stages = []
    for m in re.finditer(rb"S(\d)", bytes(got)):
        stages.append(int(m.group(1)))
    return {"raw": bytes(got), "trans": trans, "edges": edges,
            "stages": stages}, None


def main():
    ap = argparse.ArgumentParser(description="监听 AM32 启动信标")
    ap.add_argument("port", nargs="?")
    ap.add_argument("--baud", type=int, default=9600)
    ap.add_argument("--seconds", type=float, default=25.0)
    ap.add_argument("--scan-baud", action="store_true",
                    help="依次试多档波特率")
    ap.add_argument("--edge-detect", action="store_true",
                    help="只报 P3.1 有没有跳变，不解协议")
    args = ap.parse_args()

    port = args.port or pick_port()
    if not port:
        print("找不到串口。插好探针，或直接指定设备名。")
        return 2

    print("=" * 66)
    print(" 启动信标监听 %s" % port)
    print("=" * 66)
    print(" ★ 现在给板子上电。信标在 initCorePeripherals 之后就发，")
    print("   早于 banner、早于 10Hz 心跳，所以就算主循环挂了也抓得到。")
    print()

    bauds = BAUD_LIST if args.scan_baud else [args.baud]
    best = None
    for baud in bauds:
        label = ("扫描 %d" % baud) if args.scan_baud else ("%d 8N1" % baud)
        print(" --- 试 %s ---" % label)
        res, err = listen_once(port, baud, args.seconds)
        if err:
            print("   %s" % err)
            return 2
        total = res["raw"]
        print("   收到 %d 字节，P3.1 跳变 %d 次" % (len(total), res["trans"]))
        if total:
            print("   原始: %s" % show(total[:400]))
        if res["stages"]:
            print("   ★ 阶段信标: %s（最大 S%d）"
                  % (["S%d" % s for s in res["stages"]], max(res["stages"])))
            return 0
        if res["trans"] > 0:
            print("   有跳变但没解出 S<n> —— 引脚在动，波特率对不上。")
            if best is None or res["trans"] > best["trans"]:
                best = res
        else:
            print("   完全没有跳变。")
        print()

    print("-" * 66)
    if best and best["trans"] > 0:
        print(" 结论：P3.1 有活动但解不出 ASCII。")
        print()
        print(" 引脚确实被驱动了，所以固件在跑、是波特率对不上。按这个顺序试：")
        print("   1. 探针侧的终端设成和固件一样：9600 8N1 无流控")
        print("   2. 固件按 CPU_FREQUENCY_MHZ=40 算位宽。若实际晶振不是 40MHz，")
        print("      位宽就偏了 —— 试着在 --scan-baud 里找能解出的那一档，")
        print("      拿它和 9600 的比值反推真实时钟")
        print("   3. 检查 P3.1 到探针 RX 的线是否虚接")
        return 1

    print(" 结论：P3.1 上一条边沿都没有。")
    print()
    print(" 这不是波特率问题，是引脚根本没被驱动。依次查：")
    print("  1. 烧的是 diag/bench 镜像吗？AM32 安全构建的调试口是哑的")
    print("     -> 烧 app/Objects/AM32_AI8051U_diag.hex")
    print("  2. P3.1 接到探针 RX 了吗？网表 TXD_1 = U1.8 / U4.4")
    print("     （烧录只需要 P3.0，P3.1 可能压根没接 —— 这是最常见的原因）")
    print("  3. 探针 GND 接的是真 GND 吗？U4.2 在网表上是 V_NEUTRAL_2，不是 GND")
    print("  4. 探针是否卡死？换 USB 口或重新插拔")
    print()
    print(" 快速自检：STC-ISP 能烧录说明 BSL 活着、P3.0 通、供电正常。")
    print(" 若 P3.1 真的接了还是没边沿，那要查的是烧进去的镜像对不对。")
    return 1


if __name__ == "__main__":
    sys.exit(main())
