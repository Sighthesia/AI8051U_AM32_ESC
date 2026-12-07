#!/usr/bin/env python3
"""Drive one ESC Bus node from a host UART and log the raw TEL frame.

The flight controller's driver only forwards rpm/current/voltage, so a node that
refuses to spin up cannot be diagnosed from MAVLink: the fields that say *why*
(state, status bits, commanded duty) never leave the ESC.  This tool sends the
control frames itself at a chosen rate and decodes every TEL byte, so one run
says whether the node is in RUNNING or FAULT, whether duty is being applied, and
how the electrical speed actually evolves.

Wiring (docs/ESC_BUS_EXTERNAL_RX.md), node pins CN3:

    host TX  -> CN3.2 (ESC P1.6 RX)      host RX  -> CN3.1 (ESC P1.7, open drain)
    host GND -> GND                      500000 baud, 8 data bits, ODD parity

The ESC TX line only sinks, so it needs the pull-up that R30 puts on the flight
controller board; keep the flight controller powered but with SERVO_ESCB_PASS=1
so its driver sends nothing on the wire.

Safety: the ESC stops the motor 100 ms after the last valid CTRL frame, so a
killed script is a stop.  On top of that this tool sends zero throttle for
`--stop-frames` frames on every exit path, and aborts early on the ESC's own
STALL / DESYNC / DRIVER_FAULT bits, a low pack voltage, or an erpm ceiling.

  bench_drive.py --port /dev/ttyUSB0 --node 5 --profile 0:1,10:2,20:2
"""

from __future__ import annotations

import argparse
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.dont_write_bytecode = True

import gen_vectors as wire  # noqa: E402

FLAG_ARM = 0x01
STALL = 1 << 2
DESYNC = 1 << 3
DRIVER_FAULT = 1 << 5
LOW_VOLTAGE = 1 << 1
STATE_NAMES = {0: "IDLE", 1: "ARMED", 2: "RUNNING", 3: "BRAKING", 4: "FAULT",
               5: "SINE_START"}
STATUS_NAMES = ((1 << 0, "TEMP"), (1 << 1, "LV"), (1 << 2, "STALL"),
                (1 << 3, "DESYNC"), (1 << 4, "OC"), (1 << 5, "NFAULT"),
                (1 << 6, "TIMEOUT"), (1 << 7, "CRC"), (1 << 8, "DIRTY"))


def throttle_byte(percent: float) -> int:
    value = int(round(percent * 255.0 / 100.0))
    return 0 if value < 0 else (255 if value > 255 else value)


def build_ctrl(seq: int, node: int, byte: int, arm: bool, compact: bool) -> bytes:
    slots = [0] * 6
    slots[node - 1] = byte
    if compact:
        return wire.build_compact_frame(seq, FLAG_ARM if arm else 0, slots)
    return wire.build_frame("CTRL", wire.FC, wire.BROADCAST, seq,
                            slots + [(FLAG_ARM if arm else 0), node])


class Tel:
    """One decoded TEL frame, in engineering units."""

    def __init__(self, payload: bytes):
        self.status = payload[0] | (payload[1] << 8)
        self.state = payload[2]
        self.erpm = payload[3] | (payload[4] << 8)
        self.current_a = (payload[5] | (payload[6] << 8)) * 0.01
        self.voltage_v = (payload[7] | (payload[8] << 8)) * 0.01
        self.temp_c = payload[9] - 256 if payload[9] > 127 else payload[9]
        self.duty_8 = payload[10]
        self.consumed = payload[11] | (payload[12] << 8)
        self.last_seq = payload[13]

    def rpm(self, poles: int) -> float:
        return self.erpm * 200.0 / poles

    def duty_percent(self) -> float:
        return self.duty_8 * 100.0 / 255.0

    def status_names(self) -> str:
        names = [name for bit, name in STATUS_NAMES if self.status & bit]
        return ",".join(names) if names else "-"


def parse_stream(buf: bytearray, poles: int):
    """Yield (Tel, duty) for every complete TEL frame, dropping noise."""
    out = []
    while True:
        start = buf.find(bytes(wire.SYNC))
        if start < 0:
            if len(buf) > 2:
                del buf[:-2]
            break
        if start:
            del buf[:start]
        if len(buf) < wire.HEADER_LEN:
            break
        length = buf[5]
        total = wire.HEADER_LEN + length + wire.CRC_LEN
        if length > wire.MAX_PAYLOAD:
            del buf[:2]
            continue
        if len(buf) < total:
            break
        frame = bytes(buf[:total])
        del buf[:total]
        try:
            msg_type, _src, _dst, _seq, payload = wire.parse_frame(frame)
        except ValueError:
            continue
        if msg_type == wire.TYPES["TEL"] and len(payload) == 14:
            tel = Tel(payload)
            out.append(tel)
    return out


def parse_profile(spec: str):
    steps = []
    for item in spec.split(','):
        if not item.strip():
            continue
        pct, _, secs = item.partition(':')
        steps.append((float(pct), float(secs)))
    if not steps:
        raise ValueError("empty profile")
    return steps


