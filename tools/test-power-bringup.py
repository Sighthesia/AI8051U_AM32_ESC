#!/usr/bin/env python3
"""Run a bounded DRV8320/PWMA power-stage smoke test.

This checks addressed UART responses and the firmware's live ``nf=`` snapshot.
It does not replace an oscilloscope: keep probes on ENABLE, nFAULT, and the
selected phase, and run with propellers removed/current limited.
"""

import argparse
import re
import sys
import time


NF_RE = re.compile(r"\bnf=(\d+)\b")


def read_response(port, command, node, timeout):
    port.reset_input_buffer()
    port.write(("@%s %s\r\n" % (node, command)).encode("ascii"))
    port.flush()
    deadline = time.monotonic() + timeout
    lines = []
    while time.monotonic() < deadline:
        raw = port.readline()
        if not raw:
            continue
        line = raw.decode("ascii", "replace").strip()
        if line:
            lines.append(line)
            if (command == "status" and line.startswith("PB ")) or \
               (command == "gate on" and "gate=" in line) or \
               (command.startswith("step ") and ("step=" in line or "ERR" in line)) or \
               (command == "alloff" and "alloff" in line):
                return lines
    raise RuntimeError("timeout waiting for @%s %s" % (node, command))


def assert_no_fault(lines, command):
    snapshots = [int(match.group(1)) for line in lines
                 for match in [NF_RE.search(line)] if match]
    if not snapshots:
        raise RuntimeError("%s response has no nf= snapshot: %s" %
                           (command, " | ".join(lines)))
    if any(value != 0 for value in snapshots):
        raise RuntimeError("nFAULT asserted during %s: %s" %
                           (command, " | ".join(lines)))


def run(args):
    try:
        import serial
    except ImportError:
        raise RuntimeError("pyserial required: python3 -m pip install pyserial")

    commands = ["status", "gate on", "status"]
    for step in range(1, 7):
        commands.extend(("step %d" % step, "status"))
    commands.append("alloff")
    try:
        with serial.Serial(args.port, args.baud, timeout=0.05,
                           write_timeout=args.timeout) as port:
            try:
                for command in commands:
                    lines = read_response(port, command, args.node, args.timeout)
                    if command == "status" or command == "gate on":
                        assert_no_fault(lines, command)
                    if command.startswith("step ") and "ERR" in " ".join(lines):
                        raise RuntimeError("%s failed: %s" %
                                           (command, " | ".join(lines)))
                    print("PASS %-8s %s" % (command, " | ".join(lines)))
                    if command.startswith("step "):
                        time.sleep(args.step_seconds)
            finally:
                try:
                    lines = read_response(port, "alloff", args.node, args.timeout)
                    print("CLEANUP alloff %s" % " | ".join(lines))
                except Exception as cleanup_error:
                    print("CLEANUP FAILED: %s" % cleanup_error, file=sys.stderr)
    except Exception as exc:
        print("FAIL: %s" % exc, file=sys.stderr)
        return 1
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", help="serial device, for example /dev/ttyACM0")
    parser.add_argument("--node", choices=("1", "2"), default="1")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--timeout", type=float, default=1.0)
    parser.add_argument("--step-seconds", type=float, default=0.25)
    args = parser.parse_args()
    if args.timeout <= 0 or args.step_seconds < 0:
        parser.error("--timeout must be positive and --step-seconds non-negative")
    return run(args)


if __name__ == "__main__":
    raise SystemExit(main())
