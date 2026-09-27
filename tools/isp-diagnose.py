#!/usr/bin/env python3
# coding: utf-8
"""
isp-diagnose.py —— STC 串口 ISP 握手失败的分层诊断

用途：区分「探针 CDC 不通」「电平/接线不对」「芯片根本不进 BSL」三种情况，
避免在黑箱里反复断电试。

用法：
    tools/isp-diagnose.py                    # 自动挑串口
    tools/isp-diagnose.py /dev/ttyACM0       # 指定串口
    tools/isp-diagnose.py /dev/ttyACM0 --loopback
        要求：先把探针 UART 的 TX 和 RX 短接在一起，再跑这个。

分层逻辑（每一层不通过就停在那里，问题就在那一层）：
    L1  串口设备存在、可读写
    L2  CDC 通道本身能收发（loopback 模式验证）
    L3  端口配置能否真正下发到硬件（set line coding 无异常）
    L4  发同步字节，能否收到任何响应（哪怕是乱码/垃圾）
    L5  响应是否是合法的 STC BSL 应答包

本工具只读，不擦除、不写入芯片任何内容。
"""

import sys
import time
import argparse

try:
    import serial
except ImportError:
    sys.exit("需要 pyserial：pip install pyserial")


OK = "\033[1;32mOK\033[0m"
BAD = "\033[1;31mFAIL\033[0m"
WARN = "\033[1;33mWARN\033[0m"


def hdr(n, title):
    print("\n\033[1;36m===== L%d  %s =====\033[0m" % (n, title))


def check(n, title):
    hdr(n, title)


def hexdump(b, limit=64):
    b = b[:limit]
    if not b:
        return "(空)"
    out = []
    for i in range(0, len(b), 16):
        chunk = b[i:i + 16]
        h = " ".join("%02X" % c for c in chunk)
        a = "".join(chr(c) if 32 <= c < 127 else "." for c in chunk)
        out.append("      %04X  %-47s  |%s|" % (i, h, a))
    return "\n".join(out)


# STC BSL 握手用的同步字符（stcgal StcBaseProtocol.pulse 默认值）
SYNC = b"\x7f"


def try_port(port, baud):
    """在给定波特率下尝试握手，返回 (收到的字节, 备注)"""
    s = serial.Serial(port=port, timeout=0.2, interCharTimeout=0.2)
    try:
        # CH340 在旧内核有已知问题：波特率必须单独设置
        s.baudrate = baud
        s.parity = serial.PARITY_NONE
        s.stopbits = serial.STOPBITS_ONE
        s.bytesize = serial.EIGHTBITS
        time.sleep(0.05)
        s.reset_input_buffer()
        s.reset_output_buffer()

        # STC BSL 靠上电复位后收到的同步字节来判定是否有人在下载。
        # 这里连发 2 秒，覆盖上电瞬间的采样窗口。
        deadline = time.time() + 2.0
        got = b""
        while time.time() < deadline:
            s.write(SYNC)
            s.flush()
            time.sleep(0.03)
            if s.in_waiting:
                got += s.read(s.in_waiting)
                if len(got) > 256:
                    break
        return got, "握手波特率 %d" % baud
    finally:
        s.close()


