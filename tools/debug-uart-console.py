#!/usr/bin/env python3
"""Interactive console for the P3.0/P3.1 19200 8N1 debug UART.

This tool never sends a motor command on startup. It only forwards lines typed
by the operator, so `test arm` and `test run` are always explicit actions.
"""
import argparse
import sys
import threading


def main():
    parser = argparse.ArgumentParser(description="AM32 AI8051U P3 debug UART console")
    parser.add_argument("port")
    parser.add_argument("--baud", type=int, default=19200)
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
    print("已连接 %s @ %d 8N1；不会自动发送电机命令。" % (args.port, args.baud))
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
