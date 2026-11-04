#!/usr/bin/env python3
"""Decode the AI8051U bench diagnostic stream.

    python3 tools/dbg/decode_frames.py --port /dev/ttyUSB0
    python3 tools/dbg/decode_frames.py --port /dev/ttyUSB0 --raw
    python3 tools/dbg/decode_frames.py --file capture.bin

The firmware sends a 33 byte binary frame once per poll interval (~0.5 s) and
plain text stage lines during boot.  This tool separates the two, verifies the
CRC and prints one aligned row per frame.

Frame layout (must match BENCH_DIAG_FRAME_LEN in firmware/Src/bench_run.c):

    off  size  field
      0     2  magic 0xA5 0xC3
      2     1  version
      3     1  flags: b0 ready, b1 started, b2 stopped, b3 armed,
                      b4 running, b5 old_routine, b6 nfault released
      4     1  step + 1
      5     1  PWMA_ENO
      6     1  PWMA_CCER1
      7     1  PWMA_CCER2
      8     1  PWMA_BKR
      9     1  stop reason
     10     2  zero_crosses
     12     2  commutation_interval
     14     2  waitTime
     16     2  duty_cycle_setpoint
     18     2  duty_cycle
     20     2  start count
     22     2  commutate count
     24     2  comparator ISR count
     26     2  TMR0 ISR count
     28     2  nfault longest streak
     30     2  reserved
     32     1  CRC-8 (poly 0x07, seed 0) over bytes 0..31

Baud rate is 230400 8N1.  The divisor is 10 MHz / N with integer N, so
230400 lands on 232558 (+0.94%); 460800 would be 476190 (+3.34%), which is
outside the 8N1 tolerance and produced garbled output on the bench.  See
docs/SERIAL_DEBUG_RATIONALE.md for why it is not 115200.
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

MAGIC = b"\xA5\xC3"
FRAME_LEN = 33
BAUD = 230400


def crc8(data: bytes, seed: int = 0) -> int:
    """CRC-8 with polynomial 0x07, seed 0 -- same routine the firmware uses.

    firmware/Src/functions.c:update_crc8() shifts left and XORs 0x07 on
    overflow, which is the standard CRC-8/ATM (poly 0x07, no reflection).
    """
    crc = seed
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = ((crc << 1) ^ 0x07) & 0xFF if crc & 0x80 else (crc << 1) & 0xFF
    return crc


def parse_frame(f: bytes) -> dict:
    """Decode one frame.  Assumes len(f) == FRAME_LEN and magic already checked."""
    return {
        "version": f[2],
        "ready": bool(f[3] & 0x01),
        "started": bool(f[3] & 0x02),
        "stopped": bool(f[3] & 0x04),
        "armed": bool(f[3] & 0x08),
        "running": bool(f[3] & 0x10),
        "old": bool(f[3] & 0x20),
        "nfault_released": bool(f[3] & 0x40),
        "step": f[4],
        "eno": f[5],
        "ccer1": f[6],
        "ccer2": f[7],
        "bkr": f[8],
        "stop": f[9],
        "zc": f[10] | (f[11] << 8),
        "ci": f[12] | (f[13] << 8),
        "wt": f[14] | (f[15] << 8),
        "sp": f[16] | (f[17] << 8),
        "dc": f[18] | (f[19] << 8),
        "start": f[20] | (f[21] << 8),
        "com": f[22] | (f[23] << 8),
        "cmp": f[24] | (f[25] << 8),
        "t0": f[26] | (f[27] << 8),
        "nl": f[28] | (f[29] << 8),
    }


HEADER = ("    zc     ci     wt    sp    dc  start    com    cmp     t0   nl "
          "step eno c1 c2 bkr  flags")


def format_row(d: dict) -> str:
    flags = "".join([
        "R" if d["ready"] else "-",
        "S" if d["started"] else "-",
        "X" if d["stopped"] else "-",
        "A" if d["armed"] else "-",
        "N" if d["running"] else "-",
        "O" if d["old"] else "-",
        "F" if d["nfault_released"] else "f",
    ])
    return ("%6d %6d %6d %5d %5d %6d %6d %6d %6d %4d "
            "%4d  %02X %02X %02X %02X  %s"
            % (d["zc"], d["ci"], d["wt"], d["sp"], d["dc"], d["start"],
               d["com"], d["cmp"], d["t0"], d["nl"], d["step"],
               d["eno"], d["ccer1"], d["ccer2"], d["bkr"], flags))


def feed(chunks, show_text: bool = True) -> int:
    """Consume a byte stream, print text lines as-is and decoded frames.

    Text and binary are interleaved and **the binary frame body contains
    printable bytes** (a 16 bit counter is very often 0x20-0x7E), so
    "printable means text" does not work -- that mistake silently ate whole
    frames.  The only reliable rule is position: a frame starts at MAGIC and is
    exactly FRAME_LEN bytes long.  So the parser keeps one buffer and:

      * when the buffer starts with MAGIC and has FRAME_LEN bytes, decode it;
      * otherwise, if the buffer starts with MAGIC but is short, wait;
      * otherwise, emit bytes as text until the next MAGIC appears.

    Text is therefore never assumed; it is whatever is left over between
    frames.  A partial frame at the end of a capture is reported, not silently
    dropped.
    """
    buf = bytearray()
    line = bytearray()
    frames = 0
    bad_crc = 0
    dropped = 0
    print(HEADER)
    print("  flags: R=ready S=started X=stopped A=armed N=running O=old_routine "
          "F=nfault released (lowercase f = asserted)")

    def flush_text():
        if not show_text:
            line.clear()
            return
        txt = line.decode("ascii", "replace")
        for piece in txt.split("\n"):
            piece = piece.rstrip("\r").strip()
            if piece:
                print("  | " + piece)
        line.clear()

    for chunk in chunks:
        buf.extend(chunk)
        while True:
            if buf[:2] == MAGIC:
                if len(buf) < FRAME_LEN:
                    break                      # wait for the rest
                frame = bytes(buf[:FRAME_LEN])
                del buf[:FRAME_LEN]
                if crc8(frame[:-1]) != frame[-1]:
                    bad_crc += 1
                    print("  ! CRC mismatch, frame dropped")
                    flush_text()
                    continue
                flush_text()
                print(format_row(parse_frame(frame)))
                frames += 1
                continue

            # Not at a magic.  Move everything up to the next magic into text.
            idx = buf.find(MAGIC)
            if idx == -1:
                # No magic at all: all of it is text, but keep the last byte in
                # case it is the first half of a magic split across chunks.
                take = max(0, len(buf) - 1)
                line.extend(buf[:take])
                del buf[:take]
                break
            line.extend(buf[:idx])
            del buf[:idx]

    flush_text()
    if buf:
        dropped = len(buf)
        print("  ! %d trailing byte(s) that never completed a frame" % dropped)
    print("\n%d frame(s), %d CRC error(s), %d incomplete byte(s)"
          % (frames, bad_crc, dropped))
    return 0 if bad_crc == 0 else 1


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Decode AI8051U bench diag frames.")
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument("--port", help="serial device, e.g. /dev/ttyUSB0")
    src.add_argument("--file", type=Path, help="capture file to decode")
    ap.add_argument("--baud", type=int, default=BAUD,
                    help="baud rate (default: %d)" % BAUD)
    ap.add_argument("--no-text", action="store_true",
                    help="suppress the interleaved text lines")
    ap.add_argument("--seconds", type=float, default=0,
                    help="stop after N seconds (0 = run until Ctrl-C)")
    args = ap.parse_args(argv)

    if args.file is not None:
        return feed([args.file.read_bytes()], show_text=not args.no_text)

    vendor = Path(__file__).resolve().parent.parent / "flash" / "vendor"
    sys.path.insert(0, str(vendor))
    try:
        import serial
    except ImportError:
        print("pyserial not found; expected the vendored copy at %s" % vendor,
              file=sys.stderr)
        return 2

    try:
        port = serial.Serial(args.port, args.baud, timeout=0.2)
    except Exception as exc:                                    # noqa: BLE001
        print("cannot open %s: %s" % (args.port, exc), file=sys.stderr)
        print("Is the adapter connected, and did you close any other terminal?",
              file=sys.stderr)
        return 2

    print("listening on %s at %d Bd, Ctrl-C to stop" % (args.port, args.baud))
    print("wiring: adapter RX <- board P3.1 (U4 pin 4), GND <- pin 2, "
          "leave pin 1 (5V) open")
    try:
        import time
        deadline = time.monotonic() + args.seconds if args.seconds else None
        def gen():
            while True:
                if deadline is not None and time.monotonic() > deadline:
                    return
                data = port.read(256)
                if data:
                    yield data
        return feed(gen(), show_text=not args.no_text)
    except KeyboardInterrupt:
        print("\nstopped")
        return 0
    finally:
        port.close()


if __name__ == "__main__":
    raise SystemExit(main())
