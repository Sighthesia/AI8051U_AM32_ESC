#!/usr/bin/env python3
# coding: utf-8
"""
poll-debug-port.py —— 上电时持续敲 P3.0/P3.1 的调试台

为什么不用 listen-debug-port.py：banner 只在上电复位那一下打一次，9600 波特率
下窗口只有几十毫秒，手动上电很难抓住。这里改成「反复问状态」——
`?` 是无状态查询，发一百遍无害，一旦固件跑起来就一定有一遍被回上。

用法：
    tools/poll-debug-port.py                        # 9600 8N1，持续问
    tools/poll-debug-port.py --seconds 120          # 问两分钟
    tools/poll-debug-port.py --command param        # 改问 param
    tools/poll-debug-port.py --command 'spin 0'    # 也可以问别的

前提：烧 diag 或 bench 变体（ESC_DEBUG_CONSOLE=1）。
safe 变体的 P3.0/P3.1 是哑的，问一百遍也不会有回包。

接线：探针 TX -> P3.0（板子收），探针 RX -> P3.1（板子发），共地。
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
LOG = "/tmp/esc-debug-port-poll.log"


def pick_port():
    for pat in ("/dev/ttyACM*", "/dev/ttyUSB*"):
        found = sorted(glob.glob(pat))
        if found:
            return found[0]
    return None


def show(raw):
    """把回包按可读形式显示，控制字符转义。"""
    out = []
    for b in raw:
        if b == 13:
            out.append("\\r")
        elif b == 10:
            out.append("\\n")
        elif b == 9:
            out.append("\\t")
        elif 32 <= b < 127:
            out.append(chr(b))
        else:
            out.append("\\x%02x" % b)
    return "".join(out)


def main():
    ap = argparse.ArgumentParser(description="持续敲 P3.0/P3.1 调试台直到有回包")
    ap.add_argument("port", nargs="?", help="串口设备，默认自动挑")
    ap.add_argument("--baud", type=int, default=BAUD)
    ap.add_argument("--seconds", type=float, default=90.0,
                    help="总共问多久")
    ap.add_argument("--period", type=float, default=0.25,
                    help="两次提问之间的间隔秒数")
    ap.add_argument("--command", default="?",
                    help="要敲的命令，默认 ?")
    ap.add_argument("--log", default=LOG)
    args = ap.parse_args()

    port = args.port or pick_port()
    if not port:
        print("找不到串口。插好探针，或直接指定设备名。")
        return 2

    cmd = args.command.encode() + b"\n"

    print("=" * 66)
    print(" 持续敲 %s @ %d 8N1   命令 %r" % (port, args.baud, args.command))
    print("=" * 66)
    print(" 现在上电。固件一跑起来就会回，第一次回包立刻打印并停止。")
    print(" 收到也不一定立刻停，会再看一眼有没有第二段，免得只截到半行。")
    print(" 原始字节存 %s" % args.log)
    print()

    log = open(args.log, "wb", buffering=0)
    total = 0
    got_at = None
    try:
        s = serial.Serial(port, args.baud, timeout=0.05, write_timeout=1.0)
    except serial.SerialException as ex:
        print("打不开串口 %s：%s" % (port, ex))
        return 2

    try:
        t0 = time.time()
        next_ask = 0.0
        n = 0
        write_fail = 0
        while time.time() - t0 < args.seconds:
            now = time.time() - t0
            if now >= next_ask:
                # 写失败必须报出来，不能吞。早先的版本 except 掉异常，
                # 结果探针挂死时每次 write 都在 write_timeout 处抛
                # SerialTimeoutException，计数器从未加，最后报成
                # 「问了 0 次」——看起来像板子没响应，实际是 USB 链路断了。
                try:
                    s.reset_input_buffer()
                    s.write(cmd)
                    s.flush()
                    n += 1
                    if n == 1:
                        print(" 已发出第 1 次提问（%r），等待回包..." % args.command)
                except serial.SerialTimeoutException:
                    write_fail += 1
                    if write_fail == 1:
                        print("\n[写入超时] 探针没有取走数据 —— USB 链路问题，不是固件问题。")
                        print("  现象与 esc-status.py 退出码 4 相同。")
                        print("  处置：拔掉探针 USB 再插回去（它需要物理重置才能恢复），")
                        print("        顺便把探针 VCC 与板子 5V 断开，只靠 USB 供电。")
                        print("  不影响板子，也没有别的办法从主机侧重置它。")
                except serial.SerialException as ex:
                    print("\n[串口错误] %s" % ex)
                    break
                next_ask = now + args.period

            try:
                chunk = s.read(256)
            except serial.SerialException as ex:
                print("\n[串口错误] %s" % ex)
                break
            if not chunk:
                continue
            total += len(chunk)
            log.write(chunk)
            if got_at is None:
                got_at = time.time()
                print("\n>>> 收到第 %d 次提问的回应（开电后 %.1f 秒）"
                      % (n, got_at - t0))
            print("  <<< %s" % show(chunk))
            sys.stdout.flush()

        print()
        print("-" * 66)
        if write_fail:
            print(" 写入失败 %d 次，探针没有取走数据。" % write_fail)
            print(" 这不是固件的问题 —— USB 链路断了，本轮结果无法说明板子状态。")
            print(" 拔掉探针 USB 重新插入后再跑一次。")
        elif total == 0:
            print(" 问了 %d 次，%d 秒内一个字节都没回。" % (n, args.seconds))
            print()
            print(" 写入是通的，所以 USB 链路没问题，板子确实没回话。依次排查：")
            print("  1. 烧的是 diag 变体吗？safe 的 P3.0/P3.1 是哑的")
            print("     -> tools/build-app.sh diag 后烧 AM32_AI8051U_diag.hex")
            print("  2. 接线方向：探针 TX->P3.0(收)，探针 RX->P3.1(发)")
            print("     接反了就收不到任何东西。")
            print("  3. 共地接对了吗？U4.2 在网表上是 V_NEUTRAL_2")
            print("     （两路功率地的桥接点），不是 GND。要接真正的 GND")
            print("     网络，比如 U1.49 / U2.18 那一组。")
            print("  4. 板子真的上电了吗？用万用表量 U1.49 对 GND，确认 5V 在。")
            print("  5. 网表上 P3.0/P3.1 只有 U4.3/U4.4 两个连接点（RXD_1/TXD_1），")
            print("     没有别的负载，理论上应该是空闲的。")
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
