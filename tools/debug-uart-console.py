#!/usr/bin/env python3
"""Send one addressed ASCII command over the shared ESC control bus."""

import argparse
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", help="serial device, for example /dev/ttyACM0")
    parser.add_argument("command", nargs="?", default="ping",
                        choices=("ping", "status", "report", "stop", "?"))
    parser.add_argument("--node", type=int, choices=(1, 2), required=True)
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--timeout", type=float, default=1.0)
    args = parser.parse_args()
    try:
        import serial
    except ImportError:
        parser.error("pyserial required: python3 -m pip install pyserial")
    try:
        with serial.Serial(args.port, args.baud, timeout=args.timeout,
                           write_timeout=args.timeout) as port:
            port.write(("@%d %s\r\n" % (args.node, args.command)).encode("ascii"))
            port.flush()
            while True:
                line = port.readline()
                if not line:
                    break
                sys.stdout.write(line.decode("ascii", "replace"))
    except Exception as exc:
        parser.error(str(exc))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
