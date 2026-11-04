#!/usr/bin/env python3
"""Read AI8051U memory over the bench RX command channel.

    # list symbols from the linker map
    python3 tools/dbg/read_mem.py --map firmware/DirectApp/Listings/BenchRun/AI8051U_BenchRun.map --list

    # find a symbol
    python3 tools/dbg/read_mem.py --map ... --find zero_crosses

    # watch a variable (repeats until Ctrl-C)
    python3 tools/dbg/read_mem.py --port /dev/ttyUSB0 --watch commutation_interval

    # raw read by address
    python3 tools/dbg/read_mem.py --port /dev/ttyUSB0 --read 0x011E5 4

Why the symbol table lives here and not on the target
-----------------------------------------------------
The firmware implements exactly one read primitive: "give me N bytes at this
24-bit address".  It knows nothing about variable names.  The host parses the
Keil .map file, so watching an arbitrary variable costs zero firmware code and
zero RAM, and the addresses follow every rebuild automatically instead of
drifting the way a hand-maintained address table does.

Read-only on purpose: writing memory or registers during bring-up can destroy
hardware, and stopping the PWM while a channel is enabled has already latched a
half bridge on the sibling project (docs/SERIAL_DEBUG_RATIONALE.md section 4).
There is no write command and no pause command.

Protocol: see docs/SERIAL_DEBUG.md section 5.5.  Firmware side is
directAppBenchDiagRxPoll() in firmware/Src/bench_run.c.
"""
from __future__ import annotations

import argparse
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
VENDOR = REPO / "tools" / "flash" / "vendor"

sys.path.insert(0, str(HERE))
import mapfile                                                    # noqa: E402
import protocol                                                   # noqa: E402

BAUD = 230400
# The BenchRun map is the one that matches base_diag, which is the image that
# has the RX channel.  Defaulting it means a watch command is one line instead
# of two, which matters when the thing being debugged is a spinning motor.
DEFAULT_MAP = (REPO / "firmware" / "DirectApp" / "Listings" / "BenchRun"
               / "AI8051U_BenchRun.map")
# Longest response is 5+64+1 = 70 bytes; at 232558 Bd that is ~3.0 ms on the
# wire, so 200 ms is a very generous timeout for one round trip.
RESPONSE_TIMEOUT_S = 0.2
RETRIES = 2


class Reader:
    """Synchronous request/response over a serial port."""

    def __init__(self, port: str, baud: int = BAUD, verbose: bool = False):
        sys.path.insert(0, str(VENDOR))
        import serial                                             # noqa: F401
        self.ser = serial.Serial(port, baud, timeout=0.02)
        self.parser = protocol.ResponseParser()
        self.verbose = verbose

    def close(self) -> None:
        try:
            self.ser.close()
        except Exception:                                        # noqa: BLE001
            pass

    def _transact(self, request: bytes, want_cmd: int):
        """Send one request and return the matching response dict, or None."""
        self.parser = protocol.ResponseParser()   # drop any stale partial frame
        self.ser.write(request)
        self.ser.flush()
        deadline = time.monotonic() + RESPONSE_TIMEOUT_S
        while time.monotonic() < deadline:
            chunk = self.ser.read(256)
            if not chunk:
                continue
            for frame in self.parser.feed(chunk):
                if self.verbose:
                    print("  <- cmd=0x%02X status=%d len=%d"
                          % (frame["cmd"], frame["status"], len(frame["data"])))
                if frame["cmd"] == want_cmd:
                    return frame
        return None

    def read_mem(self, space: int, addr: int, length: int) -> bytes:
        """Read `length` bytes.  Raises RuntimeError on timeout or bad status."""
        request = protocol.build_read_mem(space, addr, length)
        for attempt in range(RETRIES + 1):
            frame = self._transact(request, protocol.CMD_READ_MEM)
            if frame is None:
                if attempt < RETRIES:
                    continue
                raise RuntimeError(
                    "no response after %d attempts (is base_diag flashed, and "
                    "is the adapter TX wired to board P3.0?)" % (RETRIES + 1))
            status = frame["status"]
            if status == protocol.STATUS_OK:
                if len(frame["data"]) != length:
                    raise RuntimeError("asked for %d bytes, got %d"
                                       % (length, len(frame["data"])))
                return frame["data"]
            if status == protocol.STATUS_RANGE:
                raise RuntimeError("address out of range for this space")
            if status == protocol.STATUS_UNKNOWN:
                raise RuntimeError("firmware does not know that command")
            if status == protocol.STATUS_BADARG:
                raise RuntimeError("bad length")
            raise RuntimeError("unexpected status %d" % status)
        raise RuntimeError("unreachable")

    def ping(self) -> int:
        frame = self._transact(protocol.build_ping(), protocol.CMD_PING)
        if frame is None:
            raise RuntimeError("no PING response")
        if frame["status"] != protocol.STATUS_OK:
            raise RuntimeError("PING status %d" % frame["status"])
        return frame["data"][0] if frame["data"] else 0