def main():
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument("port", nargs="?", default=None)
    ap.add_argument("--loopback", action="store_true",
                    help="环回模式：要求先短接探针 TX/RX，验证 CDC 通道本身")
    ap.add_argument("--baud", type=int, default=None, help="只试这个波特率")
    args = ap.parse_args()

    # ---------------- L1 ----------------
    check(1, "串口设备")
    port = args.port
    if port is None:
        import glob
        cands = sorted(glob.glob("/dev/ttyACM*") + glob.glob("/dev/ttyUSB*"))
        if not cands:
            print("  %s 没有任何 /dev/ttyACM* 或 /dev/ttyUSB*" % BAD)
            print("      探针没插好，或 udev 没建节点。")
            return 1
        port = cands[0]
        print("  自动选中 %s" % port)
    try:
        s = serial.Serial(port=port, timeout=0.2)
        s.close()
        print("  %s %s 可打开" % (OK, port))
    except Exception as e:
        print("  %s 无法打开 %s: %s" % (BAD, port, e))
        print("      权限问题加进 dialout 组：sudo usermod -aG dialout $USER")
        return 1

    # ---------------- L2 ----------------
    check(2, "CDC 通道自检（环回）")
    if args.loopback:
        s = serial.Serial(port=port, timeout=0.5, interCharTimeout=0.5)
        s.baudrate = 115200
        try:
            s.reset_input_buffer()
            s.write(b"STC-DIAG-LOOPBACK-TEST")
            s.flush()
            time.sleep(0.3)
            back = s.read(256)
            if back:
                print("  %s 环回成功，收回 %d 字节" % (OK, len(back)))
                print(hexdump(back))
                print("      -> CDC 通道和探针固件都是好的，问题在接线/电平/芯片侧。")
            else:
                print("  %s 环回失败：一个字节都没回来" % BAD)
                print("      -> 探针的 CDC 没有真的桥接到你接的引脚，")
                print("         或者 TX/RX 没短接。先确认短接，再换探针上的 UART 针脚。")
                return 1
        finally:
            s.close()
    else:
        print("  %s 跳过（未加 --loopback）" % WARN)
        print("      强烈建议先做环回自检，能立刻排除「探针 CDC 不通」这一大类原因。")
        print("      做法：断电，把探针 UART 的 TX 和 RX 短接，然后跑：")
        print("            tools/isp-diagnose.py %s --loopback" % port)

    # ---------------- L3 ----------------
    check(3, "端口配置下发")
    s = serial.Serial(port=port, timeout=0.5)
    try:
        s.baudrate = 115200
        s.dtr = False
        s.rts = False
        time.sleep(0.1)
        print("  %s 8N1 可下发；DTR/RTS 已置低" % OK)
        print("      注意：STC BSL 不看 DTR/RTS，它只看 UART 上收没收到同步字节。")
        print("      所以「无反应」和 DTR 无关，排查时不必在这上面花时间。")
    except Exception as e:
        print("  %s 配置下发异常: %s" % (BAD, e))
        print("      某些 CDC 实现不支持改波特率，这会让 stcgal 的握手波特率退化为默认值。")
    finally:
        s.close()

    # ---------------- L4/L5 ----------------
    check(4, "同步字节应答扫描（这一步需要你上电）")
    print("""
  下面的扫描需要板子上电才能抓到应答。程序会依次发同步字节，
  一旦你在窗口里看到 "上电！"，就在 2 秒内给板子断电再上电。
""")
    try:
        input("  按回车开始扫描（板子当前可以不通电）... ")
    except EOFError:
        print("  （无交互输入，直接开始）")

    bauds = [args.baud] if args.baud else [2400, 1200, 4800, 9600, 115200]
    any_bytes = False
    for baud in bauds:
        print("\n  正在扫 %d baud ..." % baud, flush=True)
        got, _ = try_port(port, baud)
        if got:
            any_bytes = True
            print("    %s 收到 %d 字节" % (OK, len(got)))
            print(hexdump(got))

            # ---------------- L5 ----------------
            check(5, "应答包合法性")
            if got[:1] == b"\x06" or got[-1:] == b"\x06":
                print("  %s 首/尾有 0x06 帧结束标记，形态像 STC BSL 应答" % OK)
                print("      型号 magic 在应答包第 21-22 字节（0-based 20-21）：")
                if len(got) >= 22:
                    m = (got[20] << 8) | got[21]
                    print("        magic = 0x%04X  %s" %
                          (m, "应为 0x78B4（AI8051U-34K64）" if m == 0x78B4
                             else "不是 AI8051U，请核对芯片型号"))
                else:
                    print("        收到的字节不够 22 个，无法取 magic")
                print("\n  -> 线路是通的。回到 tools/flash-bootloader.sh 继续。")
                return 0
            else:
                print("  %s 收到了字节，但没有 0x06 帧结束标记" % WARN)
                print("      说明线路上有噪声在流动，不是干净的 BSL 应答。")
                print("      优先怀疑：波特率不对、地没共、TX/RX 接反、或串了错误的针脚。")
    if not any_bytes:
        print("\n  %s 所有波特率都没有收到任何字节" % BAD)
        print("""
  按这个顺序排查（前面的可能性最大）：

   1. 探针的 CDC 到底桥到哪个引脚
      很多 CMSIS-DAP 的 CDC 并不接 UART 排针，而是接到 SWDIO/SWCLK 当调试输出。
      先跑 --loopback 验证：短接探针 TX/RX，能收回自己发的字节才算这条路存在。

   2. 电平（本板最可能的原因）
      板上 U1 的 VCC 接到 5V 网络，而 CMSIS-DAP 的 UART 通常是 3.3V CMOS。
      5V 供电的 8051 输入高电平阈值常在 0.7*VCC ≈ 3.5V 附近，
      3.3V 很可能刚好够不到门槛 —— 于是 MCU 侧像是「完全没听见」。
      验证：把 TX 那一根的 1k 电阻换成一个 LED + 1k 接 GND，
            上电时应该看到闪亮；不闪就是 MCU 侧根本没收到（那就换 5V 档的 USB-TTL）。
      稳妥解法：换一个 5V 电平的 USB-TTL（CH341A / PL2303 的 5V 档），
            或用两个电阻做分压把 3.3V 抬到 5V。

   3. TX/RX 接反
      探针 TX 要接板子 P3.0(RXD_1, U4.3)，探针 RX 接 P3.1(TXD_1, U4.4)。
      交叉接反时，MCU 收不到同步字节，就只会单向静默。

   4. 共地
      探针 GND 必须接 U4.2。USB 屏蔽壳接了地不等于信号地接了。

   5. 上电时序
      扫描开始后再断电上电。若上电时探针还没准备好，同样是静默。
      可以在 STC-ISP 里改用「下次使用 HID 接口进行 ISP 下载」绕开时序问题。

   6. 芯片的 BSL 触发引脚
      若这颗芯片的 bsl_pindetect 选项是打开的，
      BSL 只在某个引脚被拉低时才启动。空白新片默认是关的，一般不用管；
      但如果这颗片子之前刷过别的固件，就需要在 STC-ISP 里确认该选项。
""")
    return 1


if __name__ == "__main__":
    sys.exit(main())
