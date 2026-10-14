#!/usr/bin/env python3
"""Run a bounded production-image KISS throttle test.

Production images are intentionally silent; success means only that valid
frames were transmitted. Verify motor behavior on the oscilloscope.
"""

import argparse
import time


def crc8(data):
    crc = 0
    for value in data:
        crc ^= value
        for _ in range(8):
            crc = ((crc << 1) ^ 0x07) & 0xFF if crc & 0x80 else (crc << 1) & 0xFF
    return crc


def make_frame(throttle, counter, node):
    """9-byte broadcast frame, design doc 6.2 / AGENTS.md "串口油门":

        [0]   0x0F header
        [1..4] erpm[0..3]  per-node slots (the ESC only reads its own)
        [5]    throttle    0..255 -> 1000..2000 us, shared by all nodes
        [6]    counter
        [7]    throttle ^ counter
        [8]    crc8 over [0..7]

    `node` no longer selects a throttle slot - the throttle is shared - it is
    kept so callers keep naming the ESC they intend to drive.
    """
    erpm = [0, 0, 0, 0]
    body = bytes([0x0F, *erpm, throttle & 0xFF, counter & 0xFF,
                  (throttle ^ counter) & 0xFF])
    return body + bytes([crc8(body)])


def send_phase(port, throttle, seconds, counter, interval, node):
    end = time.monotonic() + seconds
    sent = 0
    while time.monotonic() < end:
        port.write(make_frame(throttle, counter, node))
        counter = (counter + 1) & 0xFF
        sent += 1
        time.sleep(interval)
    return counter, sent


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", default="/dev/ttyACM0")
    parser.add_argument("--node", type=int, choices=range(1, 7), default=1,
                        help="node slot; frame is broadcast to both nodes")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--throttle", type=int, default=30)
    parser.add_argument("--zero-seconds", type=float, default=3.0)
    parser.add_argument("--run-seconds", type=float, default=1.0)
    parser.add_argument("--final-zero-seconds", type=float, default=1.0)
    parser.add_argument("--interval-ms", type=float, default=5.0)
    args = parser.parse_args()

    if not 0 <= args.throttle <= 255:
        parser.error("--throttle must be 0..255")
    if args.interval_ms <= 0:
        parser.error("--interval-ms must be positive")

    try:
        import serial
    except ImportError:
        parser.error("pyserial required: python3 -m pip install pyserial")

    counter = 0
    interval = args.interval_ms / 1000.0
    try:
        with serial.Serial(args.port, args.baud, timeout=0.05,
                           write_timeout=2) as port:
            port.reset_input_buffer()
            counter, zero_sent = send_phase(
                port, 0, args.zero_seconds, counter, interval, args.node)
            counter, run_sent = send_phase(
                port, args.throttle, args.run_seconds, counter, interval, args.node)
            counter, final_sent = send_phase(
                port, 0, args.final_zero_seconds, counter, interval, args.node)
            port.flush()
    except Exception as exc:
        parser.error(str(exc))

    print("sent valid KISS frames: zero=%d run=%d final-zero=%d total=%d" %
          (zero_sent, run_sent, final_sent, zero_sent + run_sent + final_sent))
    print("sequence: zero %.3fs -> throttle=%d %.3fs -> zero %.3fs" %
          (args.zero_seconds, args.throttle, args.run_seconds,
           args.final_zero_seconds))
    print("production is silent; verify ENABLE, nFAULT, PWM, and phase waveforms on the scope")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
