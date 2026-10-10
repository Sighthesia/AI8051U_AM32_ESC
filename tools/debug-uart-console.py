#!/usr/bin/env python3
"""Send an addressed command or a silent broadcast stop over the ESC bus.

The ESC recognizes complete command text directly; CR/LF is not required.
"""

import argparse
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", help="serial device, for example /dev/ttyACM0")
    parser.add_argument("command", nargs="?", default="ping",
                        choices=("ping", "status", "report", "stop", "resume", "?"))
    parser.add_argument("--node", choices=("1", "2", "0", "*"), default="1",
                        help="1/2 address a node; 0 or * broadcasts stop silently")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--timeout", type=float, default=1.0)
    parser.epilog = "Examples: --node 1 ping; --node 0 stop; --node '*' stop"
    args = parser.parse_args()
    try:
        import serial
    except ImportError:
        parser.error("pyserial required: python3 -m pip install pyserial")
    try:
        with serial.Serial(args.port, args.baud, timeout=args.timeout,
                           write_timeout=args.timeout) as port:
            if args.node in ("0", "*") and args.command != "stop":
                parser.error("broadcast mode only permits stop")
            port.write(("@%s %s" % (args.node, args.command)).encode("ascii"))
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
