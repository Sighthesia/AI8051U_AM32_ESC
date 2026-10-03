#!/usr/bin/env python3
"""Interactive console for the debug UART (UART1 on P1.6/P1.7, 115200 8N1).

⚠ 2026-10-03: this is the **control bus**, shared with the flight
   controller's KISS frames — same wire, same baud rate.  Plug into CN3
   (P1.6 RX / P1.7 TX), NOT into U4/U8 (those are the ISP pins P3.0/P3.1,
   which the firmware no longer drives).
   ⚠ Both MCUs on the board answer on the same wire, so their replies
     overlap.  Talking to one board at a time keeps the transcript readable.

This tool never sends a motor command on startup. It only forwards lines typed
by the operator, so `test arm` and `test run` are always explicit actions.
"""
import argparse
import sys
import threading


def main():
    parser = argparse.ArgumentParser(
        description="AM32 AI8051U debug console (UART1 P1.6/P1.7 @115200)")
    parser.add_argument("port")
    parser.add_argument("--baud", type=int, default=115200)
    args = parser.parse_args()

    try:
        import serial
    except ImportError:
        print("需要 pyserial：python3 -m pip install pyserial", file=sys.stderr)
        return 2

    serial_port = serial.Serial(args.port, args.baud, timeout=0.1)
    stop = threading.Event()

    def reader():
        while not stop.is_set():
            data = serial_port.readline()
            if data:
                sys.stdout.write(data.decode("ascii", errors="replace"))
                sys.stdout.flush()

    thread = threading.Thread(target=reader, daemon=True)
    thread.start()
    print("已连接 %s @ %d 8N1（控制总线 P1.6/P1.7，与飞控 KISS 同线）"
          % (args.port, args.baud))
    print("⚠ **应答式控制台**：固件在没收到请求时不发一个字节，"
          "所以刚连上时一片安静是正常的。敲一行命令才会有输出。")
    print("⚠ 不会自动发送电机命令。")
    print()
    print("建议先敲这两条：")
    print("  @1 ping     → PONG node=1 fw=… clk=… nf=… boot=…  "
          "（证明双向都通）")
    print("  @1 report   → 上电自检行 + trace= 启动轨迹")
    print()
    print("命令：? / ping / report / status / set node 1|2 / save / load / "
          "defaults / test arm|run|stop")
    print("⚠ CN3 上两颗 MCU 的 RX 并联，TX 经 BAT54 二极管或 —— **不带 @ 前缀**"
          "时两颗都回话，会叠加成乱码。")
    print("  @1 <cmd>  只在 node=1 上执行并回话（只影响这一条，不叠加）")
    print("  @1        让 node=1 成为唯一**主动发言**者（掐遥测），存 Flash")
    print("  @*        解除（无回执）")
    print("  不带 @    = 广播，两颗都回话（单片台架时最方便，但输出可能交叠）")
    try:
        while True:
            line = input()
            serial_port.write((line + "\r\n").encode("ascii"))
    except (EOFError, KeyboardInterrupt):
        return 0
    finally:
        stop.set()
        serial_port.close()


if __name__ == "__main__":
    raise SystemExit(main())
