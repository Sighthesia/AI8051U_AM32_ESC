#!/usr/bin/env python3
# coding: utf-8
"""
listen-debug-port.py —— 监听 P3.0/P3.1 调试台并持续保存输出

为什么需要它：banner 只在上电复位那一下打一次。想抓住它，就必须有人在
复位前就开始听。单独跑这个脚本、再手动去断电上电，窗口很容易错过。

用法：
    tools/listen-debug-port.py                    # 9600 8N1，自动挑串口
    tools/listen-debug-port.py /dev/ttyACM0
    tools/listen-debug-port.py --seconds 60       # 抓够时间就自己退
    tools/listen-debug-port.py --send '?'          # 边听边发命令

它只做一件事：把收到的字节原样打印并落到 /tmp/esc-debug-port.log。
判定完全交给人看，脚本不做任何协议解析 —— 出问题时要能看原始字节。
"""
import sys
import os
import time
import glob
import argparse

try:
    import serial
except ImportError:
    sys.exit("需要 pyserial：pip install pyserial")

BAUD = 9600
LOG = "/tmp/esc-debug-port.log"


def pick_port():
    for pat in ("/dev/ttyACM*", "/dev/ttyUSB*"):
        found = sorted(glob.glob(pat))
        if found:
            return found[0]
    return None


def main():
    ap = argparse.ArgumentParser(
        description="监听 P3.0/P3.1 调试台，原始字节落盘")
    ap.add_argument("port", nargs="?", help="串口设备，默认自动挑")
    ap.add_argument("--baud", type=int, default=BAUD)
    ap.add_argument("--seconds", type=float, default=60.0,
                    help="监听时长，到点自动退出")
    ap.add_argument("--send", action="append", default=[],
                    help="开始监听后立刻发一条命令，可重复")
    ap.add_argument("--log", default=LOG, help="原始字节保存路径")
    args = ap.parse_args()

    port = args.port or pick_port()
    if not port:
        print("找不到串口。插好探针，或直接指定设备名。")
        return 2

    print("=" * 66)
    print(" 监听 %s @ %d 8N1  —— P3.0(RX) / P3.1(TX)" % (port, args.baud))
    print("=" * 66)
    print()
    print(" ★ 现在断电再上电。banner 只在复位那一下出现，晚一步就抓不到了。")
    print()
    print(" 原始字节会同时写到 %s" % args.log)
    print(" 看到输出直接对照下面这些判读：")
    print("   AM32 v2.21 ...  -> 固件在跑、时钟对。接着可以直接发 ? 和 param")
    print("   一个字节都没有    -> 固件没跑起来，或 P3.1/P3.0 接线问题")
    print()

    log = open(args.log, "wb", buffering=0)
    total = 0
    try:
        s = serial.Serial(port, args.baud, timeout=0.2, write_timeout=1.0)
    except serial.SerialException as ex:
        print("打不开串口 %s：%s" % (port, ex))
        return 2

    try:
        for cmd in args.send:
            s.write(cmd.encode() if isinstance(cmd, str) else cmd)
            s.flush()
            print("   已发送: %r" % cmd)

        t0 = time.time()
        while time.time() - t0 < args.seconds:
            try:
                chunk = s.read(256)
            except serial.SerialException as ex:
                print("\n[串口错误] %s" % ex)
                break
            if not chunk:
                continue
            total += len(chunk)
            log.write(chunk)
            for b in chunk:
                ch = chr(b)
                sys.stdout.write(ch if 32 <= b < 127 else ".")
            sys.stdout.flush()
        print()
        print("-" * 66)
        if total == 0:
            print(" 整个窗口 %d 秒收到 0 字节。" % args.seconds)
            print(" 先确认：")
            print("   1. 烧的是 diag 变体（banner 只在 ESC_DEBUG_CONSOLE=1 时才有）")
            print("      -> tools/build-app.sh diag 后烧 AM32_AI8051U_diag.hex")
            print("   2. 探针 TX 接 P3.0、RX 接 P3.1（不是反过来）")
            print("   3. 3.3GND 共地")
            print("   4. 上电时探针和板子同时上电，或先接好线再上电")
        else:
            print(" 共收到 %d 字节，已存 %s" % (total, args.log))
    finally:
        try:
            s.is_open = False
        except Exception:
            pass
        try:
            os.close(s.fd)
        except Exception:
            pass
        log.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
