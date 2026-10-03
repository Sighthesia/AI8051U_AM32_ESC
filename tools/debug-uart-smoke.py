#!/usr/bin/env python3
"""One-shot debug-console smoke test (UART1 on P1.6/P1.7, 115200 8N1).

Two independent questions, answered separately:

1. Is the device talking?  The firmware emits an identification line every
   second on its own, so simply listening answers this without the host
   sending anything.
2. Is the device listening?  The firmware echoes every received line back as
   ``HS ... echo=...``, so one sent line answers this.

⚠ 2026-10-03: this is the **control bus**, shared with the flight
   controller's KISS frames.  Plug into CN3 (P1.6/P1.7), NOT into U4/U8 —
   those are the ISP pins P3.0/P3.1, which the firmware no longer drives.
   ⚠ Both MCUs answer on the same wire (their TXs are ORed through a BAT54
     diode), so lines from node 1 and node 2 overlap.  Talking to one board
     at a time keeps the output readable.

Usage:
    python3 tools/debug-uart-smoke.py /dev/ttyACM0
    python3 tools/debug-uart-smoke.py /dev/ttyACM0 --listen 5
"""

import argparse
import sys
import time


def open_port(path, baud):
    try:
        import serial
    except ImportError:
        print("需要 pyserial：python3 -m pip install pyserial", file=sys.stderr)
        raise SystemExit(2)
    try:
        return serial.Serial(path, baud, timeout=0.1, write_timeout=2.0)
    except Exception as exc:
        print("打不开 %s: %s" % (path, exc), file=sys.stderr)
        raise SystemExit(2)


def drain(port, seconds):
    end = time.time() + seconds
    buf = b""
    while time.time() < end:
        chunk = port.read(256)
        if chunk:
            buf += chunk
    return buf


def main():
    parser = argparse.ArgumentParser(description="AM32 debug UART smoke test")
    parser.add_argument("port")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--listen", type=float, default=3.0,
                        help="只听不发，等待秒数")
    parser.add_argument("--send", default="hello",
                        help="握手要发的一行，默认 hello")
    parser.add_argument("--baud-probe", action="store_true",
                        help="额外在 9600/19200 上各听 1.5s，排除波特率写错")
    args = parser.parse_args()

    port = open_port(args.port, args.baud)
    try:
        print("[1] 只听 %0.1fs，看固件有没有自己开口 …" % args.listen, flush=True)
        first = drain(port, args.listen)
        if first:
            for line in first.split(b"\r\n"):
                if line.strip():
                    print("    <- %s" % line.decode("ascii", "replace"), flush=True)
        else:
            print("    (静默)", flush=True)

        print("[2] 发一行 %r，等回握手 …" % args.send, flush=True)
        try:
            port.write((args.send + "\r\n").encode("ascii"))
            port.flush()
        except Exception as exc:
            print("    写入失败: %s" % exc, flush=True)
        reply = drain(port, 3.0)
        for line in reply.split(b"\r\n"):
            if line.strip():
                print("    <- %s" % line.decode("ascii", "replace"), flush=True)

        if args.baud_probe:
            for rate in (9600, 19200):
                print("[3] 换 %d 听 1.5s …" % rate, flush=True)
                port.baudrate = rate
                port.reset_input_buffer()
                other = drain(port, 1.5)
                if other:
                    for line in other.split(b"\r\n"):
                        if line.strip():
                            print("    <- %s" % line.decode("ascii", "replace"), flush=True)
                else:
                    print("    (静默)", flush=True)
    finally:
        try:
            port.close()
        except Exception:
            pass

    print("", flush=True)
    print("判读:", flush=True)
    print("  AM32-AI8051U uart=HW1 …  → 跑的是硬件 UART1 自检镜像"
          "（tools/build-uart-bringup.sh 产物，P3.0/P3.1 @19200）", flush=True)
    print("  AM32-AI8051U node=… fw=… → 跑的是正常固件（调试控制台 @115200）", flush=True)
    print("  RX x / HS … echo=…       → 接收方向也通，双向都正常。", flush=True)
    print("  有信标、无 RX/HS          → 只有接收坏：查 P1.6 接线"
          "（RX 经 R1 100Ω 到 CN3.2）。", flush=True)
    print("  完全静默                  → 固件没跑 / 波特率错 / 探针 VCOM 没接到 P1.7。", flush=True)
    print("                            也可能是晶振没起振（configSystemClock 会停住）。", flush=True)
    print("                            两颗 MCU 同时应答时两行会交叠"
          "（TX 经 BAT54 二极管或），只接一颗板子最好读。", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())