def main(argv) -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--port', default='/dev/ttyUSB0')
    parser.add_argument('--transport', choices=('serial', 'mavlink'), default='serial',
                        help='serial: host UART on CN3; mavlink: relay through the flight '
                             "controller's SERIAL3 bridge (needs SERVO_ESCB_PASS=1)")
    parser.add_argument('--node', type=int, default=5)
    parser.add_argument('--rate', type=float, default=1000.0, help='CTRL frames per second')
    parser.add_argument('--profile', default='0:1,25:3',
                        help='comma separated percent:seconds segments')
    parser.add_argument('--compact', action='store_true',
                        help='send the 12-byte compact CTRL instead of the legacy frame')
    parser.add_argument('--poles', type=int, default=14)
    parser.add_argument('--max-rpm', type=float, default=20000.0)
    parser.add_argument('--min-voltage', type=float, default=20.0)
    parser.add_argument('--stop-frames', type=int, default=300)
    parser.add_argument('--csv', default='')
    args = parser.parse_args(argv)

    if not 1 <= args.node <= 6:
        print('node must be in 1..6')
        return 2
    steps = parse_profile(args.profile)

    import serial  # noqa: F401  (needed by the bridge class below)

    if args.transport == 'mavlink':
        import configure

        class FastBridge(configure.MavlinkSerial):
            # The FETCH reply only arrives once the ESC has answered, so a 1 ms
            # window is enough and 60 ms (the parameter path's value) would cap
            # the whole run at about 14 frames per second.
            FETCH_TIMEOUT_MS = 1

        port = FastBridge(args.port, wire.BAUD)
    else:
        port = serial.Serial(args.port, wire.BAUD, bytesize=8, parity=serial.PARITY_ODD,
                             stopbits=1, timeout=0, write_timeout=1.0)
    rows = []
    buf = bytearray()
    seq = 0
    abort = None
    period = 1.0 / args.rate
    t0 = time.monotonic()
    next_tx = t0

    current_pct = 0.0

    def pump():
        nonlocal buf
        chunk = port.read(256)
        if not chunk:
            return None
        buf.extend(chunk)
        last = None
        for tel in parse_stream(buf, args.poles):
            rows.append((time.monotonic() - t0, current_pct, tel))
            last = tel
        return last

    try:
        for pct, seconds in steps:
            end = time.monotonic() + seconds
            byte = throttle_byte(pct)
            current_pct = pct
            while time.monotonic() < end:
                now = time.monotonic()
                if now < next_tx:
                    pump()
                    continue
                port.write(build_ctrl(seq, args.node, byte, True, args.compact))
                seq = (seq + 1) & 0xFF
                next_tx = now + period
                tel = pump()
                if tel is None:
                    continue
                if tel.status & (STALL | DRIVER_FAULT):
                    abort = 'ESC status %s at %.1f %%' % (tel.status_names(), pct)
                    break
                if tel.voltage_v and tel.voltage_v < args.min_voltage:
                    abort = 'pack %.2f V below %.2f V' % (tel.voltage_v, args.min_voltage)
                    break
                if tel.rpm(args.poles) > args.max_rpm:
                    abort = '%.0f rpm above %.0f' % (tel.rpm(args.poles), args.max_rpm)
                    break
            if abort:
                break
    except KeyboardInterrupt:
        abort = 'interrupted'
    finally:
        try:
            for _ in range(args.stop_frames):
                port.write(build_ctrl(seq, args.node, 0, True, args.compact))
                seq = (seq + 1) & 0xFF
                time.sleep(period)
                pump()
        finally:
            port.close()

    if not rows:
        print('no TEL frame decoded: check parity, wiring and the node address')
        return 1

    print('%-8s %6s %5s %-9s %-16s %7s %6s %6s %6s' % (
        't(s)', 'pct', 'duty%', 'state', 'status', 'rpm', 'erpm', 'A', 'V'))
    for stamp, pct, tel in rows[::max(1, len(rows) // 60)]:
        print('%-8.3f %6.1f %5.1f %-9s %-16s %7.0f %6d %6.1f %6.2f' % (
            stamp, pct, tel.duty_percent(), STATE_NAMES.get(tel.state, '?'),
            tel.status_names(), tel.rpm(args.poles), tel.erpm,
            tel.current_a, tel.voltage_v))

    if args.csv:
        with open(args.csv, 'w', encoding='utf-8') as out:
            out.write('t,throttle,state,status,duty_percent,rpm,erpm,current_A,voltage_V,temp_C,last_seq\n')
            for stamp, pct, tel in rows:
                out.write('%.4f,%.1f,%d,%d,%.2f,%.1f,%d,%.2f,%.2f,%d,%d\n' % (
                    stamp, pct, tel.state, tel.status, tel.duty_percent(),
                    tel.rpm(args.poles), tel.erpm, tel.current_a,
                    tel.voltage_v, tel.temp_c, tel.last_seq))
        print('CSV: %s' % args.csv)

    peak = max(tel.rpm(args.poles) for _s, _p, tel in rows)
    print('frames=%d peak_rpm=%.0f' % (len(rows), peak))
    if abort:
        print('ABORT: %s' % abort)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
