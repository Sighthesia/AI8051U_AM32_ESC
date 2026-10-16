#!/usr/bin/env python3
"""Run a bounded power-bringup open-loop rotation test sequence.

The script is intentionally diagnostic-only. It talks to the
``power-bringup`` image, checks the static six-step path first, then runs one
or more fixed-width ``openloop`` commands. It never talks to production,
which has no UART command interface.

Run with propellers removed and a current-limited supply. Keep the scope on
ENABLE, nFAULT, HOC, and P4.1/CMP. Every exit path attempts ``alloff``.
"""

import argparse
import re
import sys
import time


NF_RE = re.compile(r"\bnf=(\d+)\b")
GATE_RE = re.compile(r"\bgate=(\d+)\b")
LO_RE = re.compile(r"\blo=(\d+)\b")
UART_RESPONSE_SETTLE_SECONDS = 0.12


def encode_openloop(duty, step_ms, steps):
    if not 1 <= duty <= 9:
        raise ValueError("duty must be 1..9")
    if not 1 <= step_ms <= 50:
        raise ValueError("step_ms must be 1..50")
    if not 1 <= steps <= 60:
        raise ValueError("steps must be 1..60")
    command = "openloop %d %02d %02d" % (duty, step_ms, steps)
    if len(command) != 16:
        raise AssertionError("openloop command width is %d, expected 16" %
                             len(command))
    return command


def parse_triplet(value):
    try:
        duty, step_ms, steps = (int(part) for part in value.split(":"))
    except ValueError as exc:
        raise argparse.ArgumentTypeError(
            "test must be DUTY:STEP_MS:STEPS, for example 5:20:60") from exc
    try:
        encode_openloop(duty, step_ms, steps)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(str(exc)) from exc
    return duty, step_ms, steps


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
            done = ((command == "status" and line.startswith("PB ")) or
                    (command == "gate on" and "gate=" in line) or
                    (command.startswith("step ") and
                     ("step=" in line or "ERR" in line)) or
                    (command.startswith("openloop ") and
                     ("openloop" in line or "ERR" in line)) or
                    (command == "alloff" and "alloff" in line))
            if done:
                time.sleep(UART_RESPONSE_SETTLE_SECONDS)
                return lines
    raise RuntimeError("timeout waiting for @%s %s: %r" %
                       (node, command, lines))


def values(lines, pattern):
    return [int(match.group(1)) for line in lines
            for match in [pattern.search(line)] if match]


def print_result(command, lines):
    print("  %-24s %s" % (command, " | ".join(lines)))


def assert_no_fault(lines, command):
    faults = values(lines, NF_RE)
    if faults and any(value != 0 for value in faults):
        raise RuntimeError("nFAULT asserted during %s: %s" %
                           (command, " | ".join(lines)))