def decode_value(raw: bytes) -> int:
    """Little-endian, as the target stores it."""
    value = 0
    for i, byte in enumerate(raw):
        value |= byte << (8 * i)
    return value


def resolve(map_path: str, name: str):
    """(space, addr, size) for a symbol, or None."""
    seg = mapfile.find(map_path, name)
    if seg is None:
        return None
    segment, addr = seg
    high, _max = mapfile.space_base(segment)
    if high is None:
        return None                       # CODE / BIT: not readable this way
    return high, addr


def cmd_list(map_path: str) -> int:
    table = mapfile.load(map_path)
    for name in sorted(table):
        segment, addr = table[name]
        high, _ = mapfile.space_base(segment)
        mark = " " if high is None else "*"
        print("%s %-6s 0x%04X  %s" % (mark, segment, addr, name))
    print("\n* = readable with --watch / --read "
          "(DATA/EDATA/HDATA/XDATA; CODE and BIT are not)")
    return 0


def cmd_find(map_path: str, needle: str) -> int:
    hits = mapfile.search(map_path, needle)
    if not hits:
        print("no symbol contains %r" % needle, file=sys.stderr)
        return 1
    for name, segment, addr in hits:
        high, _ = mapfile.space_base(segment)
        mark = " " if high is None else "*"
        print("%s %-6s 0x%04X  %s" % (mark, segment, addr, name))
    return 0


def cmd_read(port: str, space: int, addr: int, length: int,
             verbose: bool) -> int:
    reader = Reader(port, verbose=verbose)
    try:
        data = reader.read_mem(space, addr, length)
    finally:
        reader.close()
    print(" ".join("%02X" % b for b in data))
    if length in (1, 2, 4):
        print("= %d (0x%X)" % (decode_value(data), decode_value(data)))
    return 0


# Default widths for symbols whose .map type is known to be wider than a byte.
# The map only carries the segment and the address, not the C type, so a width
# guess is unavoidable for --watch.  Two bytes is the right default for the
# values this bench cares about (counters, intervals, duties); --width overrides
# it for the rare byte-sized flag.
DEFAULT_WIDTH = 2
MAX_CHUNK = 64          # BENCH_RX_MAX_LEN in firmware/Src/bench_run.c


def plan_reads(targets):
    """Merge targets into as few READ_MEM requests as possible.

    targets: [(name, space, addr, length), ...]

    One request per variable is simplest but wasteful: the bench values of
    interest sit next to each other in EDATA, so three 2-byte reads become one
    8-byte read.  Fewer round trips also means the samples are closer together
    in time, which matters when comparing commutation_interval against
    average_interval during a desync.

    Returns [(space, base, length, [(name, offset, length), ...]), ...].
    A target is merged only when it shares the space and starts within the
    current span, and the span never exceeds MAX_CHUNK.
    """
    by_space = {}
    for name, space, addr, length in targets:
        by_space.setdefault(space, []).append((addr, length, name))

    plan = []
    for space, items in sorted(by_space.items()):
        items.sort()
        cur_base = None
        cur_end = 0
        members = []
        for addr, length, name in items:
            if cur_base is not None and addr + length <= cur_base + MAX_CHUNK \
                    and addr >= cur_base:
                # extends the current span
                members.append((name, addr - cur_base, length))
                cur_end = max(cur_end, addr + length)
                continue
            if members:
                plan.append((space, cur_base, cur_end - cur_base, members))
            cur_base = addr
            cur_end = addr + length
            members = [(name, 0, length)]
        if members:
            plan.append((space, cur_base, cur_end - cur_base, members))
    return plan


