#!/usr/bin/env python3
# coding: utf-8
"""
bootloader-listen.py —— 监听 AM32 Bootloader 在 P1.6 上的串口输出

用途：确认刚烧进去的 bootloader 到底有没有跑起来。

这一步同时验证三件事，任何一件坏了输出就不对：

  1. 能不能跑（32 位 / C251 模式是否生效）
     stcgal 没有「启用 32 位模式」这个类保险丝选项，所以这颗片子的
     C251 镜像能不能执行，只有实测才知道。若芯片停在 8 位模式，
     这里会完全收不到字节。

  2. 时钟对不对（片内 IRC 校准是否正确）
     bootloader 的串口是**软件位翻**的（不是硬件 UART），
     波特率由 CPU 频率和定时器直接算出来。
     所以如果片内 IRC 被校准到了错误的频率，19200 波特率就是错的，
     收到的是乱码或干脆超时。这一条同时验证了 stcgal 写进类保险丝的
     IRC 校准值（实测应为 47.986 MHz）是否真的生效。

  3. P1.6 是不是对的脚、单线收发切换是否正常

前置条件：
  - bootloader 必须以 BOOTLOADER_TEST_STRING 编译（见 --help 的说明）
  - 探针的 UART 要接在 **P1.6**（不是 ISP 用的 P3.0），并且共地
  - 板子已上电

用法:
    tools/bootloader-listen.py                # 自动挑串口，19200 8N1
    tools/bootloader-listen.py /dev/ttyACM0
    tools/bootloader-listen.py /dev/ttyACM0 --seconds 20
"""

import sys
import time
import glob
import argparse

try:
    import serial
except ImportError:
    sys.exit("需要 pyserial：pip install pyserial")

BAUD = 19200          # bootloader/MCU/.../main.c: #define BAUDRATE 19200
EXPECT = b"HELLO_WORLD"

OK = "\033[1;32mOK\033[0m"
BAD = "\033[1;31mFAIL\033[0m"
WARN = "\033[1;33mWARN\033[0m"


def decode(b):
    """尽力把收到的字节解成可读文本，同时保留原始字节用于判断。"""
    try:
        return b.decode("ascii")
    except UnicodeDecodeError:
        return None


