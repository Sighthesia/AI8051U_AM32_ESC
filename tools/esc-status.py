#!/usr/bin/env python3
# coding: utf-8
"""
esc-status.py —— 在功率级关闭的状态下证明固件在正常跑

背景
----
app/Inc/targets.h 的 ESC_POWER_STAGE_ENABLE 目前是 0，功率级被编译期锁死，
DRV8320 永远不会使能，电机不可能转。所以「电机不转」这件事本身提供不了
任何信息 —— 台架 bring-up 阶段必须换别的手段判断固件是否健康。

这个工具走控制串口（P1.6 RX / P1.7 TX，115200 8N1）发一帧 STATUS，
固件在主循环里回一帧。一帧合法回包就能同时证明五件事：

  1. C251（32 位）镜像确实在执行
     这是至今唯一没有验证过的一层。写进 flash 成功给不出任何证据，
     只有「代码真的跑起来并产生了符合协议约定的输出」才算。

  2. 时钟正确
     回包能按 115200 被解出来，说明 UART 波特率发生器算对了，
     也就是 CPU 频率和定时器分频都对。反过来，片内 IRC 校准没生效
     的话这里必然是乱码或超时。

  3. UART1 重映射生效
     固件要靠 P_SW1 |= 0x80 把 UART1 从 P3.0/P3.1 换到 P1.6/P1.7。
     能通信即证明重映射成功。

  4. 主循环在跑，而且跑到了 esc_control_poll()
     回包是在主循环里发出的，不是中断。收不到就是主循环卡死或没走到。

  5. CRC16 运算和 milliseconds 计时正常
     两者都在回包路径上。

另外 STATUS 帧的 value 位 2 直接回显 ESC_POWER_STAGE_ENABLE，
所以这个工具还能自证芯片里烧的是哪个构建，不用去猜。

它不能证明的：EEPROM 参数是否正确（STATUS 帧不携带参数），
外设初始化是否完整（ADC / 比较器 / PWM）。那部分靠调试口的开机
banner 覆盖。

协议（app/Src/esc_protocol.c）
------------------------------
    A5 5A <addr> <cmd> <value_hi> <value_lo> <crc_hi> <crc_lo>

  CRC = CRC16/CCITT-FALSE：初值 0xFFFF，多项式 0x1021，不反转，
  不异或输出，覆盖前 6 字节。

  STATUS 回包的 value：
      bit 0      armed
      bit 1      running
      bit 2      ESC_POWER_STAGE_ENABLE（编译期常量回显）
      bit 8..15  faults（1=驱动 2=超时 4=收帧）

用法
----
    tools/esc-status.py                          # 自动挑串口
    tools/esc-status.py /dev/ttyACM0
    tools/esc-status.py /dev/ttyACM0 --watch     # 持续轮询，证明主循环一直活着
    tools/esc-status.py --expect-power-stage 1   # 断言固件是放开功率级的构建

退出码：0 = 收到合法回包；1 = 没收到或回包不合法；2 = 用法/串口错误。
可以直接当 CI 式的 bring-up 闸门用。
"""

import sys
import time
import glob
import argparse

try:
    import serial
except ImportError:
    sys.exit("需要 pyserial：pip install pyserial")

BAUD = 115200           # app/Inc/targets.h: #define BAUD_RATE 115200UL
FRAME_SIZE = 8
CMD_STATUS = 0x83       # app/Inc/esc_protocol.h

# app/Src/esc_control.c 里的 esc_protocol_trip() 位定义
FAULT_NAMES = {1: "DRIVER", 2: "TIMEOUT", 4: "RX"}


def esc_crc(data):
    """CRC16/CCITT-FALSE，与 stcgal 无关，见 esc_crc() in esc_protocol.c"""
    crc = 0xFFFF
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def build_frame(address, command, value):
    f = bytearray([0xA5, 0x5A, address, command, (value >> 8) & 0xFF, value & 0xFF])
    crc = esc_crc(f)
    f += bytes([(crc >> 8) & 0xFF, crc & 0xFF])
    return bytes(f)


