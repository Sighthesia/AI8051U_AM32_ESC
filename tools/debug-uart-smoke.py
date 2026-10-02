#!/usr/bin/env python3
"""One-shot P3.0/P3.1 debug UART smoke test.

Two independent questions, answered separately:

1. Is the device talking?  The firmware emits an identification line every
   second on its own, so simply listening answers this without the host
   sending anything.
2. Is the device listening?  The firmware echoes every received line back as
   ``HS ... echo=...``, so one sent line answers this.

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
    parser.add_argument("--baud", type=int, default=19200)
    parser.add_argument("--listen", type=float, default=3.0,
                        help="只听不发，等待秒数")
    parser.add_argument("--send", default="hello",
                        help="握手要发的一行，默认 hello")
    parser.add_argument("--baud-probe", action="store_true",
                        help="额外在 115200/9600 上各听 1.5s，排除波特率写错")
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
            for rate in (115200, 9600):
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
          "（tools/build-uart-bringup.sh 产物）", flush=True)
    print("  AM32-AI8051U node=… fw=… → 跑的是正常固件（软件 UART）", flush=True)
    print("  RX x / HS … echo=…       → 接收方向也通，双向都正常。", flush=True)
    print("  有信标、无 RX/HS          → 只有接收坏：查 P3.0 接线。", flush=True)
    print("  完全静默                  → 固件没跑 / 波特率错 / 探针 VCOM 没接到 P3.1。", flush=True)
    print("                            也可能是晶振没起振（configSystemClock 会停住）。", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())