def main():
    ap = argparse.ArgumentParser(
        description="监听 AM32 Bootloader 在 P1.6 上的输出",
        epilog="""
启用测试输出的方法：
  1. 编辑 bootloader/bootloader/main.c，把第 25 行的
        //#define BOOTLOADER_TEST_STRING
     改成
        #define BOOTLOADER_TEST_STRING
  2. 重新构建 bootloader
  3. 用 tools/flash-bootloader.sh 烧录（PROTO=stc8d）
  4. 把探针 UART 改接到 P1.6（不是 P3.0），共地，上电
  5. 跑本脚本
  6. 验证完记得把第 25 行改回注释状态
""",
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("port", nargs="?", default=None)
    ap.add_argument("--seconds", type=int, default=15,
                    help="监听时长（默认 15 秒）")
    ap.add_argument("--baud", type=int, default=BAUD,
                    help="波特率（默认 %d）" % BAUD)
    args = ap.parse_args()

    port = args.port
    if port is None:
        cands = sorted(glob.glob("/dev/ttyACM*") + glob.glob("/dev/ttyUSB*"))
        if not cands:
            print("  没有串口设备")
            return 1
        port = cands[0]

    print("\033[1;36m===== 监听 %s @ %d 8N1 =====\033[0m" % (port, args.baud))
    print("  bootloader 的串口是软件位翻的，所以这里波特率必须严格对。")
    print("  探针要接 P1.6（不是 ISP 用的 P3.0），并与板子共地。")
    print("  监听 %d 秒...\n" % args.seconds)

    try:
        s = serial.Serial(port=port, timeout=0.2)
    except Exception as e:
        print("  %s 无法打开 %s: %s" % (BAD, port, e))
        return 1

    s.baudrate = args.baud          # 单独设置，规避部分 CH340 驱动的旧内核 bug
    s.parity = serial.PARITY_NONE
    s.stopbits = serial.STOPBITS_ONE
    s.bytesize = serial.EIGHTBITS

    got = b""
    deadline = time.time() + args.seconds
    s.reset_input_buffer()
    while time.time() < deadline:
        if s.in_waiting:
            got += s.read(s.in_waiting)
            text = decode(got)
            if text:
                sys.stdout.write("\r  已收 %d 字节: %s" % (len(got), text[-90:]))
            else:
                sys.stdout.write("\r  已收 %d 字节（含非 ASCII）" % len(got))
            sys.stdout.flush()
        time.sleep(0.05)
    s.close()

    print("\n")
    if not got:
        print("  %s 一个字节都没收到" % BAD)
        print("""
  按可能性排查：

   1. 探针没接 P1.6
      ISP 用的脚是 P3.0/P3.1，bootloader 走的是 P1.6 单线。
      这两个完全不同，别接错。

   2. bootloader 没以 BOOTLOADER_TEST_STRING 编译
      不带这个宏时，bootloader 启动后是静默等 AM32 命令的，
      不会主动发任何东西。先确认 main.c 第 25 行的宏已打开并重新烧录。

   3. C251（32 位）镜像没跑起来
      这是本移植已知未解的风险：stcgal 的选项表里没有「启用 32 位模式」
      这一位，所以没法通过命令行设置。若芯片停在 8 位模式，
      C251 编译的镜像就不会执行 —— 表现就是这里完全静默。
      这一项只能用 Windows 的 STC-ISP 勾一次「32 位」来确认/设置。

   4. 时钟不对导致波特率错
      正常情况校准后应是 47.986 MHz，误差 0.03%%。
      若片内 IRC 被写成了别的值，位翻出来的 19200 就是错的，
      表现是收到乱码（本脚本会显示「含非 ASCII」）或超时。
""")
        return 1

    text = decode(got)
    print("  共收到 %d 字节" % len(got))
    if text is None:
        print("  %s 含非 ASCII 字节，是乱码" % BAD)
        print("      hexdump（前 64 字节）:")
        for i in range(0, min(len(got), 64), 16):
            c = got[i:i + 16]
            print("        %04X  %-47s  |%s|" % (
                i, " ".join("%02X" % b for b in c),
                "".join(chr(b) if 32 <= b < 127 else "." for b in c)))
        print("""
      乱码而不是完全静默，说明 bootloader **在跑**，但波特率不对。
      最可能的原因：片内 IRC 校准值与固件假设的频率不一致。
      bootloader 的位翻时基来自 CPU_FREQUENCY_MHZ（40，即 48MHz IRC
      经 MCLKOCR=0x01 分频），若实际频率不是 48MHz，19200 就会偏。
      试着用不同波特率听一遍，找到能解出 HELLO_WORLD 的那个值，
      就能反推实际频率。
""")
        return 1

    if EXPECT in got:
        n = got.count(EXPECT)
        print("  %s 收到 %s，共 %d 次" % (OK, EXPECT.decode(), n))
        print("""
  三项全部通过：
    - bootloader 能执行            -> C251 / 32 位模式生效
    - 19200 波特率正确            -> 片内 IRC 校准值生效（应约 47.986 MHz）
    - P1.6 单线收发正常

  下一步：
    1. 把 main.c 第 25 行的 BOOTLOADER_TEST_STRING 改回注释，重新构建并烧录
       （带测试输出的 bootloader 不会响应 AM32 协议）
    2. 用 Esc Configurator 通过控制串口刷固件
""")
        return 0

    print("  %s 收到可读文本但不是 %s：" % (WARN, EXPECT.decode()))
    print("      内容: %r" % text[:200])
    print("""
      可读但内容不对，说明线路和波特率大体通了，bootloader 在跑，
      但发出的不是 HELLO_WORLD。
      最可能：烧进去的 bootloader 没有打开 BOOTLOADER_TEST_STRING 宏，
      而是在等 AM32 命令 —— 这种情况下它本来就不该主动发东西。
      确认 main.c 第 25 行并重新烧录。
""")
    return 1


if __name__ == "__main__":
    sys.exit(main())