def decode_status(frame):
    """解一帧 STATUS。返回 (ok, 说明, dict)。"""
    if len(frame) != FRAME_SIZE:
        return False, "长度 %d，应为 %d" % (len(frame), FRAME_SIZE), None
    if frame[0] != 0xA5 or frame[1] != 0x5A:
        return False, "帧头 %02X %02X，应为 A5 5A" % (frame[0], frame[1]), None
    if frame[3] != CMD_STATUS:
        return False, "命令 %02X，应为 %02X" % (frame[3], CMD_STATUS), None
    want = (frame[6] << 8) | frame[7]
    got = esc_crc(frame[:6])
    if want != got:
        return False, "CRC 不符：收到 %04X，应为 %04X" % (want, got), None

    value = (frame[4] << 8) | frame[5]
    faults = (value >> 8) & 0xFF
    info = {
        "address": frame[2],
        "armed": value & 1,
        "running": (value >> 1) & 1,
        "power_stage": (value >> 2) & 1,
        "faults": faults,
    }
    if faults:
        names = [n for b, n in sorted(FAULT_NAMES.items()) if faults & b]
        info["fault_names"] = "+".join(names)
    return True, "", info


def pick_port():
    """按常见顺序猜串口。ESC 用的是 CMSIS-DAP 的 CDC ACM，通常是 ttyACM0。"""
    for pat in ("/dev/ttyACM*", "/dev/ttyUSB*"):
        found = sorted(glob.glob(pat))
        if found:
            return found[0]
    return None


def query(ser, address, retries=5, timeout=0.25):
    """发一帧 STATUS 并等回包。返回 (ok, 说明, info)。"""
    frame = build_frame(address, CMD_STATUS, 0)
    for attempt in range(retries):
        ser.reset_input_buffer()
        ser.write(frame)
        ser.flush()
        deadline = time.time() + timeout
        buf = bytearray()
        while time.time() < deadline:
            chunk = ser.read(64)
            if not chunk:
                time.sleep(0.005)
                continue
            buf += chunk
            if len(buf) >= FRAME_SIZE:
                break
        if len(buf) >= FRAME_SIZE:
            # 丢掉前面的噪声，只按帧头对齐
            for i in range(len(buf) - FRAME_SIZE + 1):
                if buf[i] == 0xA5 and buf[i + 1] == 0x5A:
                    ok, why, info = decode_status(buf[i:i + FRAME_SIZE])
                    if ok:
                        return True, "", info
                    last = why
                    break
            else:
                last = "收到 %d 字节但找不到 A5 5A 帧头" % len(buf)
        else:
            last = "超时，只收到 %d 字节" % len(buf)
    return False, last, None


def show(info, index, total):
    print("\033[1;36m===== 第 %d/%d 次查询 =====\033[0m" % (index, total))
    rows = [
        ("节点地址", "%d" % info["address"],
         "应与编译期 ESC_NODE_ADDRESS 一致；不符说明总线上不止一颗在应答"),
        ("armed", "%d" % info["armed"],
         "必须为 0 —— 上电未解锁"),
        ("running", "%d" % info["running"],
         "功率级关闭时预期为 0"),
        ("功率级使能位", "%d" % info["power_stage"],
         "回显 ESC_POWER_STAGE_ENABLE，可据此确认烧的是哪个构建"),
        ("faults", "0x%02X%s" % (info["faults"],
         " (%s)" % info["fault_names"] if "fault_names" in info else ""),
         "必须为 0"),
    ]
    for k, v, why in rows:
        print("  %-14s %-12s  %s" % (k, v, why))


