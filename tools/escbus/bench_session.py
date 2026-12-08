#!/usr/bin/env python3
"""Drive one ESC Bus node through the flight controller's bench window.

One command for the whole loop that this project kept doing by hand:

    bench_session.py --node 3 --throttle 25 --seconds 15

It sets the driver parameters (PASS/POLL/BNOD/BTHR/FORCE), keeps the bench
window open, and prints one compact line per telemetry update with the fields
`ESC_BUS_TEL_DIAG` puts in the payload (flags / duty / state+published /
rotating value).  Nothing is written to the ESC itself.

Why FORCE instead of SERVO_ESCB_TEST: a single TEST write is frequently
dropped by this link (it was only honoured when written hundreds of times), so
the one-shot handshake cannot be relied on for a measurement run.  FORCE keeps
the window refreshed every loop while the vehicle stays disarmed.

Safety: the window only opens while disarmed, and the driver refuses it on
emergency stop or a disarmed safety switch.  Throttle is returned to zero on
every exit path, including Ctrl-C.

The ESC firmware must be built with ESC_BUS_TEL_DIAG and, when the motor is
actually running, with a telemetry gate that lets at least a slow frame
through (ESC_BUS_TEL_GATE_COUNTS=0 or the slow-release path), otherwise there
is nothing to read during a start attempt.
"""

from __future__ import annotations

import argparse
import sys
import time

from pymavlink import mavutil

ESC_TELEMETRY = {'ESC_TELEMETRY_1_TO_4': 0, 'ESC_TELEMETRY_5_TO_8': 4}

# ESC_BUS_TEL_DIAG payload: temperature carries the flag byte, current is
# state*1000 + published throttle, voltage is duty_cycle, and totalcurrent
# cycles [arm<<8|throttle byte, target, last_seq, zero_crosses].
FLAG_NAMES = ((1, 'A'), (2, 'R'), (4, 'O'), (8, 'D'), (32, 'L'), (64, 'X'), (128, 'H'))


def flag_names(flags: int) -> str:
    return ''.join(name for bit, name in FLAG_NAMES if flags & bit) or '-'


def set_param(conn, name: str, value: float, attempts: int = 5):
    for _ in range(attempts):
        conn.mav.param_set_send(conn.target_system, conn.target_component,
                                name.encode(), float(value),
                                mavutil.mavlink.MAV_PARAM_TYPE_REAL32)
        deadline = time.monotonic() + 2.0
        while time.monotonic() < deadline:
            msg = conn.recv_match(type='PARAM_VALUE', blocking=True, timeout=0.4)
            if msg is not None and msg.param_id.rstrip('\x00') == name:
                return msg.param_value
    return None


def main(argv) -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--port', default='/dev/ttyACM0')
    parser.add_argument('--baud', type=int, default=115200)
    parser.add_argument('--node', type=int, default=3)
    parser.add_argument('--throttle', type=float, default=25.0, help='bench throttle, percent')
    parser.add_argument('--seconds', type=float, default=15.0)
    parser.add_argument('--rate', type=float, default=20.0, help='telemetry request rate, Hz')
    args = parser.parse_args(argv)

    conn = mavutil.mavlink_connection(args.port, baud=args.baud, source_system=255)
    if conn.wait_heartbeat(timeout=15) is None:
        print('no flight controller heartbeat on %s' % args.port)
        return 1
    conn.target_component = mavutil.mavlink.MAV_COMP_ID_AUTOPILOT1
    for mid in (11030, 11031):
        conn.mav.command_long_send(conn.target_system, conn.target_component,
                                   mavutil.mavlink.MAV_CMD_SET_MESSAGE_INTERVAL, 0,
                                   mid, int(1e6 / args.rate), 0, 0, 0, 0, 0)

    for name, value in (('SERVO_ESCB_PASS', 0), ('SERVO_ESCB_POLL', 1),
                        ('SERVO_ESCB_BNOD', args.node),
                        ('SERVO_ESCB_BTHR', args.throttle),
                        ('SERVO_ESCB_FORCE', 1)):
        print('%-18s -> %s' % (name, set_param(conn, name, value)))

    print('t      flags          duty  state/pub   tc')
    started = time.monotonic()
    last_key = None
    try:
        while time.monotonic() - started < args.seconds:
            msg = conn.recv_match(type=list(ESC_TELEMETRY), blocking=True, timeout=0.2)
            if msg is None:
                continue
            first = ESC_TELEMETRY[msg.get_type()]
            index = args.node - 1 - first
            if not 0 <= index < len(msg.rpm):
                continue
            flags = msg.temperature[index]
            duty = msg.voltage[index]
            state, published = divmod(msg.current[index], 1000)
            key = (flags, duty, state, published, msg.totalcurrent[index])
            if key == last_key:
                continue
            last_key = key
            print('%-6.2f %-14s %4d  %d/%4d     %5d  rpm=%5d' % (
                time.monotonic() - started, flag_names(flags), duty,
                state, published, msg.totalcurrent[index], msg.rpm[index]))
    except KeyboardInterrupt:
        print('interrupted')
    finally:
        set_param(conn, 'SERVO_ESCB_BTHR', 0)
        set_param(conn, 'SERVO_ESCB_FORCE', 0)
        print('bench throttle returned to 0, window closed')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