def cmd_watch(port: str, map_path: str, names, width, interval: float,
              verbose: bool, duration: float = 0.0) -> int:
    """Watch one or more variables.  All samples in a row come from one sweep."""
    targets = []
    for name in names:
        sym = resolve(map_path, name)
        if sym is None:
            print("symbol %r not found, or it lives in CODE/BIT" % name,
                  file=sys.stderr)
            return 1
        space, addr = sym
        targets.append((name, space, addr, width if width else DEFAULT_WIDTH))

    plan = plan_reads(targets)
    reader = Reader(port, verbose=verbose)

    print("watching %d symbol(s) in %d read(s) per sample, Ctrl-C to stop"
          % (len(targets), len(plan)))
    for space, base, length, members in plan:
        print("  read space=0x%02X base=0x%04X len=%d -> %s"
              % (space, base, length,
                 ", ".join("%s@+%d(%dB)" % (n, off, ln) for n, off, ln in members)))
    print()

    header = "  ".join("%-14s" % n for n in names)
    print("%-8s  %s" % ("t(s)", header))

    t0 = time.monotonic()
    try:
        while True:
            if duration > 0 and (time.monotonic() - t0) >= duration:
                print("\ncaptured %.1f s" % duration)
                return 0
            values = {}
            for space, base, length, members in plan:
                blob = reader.read_mem(space, base, length)
                for name, off, ln in members:
                    values[name] = decode_value(blob[off:off + ln])
            elapsed = time.monotonic() - t0
            cells = []
            for name in names:
                v = values.get(name)
                cells.append("%-14s" % ("-" if v is None else "%d" % v))
            print("%-8.1f  %s" % (elapsed, "  ".join(cells)))
            time.sleep(interval)
    except KeyboardInterrupt:
        print("\nstopped")
        return 0
    finally:
        reader.close()


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(
        description="Read AI8051U memory over the bench RX command channel.")
    ap.add_argument("--map", default=str(DEFAULT_MAP),
                    help="Keil .map file for symbol lookup "
                         "(default: %(default)s)")
    ap.add_argument("--port", help="serial device, e.g. /dev/ttyUSB0")
    ap.add_argument("--baud", type=int, default=BAUD)
    ap.add_argument("--list", action="store_true", help="list symbols")
    ap.add_argument("--find", metavar="SUBSTR", help="search symbol names")
    ap.add_argument("--read", metavar="ADDR",
                    help="raw read; address like 0x011E5 (space in the top byte)")
    ap.add_argument("--watch", metavar="SYM[,SYM...]",
                    help="repeat-read one or more variables (comma separated)")
    ap.add_argument("--width", type=int,
                    help="bytes to read in --watch (default 2)")
    ap.add_argument("--interval", type=float, default=0.1,
                    help="seconds between --watch reads (default 0.1).  The "
                         "start-up failure happens in a fraction of a second, "
                         "so 0.5 s missed it entirely.")
    ap.add_argument("--duration", type=float, default=0.0,
                    help="stop after N seconds (0 = run until Ctrl-C)")
    ap.add_argument("--length", type=int, default=1,
                    help="bytes for --read (default 1)")
    ap.add_argument("--ping", action="store_true", help="check the link")
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args(argv)

    if args.list:
        if not args.map:
            ap.error("--list needs --map")
        return cmd_list(args.map)
    if args.find:
        if not args.map:
            ap.error("--find needs --map")
        return cmd_find(args.map, args.find)
    if args.ping:
        if not args.port:
            ap.error("--ping needs --port")
        reader = Reader(args.port, args.baud, args.verbose)
        try:
            print("PING ok, firmware protocol version %d" % reader.ping())
        except RuntimeError as exc:
            print("FAILED: %s" % exc, file=sys.stderr)
            return 1
        finally:
            reader.close()
        return 0
    if args.read is not None:
        if not args.port:
            ap.error("--read needs --port")
        try:
            addr = int(args.read, 0)
        except ValueError:
            ap.error("--read wants a number, got %r" % args.read)
        space = (addr >> 16) & 0xFF
        if space not in (0x00, 0x01, 0x02):
            ap.error("top byte of the address must be 0x00 (DATA), "
                     "0x01 (EDATA) or 0x02 (XDATA); got 0x%02X" % space)
        try:
            return cmd_read(args.port, space, addr & 0xFFFF, args.length,
                            args.verbose)
        except RuntimeError as exc:
            print("FAILED: %s" % exc, file=sys.stderr)
            return 1
    if args.watch:
        if not args.port:
            ap.error("--watch needs --port")
        if not Path(args.map).is_file():
            ap.error("map file not found: %s\n"
                     "Build first (cd firmware/DirectApp && "
                     "python3 tools/build_variants.py base_diag) or pass --map."
                     % args.map)
        names = [n.strip() for n in args.watch.split(",") if n.strip()]
        if not names:
            ap.error("--watch needs at least one symbol name")
        try:
            return cmd_watch(args.port, args.map, names, args.width,
                             args.interval, args.verbose, args.duration)
        except RuntimeError as exc:
            print("FAILED: %s" % exc, file=sys.stderr)
            return 1

    ap.print_help()
    return 2


if __name__ == "__main__":
    raise SystemExit(main())