def main():
    ap = argparse.ArgumentParser(
        description="在功率级关闭时用 STATUS 帧验证固件是否正常执行",
        epilog="收到合法回包 = C251 镜像在跑、时钟对、UART1 重映射生效、"
               "主循环活着、CRC 与计时正常。")
    ap.add_argument("port", nargs="?", help="串口设备，默认自动挑")
    ap.add_argument("--address", type=int, default=1,
                    help="目标节点地址，对应 ESC_NODE_ADDRESS（默认 1）")
    ap.add_argument("--watch", action="store_true",
                    help="持续轮询而不是查一次就退")
    ap.add_argument("--count", type=int, default=10,
                    help="--watch 模式下的轮询次数")
    ap.add_argument("--interval", type=float, default=0.5,
                    help="--watch 模式下的轮询间隔秒数")
    ap.add_argument("--expect-power-stage", type=int, choices=(0, 1),
                    help="断言回包里的功率级使能位等于该值，不符则退出码 1")
    ap.add_argument("--timeout", type=float, default=0.25,
                    help="单次回包等待秒数")
    args = ap.parse_args()

    port = args.port or pick_port()
    if not port:
        print("\033[1;31m找不到串口。\033[0m请插好 CMSIS-DAP，或直接指定设备名。")
        return 2

    print("\033[1;36m===== STATUS 查询 %s @ %d 8N1 =====\033[0m" % (port, BAUD))
    print("  接线：探针 RX -> P1.7 (TXD_1)，探针 TX -> P1.6 (RXD_1)，共地")
    print("  功率级当前是锁死的（ESC_POWER_STAGE_ENABLE=0），电机不会转，")
    print("  这一步只看固件健不健康。\n")

    try:
        ser = serial.Serial(port, BAUD, timeout=args.timeout)
    except serial.SerialException as ex:
        print("\033[1;31m打不开串口 %s：%s\033[0m" % (port, ex))
        return 2

    try:
        ok, why, info = query(ser, args.address, timeout=args.timeout)
        if not ok:
            print("\033[1;31m没收到合法 STATUS 回包：%s\033[0m" % why)
            print("\n  按可能性排查：")
            print("   1. 接线反了 —— 探针 TX 要接 P1.6，RX 接 P1.7")
            print("   2. 烧的是 bootloader 不是 APP（本工具只对 APP 有效）")
            print("   3. C251 镜像没在跑 / 时钟不对，波特率解不出")
            print("   4. CTRL_RX 总线上还接着第二颗 ESC，两路叠加互相打架")
            print("      —— 按设计该用 R1/R3 跳线隔离，本次只接一颗")
            return 1

        show(info, 1, 1)
        power = info["power_stage"]
        bad = []

        if info["address"] != args.address:
            bad.append("节点地址 %d 与期望的 %d 不符" % (info["address"], args.address))
        if info["armed"]:
            bad.append("armed=1，上电应当是未解锁状态")
        if info["faults"]:
            bad.append("faults=0x%02X 非零" % info["faults"])
        if args.expect_power_stage is not None and power != args.expect_power_stage:
            bad.append("功率级使能位 %d 与 --expect-power-stage %d 不符"
                       % (power, args.expect_power_stage))

        if args.watch:
            print()
            for i in range(2, args.count + 1):
                time.sleep(args.interval)
                ok, why, info = query(ser, args.address, timeout=args.timeout)
                if not ok:
                    print("\033[1;31m第 %d 次查询失败：%s\033[0m" % (i, why))
                    return 1
                show(info, i, args.count)
                if info["faults"]:
                    bad.append("第 %d 次查询 faults=0x%02X" % (i, info["faults"]))
            print("\n\033[1;32m连续 %d 次全部合法 —— 主循环持续存活。\033[0m" % args.count)

        if bad:
            print("\n\033[1;31m回包能解出来，但内容有问题：\033[0m")
            for b in bad:
                print("   - %s" % b)
            return 1

        print("\n\033[1;32m通过。\033[0mC251 镜像在执行、时钟正确、"
              "UART1 重映射生效、主循环存活。")
        return 0
    finally:
        ser.close()


if __name__ == "__main__":
    sys.exit(main())