def run(args):
    try:
        import serial
    except ImportError as exc:
        raise RuntimeError("pyserial required: python3 -m pip install pyserial") from exc

    tests = args.test
    if args.sweep:
        tests = [(duty, step_ms, args.steps)
                 for duty in (5, 8, 9)
                 for step_ms in (20, 10, 5)]

    node_prefix = "@%s " % args.node
    result = 0
    try:
        with serial.Serial(args.port, args.baud, timeout=0.05,
                           write_timeout=args.timeout) as port:
            try:
                lines = read_response(port, "status", args.node, args.timeout)
                print_result(node_prefix + "status", lines)
                assert_no_fault(lines, "status")

                if not args.skip_steps:
                    lines = read_response(port, "gate on", args.node,
                                          args.timeout)
                    print_result(node_prefix + "gate on", lines)
                    assert_no_fault(lines, "gate on")
                    if values(lines, GATE_RE)[-1:] != [1]:
                        raise RuntimeError("gate on did not report gate=1")
                    for step in range(1, 7):
                        command = "step %d" % step
                        lines = read_response(port, command, args.node,
                                              args.timeout)
                        print_result(node_prefix + command, lines)
                        assert_no_fault(lines, command)
                        if "ERR" in " ".join(lines):
                            raise RuntimeError("%s failed" % command)
                        low_sides = values(lines, LO_RE)
                        if low_sides and low_sides[-1] < 1:
                            raise RuntimeError("%s reported lo=0" % command)
                        time.sleep(args.step_hold)

                    lines = read_response(port, "alloff", args.node,
                                          args.timeout)
                    print_result(node_prefix + "alloff", lines)

                for duty, step_ms, steps in tests:
                    # openloop requires the diagnostic gate to be enabled;
                    # the static-step cleanup above and every completed
                    # openloop command leave it disabled.
                    lines = read_response(port, "gate on", args.node,
                                          args.timeout)
                    print_result(node_prefix + "gate on", lines)
                    assert_no_fault(lines, "gate on")
                    if values(lines, GATE_RE)[-1:] != [1]:
                        raise RuntimeError("gate on did not report gate=1")
                    lines = read_response(
                        port, encode_openloop(duty, step_ms, steps), args.node,
                        step_ms * steps / 1000.0 + args.timeout)
                    command = encode_openloop(duty, step_ms, steps)
                    print_result(node_prefix + command, lines)
                    assert_no_fault(lines, command)
                    if "ERR" in " ".join(lines):
                        raise RuntimeError("%s failed" % command)
                    print("    Observe the rotor during this run; the script "
                          "cannot measure mechanical rotation automatically.")
                    if args.stop_on_success:
                        break
            finally:
                try:
                    lines = read_response(port, "alloff", args.node,
                                          args.timeout)
                    print_result(node_prefix + "alloff", lines)
                except Exception as cleanup_error:
                    print("CLEANUP FAILED: %s" % cleanup_error,
                          file=sys.stderr)
                    result = 1
    except Exception as exc:
        print("FAIL: %s" % exc, file=sys.stderr)
        result = 1
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", nargs="?", help="serial device, e.g. /dev/ttyACM0")
    parser.add_argument("--node", choices=("1", "2"), default="1")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--timeout", type=float, default=3.0)
    parser.add_argument("--step-hold", type=float, default=0.25,
                        help="seconds to hold each static step")
    parser.add_argument("--steps", type=int, default=60,
                        help="steps used by --sweep, 1..60")
    parser.add_argument("--test", type=parse_triplet, action="append",
                        default=None, metavar="DUTY:STEP_MS:STEPS",
                        help="open-loop test, default 5:20:60")
    parser.add_argument("--sweep", action="store_true",
                        help="run 5/8/9%% at 20/10/5 ms per step")
    parser.add_argument("--skip-steps", action="store_true",
                        help="skip static step 1..6 checks")
    parser.add_argument("--stop-on-success", action="store_true",
                        help="stop after the first open-loop command")
    parser.add_argument("--dry-run", action="store_true",
                        help="print the command sequence without hardware")
    parser.add_argument("--selftest", action="store_true",
                        help="check fixed-width command encoding")
    args = parser.parse_args()

    if args.selftest:
        assert encode_openloop(5, 20, 60) == "openloop 5 20 60"
        assert len(encode_openloop(9, 5, 60)) == 16
        print("open-loop sequence selftest: PASS")
        return 0

    if not 1 <= args.steps <= 60:
        parser.error("--steps must be 1..60")
    tests = args.test or [(5, 20, 60)]
    if args.sweep and args.test:
        parser.error("--sweep cannot be combined with --test")
    if args.dry_run:
        print("@%s status" % args.node)
        print("@%s gate on" % args.node)
        if not args.skip_steps:
            for step in range(1, 7):
                print("@%s step %d" % (args.node, step))
            print("@%s alloff" % args.node)
        selected = ([(duty, step_ms, args.steps)
                     for duty in (5, 8, 9)
                     for step_ms in (20, 10, 5)]
                    if args.sweep else tests)
        for duty, step_ms, steps in selected:
            print("@%s %s" % (args.node,
                               encode_openloop(duty, step_ms, steps)))
        print("@%s alloff" % args.node)
        return 0
    if not args.port:
        parser.error("port is required unless --dry-run or --selftest is used")
    if args.timeout <= 0 or args.step_hold < 0:
        parser.error("--timeout must be positive and --step-hold non-negative")
    return run(args)


if __name__ == "__main__":
    raise SystemExit(main())
