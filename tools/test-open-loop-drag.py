#!/usr/bin/env python3
"""Drive the power-bringup open-loop drag and BEMF observation commands.

This is the *discriminator* between the two remaining "beeps but will not
spin" explanations on this board:

  * the six power combinations / phase order / gate path are wrong, or
  * the power stage is fine but the float-phase BEMF chain
    (divider -> CMP+ -> virtual neutral -> CMPRES) never reaches the
    comparator, so AM32's zero-cross startup can never hand off.

`drag <d> <ss> <nn>` holds each of the six commutation steps for `ss`
milliseconds at `d`% duty and counts comparator transitions.  `bemf <sss> <p>`
does the same for one floating-phase input with nothing driving, so the rotor
can be turned by hand or read while it coasts.  Both are *forced*: neither
consults BEMF to advance a step, so neither can be mistaken for AM32's
automatic start or closed loop.

Safety: the commands are bounded by construction (duty 1..9 %, 1..50 ms per
step, 1..60 steps => at most 3 s) and every exit path leaves through
``alloff``.  Run with the propeller removed, the supply current-limited, and
an oscilloscope on ENABLE, nFAULT, and the driven phase.

The firmware console is self-delimiting with no CR/LF terminator, so these two
commands are **fixed width**:

    drag <d> <ss> <nn>   12 characters
    bemf <sss> <p>       10 characters

A trailing CR/LF is still accepted and ignored.  ``--selftest`` checks this
encoder against the firmware grammar with no hardware attached.
"""

import argparse
import re
import sys
import time


NF_RE = re.compile(r"\bnf=(\d+)\b")
Z_RE = re.compile(r"\bz=(\d+)\b")
GATE_RE = re.compile(r"\bgate=(\d+)\b")

DRAG_LEN = 12
BEMF_LEN = 10


def enc_drag(duty, step_ms, steps):
    """Encode the fixed-width ``drag`` line and prove its width."""
    if not 1 <= duty <= 9:
        raise ValueError("duty must be 1..9 (got %r)" % (duty,))
    if not 1 <= step_ms <= 50:
        raise ValueError("step_ms must be 1..50 (got %r)" % (step_ms,))
    if not 1 <= steps <= 60:
        raise ValueError("steps must be 1..60 (got %r)" % (steps,))
    line = "drag %d %02d %02d" % (duty, step_ms, steps)
    if len(line) != DRAG_LEN:
        raise AssertionError("drag line is %d chars, firmware expects %d"
                             % (len(line), DRAG_LEN))
    return line


def enc_bemf(ms, phase):
    """Encode the fixed-width ``bemf`` line and prove its width."""
    if not 1 <= ms <= 500:
        raise ValueError("bemf ms must be 1..500 (got %r)" % (ms,))
    if phase not in (0, 1, 2):
        raise ValueError("phase must be 0..2 (got %r)" % (phase,))
    line = "bemf %03d %d" % (ms, phase)
    if len(line) != BEMF_LEN:
        raise AssertionError("bemf line is %d chars, firmware expects %d"
                             % (len(line), BEMF_LEN))
    return line


def build_plan(drag_line, bemf_lines, skip_bemf):
    """The exact command order, shared by --dry-run and the live run.

    (command, response-complete predicate, step kind)

    The baseline `bemf` windows come first with nothing driving: a live
    comparator and a still rotor must stay quiet.  The drag needs the gate on.
    The coast `bemf` windows come last, because `drag` always ends with
    `alloff`, so the rotor is spinning down and a healthy chain keeps toggling
    there even if the forced drag never synchronised.
    """
    plan = [("status", lambda line: line.startswith("PB "), "status")]
    if not skip_bemf:
        plan += [(line, lambda l: "bemf" in l, "bemf-baseline")
                 for line in bemf_lines]
    plan.append(("gate on", lambda line: "gate=" in line, "gate"))
    plan.append((drag_line, lambda line: "drag" in line, "drag"))
    if not skip_bemf:
        plan += [(line, lambda l: "bemf" in l, "bemf-coast")
                 for line in bemf_lines]
    return plan


def selftest():
    """The encoder and the firmware grammar must agree on width and shape."""
    assert enc_drag(5, 20, 60) == "drag 5 20 60"
    assert enc_drag(1, 5, 6) == "drag 1 05 06"
    assert enc_bemf(200, 0) == "bemf 200 0"
    assert enc_bemf(5, 2) == "bemf 005 2"
    width = re.compile(r"^drag [1-9] [0-9]{2} [0-9]{2}$")
    phase = re.compile(r"^bemf [0-9]{3} [0-2]$")
    for duty in range(1, 10):
        for ms in (1, 9, 10, 50):
            for steps in (1, 9, 10, 60):
                line = enc_drag(duty, ms, steps)
                assert width.match(line) and len(line) == DRAG_LEN, line
    for ms in (1, 9, 10, 99, 100, 500):
        for ph in range(3):
            line = enc_bemf(ms, ph)
            assert phase.match(line) and len(line) == BEMF_LEN, line
    for bad in (lambda: enc_drag(0, 20, 60), lambda: enc_drag(5, 0, 60),
                lambda: enc_drag(5, 51, 60), lambda: enc_drag(5, 20, 61),
                lambda: enc_bemf(0, 0), lambda: enc_bemf(501, 0),
                lambda: enc_bemf(200, 3)):
        try:
            bad()
        except ValueError:
            continue
        raise AssertionError("out-of-range input was accepted")
    print("open-loop drag encoder selftest: PASS")


