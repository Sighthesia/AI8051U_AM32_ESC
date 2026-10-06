#!/usr/bin/env python3
"""Verify addressed service-console replies; production is intentionally silent."""
import argparse
import sys
import time


def read_window(port, seconds):
    deadline = time.monotonic() + seconds
    data = bytearray()
    while time.monotonic() < deadline:
        chunk = port.read(256)
        if chunk:
            data.extend(chunk)
    return bytes(data)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port")
    parser.add_argument("--node", type=int, choices=(1, 2), default=1)
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--timeout", type=float, default=1.0)
    parser.add_argument("--check-wrong-node", action="store_true")
    args = parser.parse_args()
    try:
        import serial
    except ImportError:
        print("需要 pyserial：python3 -m pip install pyserial", file=sys.stderr)
        return 2
    try:
        port = serial.Serial(args.port, args.baud, timeout=0.05, write_timeout=2)
    except Exception as exc:
        print("打不开 %s: %s" % (args.port, exc), file=sys.stderr)
        return 2

    try:
        port.reset_input_buffer()
        command = ("@%d ping\r\n" % args.node).encode("ascii")
        port.write(command)
        port.flush()
        reply = read_window(port, args.timeout)
        expected = ("PONG node=%d " % args.node).encode("ascii")
        if expected not in reply:
            print("FAIL: @%d ping did not return %r; received %r" %
                  (args.node, expected, reply), file=sys.stderr)
            print("Production images intentionally do not answer; this check "
                  "requires service mode.", file=sys.stderr)
            return 1
        print("PASS: %s" % reply.decode("ascii", "replace").strip())

        if args.check_wrong_node:
            wrong_node = 2 if args.node == 1 else 1
            port.reset_input_buffer()
            port.write(("@%d ping\r\n" % wrong_node).encode("ascii"))
            port.flush()
            wrong_reply = read_window(port, args.timeout)
            if wrong_reply:
                print("FAIL: @%d ping should be silent, received %r" %
                      (wrong_node, wrong_reply), file=sys.stderr)
                return 1
            print("PASS: @%d ping was silent" % wrong_node)
    finally:
        port.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