def read_response(port, command, done, timeout):
    port.reset_input_buffer()
    port.write((command + "\r\n").encode("ascii"))
    port.flush()
    deadline = time.monotonic() + timeout
    lines = []
    while time.monotonic() < deadline:
        raw = port.readline()
        if not raw:
            continue
        line = raw.decode("ascii", "replace").strip()
        if not line:
            continue
        lines.append(line)
        if done(line):
            return lines
    raise RuntimeError("timeout waiting for %r (got %r)" % (command, lines))


def values(lines, pattern):
    return [int(m.group(1)) for line in lines
            for m in [pattern.search(line)] if m]


def run(args):
    try:
        import serial
    except ImportError:
        raise RuntimeError("pyserial required: python3 -m pip install pyserial")

    node = "@%s " % args.node
    drag_line = enc_drag(args.duty, args.step_ms, args.steps)
    bemf_lines = [enc_bemf(args.bemf_ms, p) for p in range(3)]
    drag_seconds = args.step_ms * args.steps / 1000.0
    plan = build_plan(drag_line, bemf_lines, args.skip_bemf)
    quiet_windows = args.bemf_ms / 1000.0
    result = 0

    with serial.Serial(args.port, args.baud, timeout=0.05,
                       write_timeout=args.timeout) as port:
        try:
            for command, done, kind in plan:
                timeout = drag_seconds + 2.0 if kind == "drag" else args.timeout
                lines = read_response(port, node + command, done, timeout)
                print("  %-16s %s" % (command, " | ".join(lines)))
                if "ERR" in " ".join(lines):
                    raise RuntimeError("%s rejected: %s"
                                       % (command, " | ".join(lines)))
                fault = values(lines, NF_RE)
                if any(value != 0 for value in fault):
                    raise RuntimeError("nFAULT asserted during %s: %s"
                                       % (command, " | ".join(lines)))
                if kind == "gate" and values(lines, GATE_RE)[-1:] != [1]:
                    raise RuntimeError("gate on did not report gate=1")
                if kind == "bemf-baseline" and values(lines, Z_RE)[-1:] != [0]:
                    print("  note: %.3fs baseline toggled with the rotor still "
                          "-- noisy or mis-selected CMP+ input" % quiet_windows)
                if kind == "drag":
                    edges = values(lines, Z_RE)[-1]
                    print("RESULT drag=%s transitions=%d steps=%d"
                          % (drag_line, edges, args.steps))
                    if edges == 0:
                        print("WARN: zero comparator transitions during the "
                              "drag; the BEMF chain (divider/CMP+/virtual "
                              "neutral/CMPRES) did not cross. This is the "
                              "discriminator, not a harness error.",
                              file=sys.stderr)
                        if args.require_edges:
                            raise RuntimeError(
                                "no comparator transition during %s: the "
                                "float-phase BEMF chain is not reaching the "
                                "comparator" % drag_line)
        finally:
            try:
                lines = read_response(port, node + "alloff",
                                      lambda l: "alloff" in l, args.timeout)
                print("  %-16s %s" % ("alloff", " | ".join(lines)))
            except Exception as cleanup_error:
                print("CLEANUP FAILED: %s" % cleanup_error, file=sys.stderr)
                result = 1
    return result


def main():
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("port", nargs="?",
                        help="serial device, for example /dev/ttyACM1")
    parser.add_argument("--node", choices=("1", "2"), default="1")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--timeout", type=float, default=3.0)
    parser.add_argument("--duty", type=int, default=5,
                        help="drag duty percent, 1..9")
    parser.add_argument("--step-ms", type=int, default=20,
                        help="milliseconds held per commutation step, 1..50")
    parser.add_argument("--steps", type=int, default=60,
                        help="number of commutation steps, 1..60")
    parser.add_argument("--bemf-ms", type=int, default=200,
                        help="per-phase comparator window, 1..500")
    parser.add_argument("--skip-bemf", action="store_true",
                        help="skip all stage-off comparator windows")
    parser.add_argument("--require-edges", action="store_true",
                        help="fail when the drag sees no comparator transition")
    parser.add_argument("--dry-run", action="store_true",
                        help="print the exact fixed-width lines and exit")
    parser.add_argument("--selftest", action="store_true",
                        help="check the command encoder without hardware")
    args = parser.parse_args()

    if args.selftest:
        selftest()
        return 0

    if not 1 <= args.bemf_ms <= 500:
        parser.error("--bemf-ms must be 1..500")
    try:
        drag_line = enc_drag(args.duty, args.step_ms, args.steps)
        bemf_lines = [enc_bemf(args.bemf_ms, p) for p in range(3)]
    except ValueError as exc:
        parser.error(str(exc))

    if args.dry_run:
        plan = build_plan(drag_line, bemf_lines, args.skip_bemf)
        for command, _, _ in plan + [("alloff", None, None)]:
            print("@%s %s" % (args.node, command))
        return 0

    if not args.port:
        parser.error("port is required unless --dry-run or --selftest is used")
    if args.timeout <= 0:
        parser.error("--timeout must be positive")
    try:
        return run(args)
    except Exception as exc:
        print("FAIL: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
