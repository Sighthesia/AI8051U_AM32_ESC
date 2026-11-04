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
import collections
import os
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
# 触发后固件可能正处在换相超时兜底状态，主循环被占满，响应会明显变慢。
# 记录期用一个更宽松的超时，否则最需要的数据全部超时丢失。
RESPONSE_TIMEOUT_AFTER_TRIGGER_S = 0.15
RESPONSE_TIMEOUT_S = 0.012  # 26 bytes per round trip is 1.12 ms at
                            # 232558 Bd; 12 ms is a 10x margin.  This
                            # is the per-attempt cap, so it also bounds
                            # how long a miss costs before the retry.
RETRIES = 2


class Reader:
    """Synchronous request/response over a serial port."""

    def __init__(self, port: str, baud: int = BAUD, verbose: bool = False):
        sys.path.insert(0, str(VENDOR))
        self.port = port
        self.baud = baud
        self.parser = protocol.ResponseParser()
        self.verbose = verbose
        # Do not fail here if the port is not there yet.  On this bench the
        # USB-serial adapter is powered from the board, so /dev/ttyUSB0 does not
        # even exist until the board is powered -- which is exactly the ordering
        # a start-up capture needs.  Opening is therefore retried by the caller.
        self.ser = None
        self.reopen()

    @property
    def is_open(self) -> bool:
        return self.ser is not None

    def reopen(self) -> bool:
        """Re-open the port after a USB re-enumeration, or return False.

        Powering the board can drop the adapter off the bus, and a USB-serial
        device that disappears takes /dev/ttyUSB0 with it.  Silently retrying
        the same closed handle would then fail forever.
        """
        try:
            self.close()
        except Exception:                                        # noqa: BLE001
            pass
        try:
            import serial
            self.ser = serial.Serial(self.port, self.baud, timeout=0.005)
            self.parser = protocol.ResponseParser()
            return True
        except Exception:                                        # noqa: BLE001
            self.ser = None
            return False

    def flush_input(self) -> None:
        """Drop whatever is already buffered.

        The board prints its banner and stage lines at boot, and the pins are
        undefined for a moment on power-up, so the first bytes after power-on
        are noise.  The parser resynchronises on the magic anyway, but not
        flushing just wastes the receive window on garbage.
        """
        if self.ser is None:
            return
        try:
            self.ser.reset_input_buffer()
        except Exception:                                        # noqa: BLE001
            pass
        self.parser = protocol.ResponseParser()

    def close(self) -> None:
        try:
            if self.ser is not None:
                self.ser.close()
        except Exception:                                        # noqa: BLE001
            pass
        self.ser = None

    def _transact(self, request: bytes, want_cmd: int, timeout: float = None):
        """Send one request and return the matching response dict, or None."""
        if self.ser is None:
            raise RuntimeError("port %s is not open" % self.port)
        self.parser = protocol.ResponseParser()   # drop any stale partial frame
        self.ser.write(request)
        self.ser.flush()
        deadline = time.monotonic() + (RESPONSE_TIMEOUT_S if timeout is None
                                       else timeout)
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

    def read_mem(self, space: int, addr: int, length: int,
                 timeout: float = None) -> bytes:
        """Read `length` bytes.  Raises RuntimeError on timeout or bad status."""
        request = protocol.build_read_mem(space, addr, length)
        for attempt in range(RETRIES + 1):
            frame = self._transact(request, protocol.CMD_READ_MEM, timeout)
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
    """Big-endian -- Keil C251 is a big-endian target.

    This used to decode little-endian, which silently produced plausible-looking
    but wrong numbers: a 16-bit value read as [0x01, 0x2C] came out as 0x2C01
    instead of 0x012C.  The samples looked like noise (zero_crosses jumping
    3328 -> 3072 -> 10240) and the resulting analysis chased a parser problem
    that did not exist.  The tell is that the target's own arithmetic becomes
    impossible: average_interval was reported around 15000 us, i.e. 90 rpm,
    while the motor was audibly running at far higher speed.

    Verified on the bench: decoding big-endian turns zero_crosses into a clean
    +30 per sample and average_interval into ~150 us.
    """
    value = 0
    for byte in raw:
        value = (value << 8) | byte
    return value


def resolve(map_path: str, name: str):
    """(space, addr, size) for a symbol, or None.

    The size comes from the map's type column, so a caller that does not pass an
    explicit --width gets the symbol's real width instead of a global guess.
    """
    seg = mapfile.find(map_path, name)
    if seg is None:
        return None
    segment, addr, size = seg
    high, _max = mapfile.space_base(segment)
    if high is None:
        return None                       # CODE / BIT: not readable this way
    return high, addr, size


def cmd_list(map_path: str) -> int:
    table = mapfile.load(map_path)
    for name in sorted(table):
        segment, addr, size = table[name]
        high, _ = mapfile.space_base(segment)
        mark = " " if high is None else "*"
        print("%s %-6s 0x%04X  %-5s %s"
              % (mark, segment, addr, size if size else "-", name))
    print("\n* = readable with --watch / --read "
          "(DATA/EDATA/HDATA/XDATA; CODE and BIT are not)")
    return 0


def cmd_find(map_path: str, needle: str) -> int:
    hits = mapfile.search(map_path, needle)
    if not hits:
        print("no symbol contains %r" % needle, file=sys.stderr)
        return 1
    for name, segment, addr, size in hits:
        high, _ = mapfile.space_base(segment)
        mark = " " if high is None else "*"
        print("%s %-6s 0x%04X  %-5s %s"
              % (mark, segment, addr, size if size else "-", name))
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
              verbose: bool, duration: float = 0.0,
              csv_path: str | None = None,
              buffer_s: float = 0.0,
              start_when: str = "") -> int:
    """Sample immediately, retrying silently until the target answers.

    There is deliberately no "wait for power-on" gate.  Gating on PING did not
    work in practice: the adapter can drop off the bus when the board is
    powered, the pins are undefined for a moment at power-up, and the board
    prints its banner right after reset -- so the very byte the gate was
    waiting for arrived mixed with noise, and the gate either timed out or
    poisoned the parser.

    Instead the loop simply samples as fast as it can and treats a missing
    answer as "not up yet": the sweep is discarded, a status dot is printed at
    most once a second, and sampling continues.  Power-cycling at any moment
    during the run is therefore captured, which is what the start-up failure
    needs.  Every sweep flushes the receiver first, so banner text and the
    garbage from an undefined pin state cannot shift the response window.
    """
    targets = []
    for name in names:
        sym = resolve(map_path, name)
        if sym is None:
            print("symbol %r not found, or it lives in CODE/BIT" % name,
                  file=sys.stderr)
            return 1
        space, addr, size = sym
        targets.append((name, space, addr, width if width else (size or DEFAULT_WIDTH)))

    plan = plan_reads(targets)
    reader = Reader(port, verbose=verbose)

    print("watching %d symbol(s) in %d read(s) per sample, Ctrl-C to stop"
          % (len(targets), len(plan)))
    for space, base, length, members in plan:
        print("  read space=0x%02X base=0x%04X len=%d -> %s"
              % (space, base, length,
                 ", ".join("%s@+%d(%dB)" % (n, off, ln) for n, off, ln in members)))
    if interval > 0:
        print("  interval %.3f s (%.1f Hz)" % (interval, 1.0 / interval))
    else:
        print("  interval as fast as the link allows")
    if duration > 0:
        print("  will stop after %.1f s" % duration)
    print("  sampling now; power-cycle the board whenever you like")
    print()

    csv_file = None
    if csv_path:
        csv_file = open(csv_path, "w", encoding="utf-8")
        csv_file.write("t_s," + ",".join(names) + "\n")
        print("  recording to %s" % csv_path)

    header = "  ".join("%-14s" % n for n in names)
    print("%-8s  %s" % ("t(s)", header))

    t0 = time.monotonic()
    samples = 0          # recorded samples (what --duration counts)
    sweeps = 0           # every successful sweep, recorded or not
    misses = 0
    last_status = -1.0
    need_flush = True
    recorded = not start_when
    ring = collections.deque()
    rec_t0 = None
    event_at = None

    def emit(t_rel, values, quiet=False):
        nonlocal samples
        cells = ["%-14s" % ("-" if values.get(n) is None else "%d" % values[n])
                 for n in names]
        if not quiet:
            print("%-8.3f  %s" % (t_rel, "  ".join(cells)), flush=True)
        if csv_file:
            csv_file.write("%.4f," % t_rel
                           + ",".join(str(values.get(n, "")) for n in names)
                           + "\n")
            # flush() alone leaves the bytes in the OS cache; the operator
            # routinely power-cycles the board to end a run, and a hard power
            # cut has already cost one capture.  fsync makes each row durable.
            csv_file.flush()
            try:
                os.fsync(csv_file.fileno())
            except OSError:
                pass
        samples += 1

    try:
        while True:
            now = time.monotonic() - t0
            if recorded and rec_t0 is not None and duration > 0 \
                    and (time.monotonic() - rec_t0) >= duration:
                print("\ncaptured %.2f s, %d sample(s), %d miss(es)"
                      % (duration, samples, misses))
                return 0

            sweep_start = time.monotonic()
            values = {}
            try:
                # Flush only when the link was just (re)acquired, not every
                # sweep.  reset_input_buffer() costs a tcdrain round trip on
                # Linux, which dominated the sample interval (measured 10.5 ms
                # median instead of the ~1.5 ms the wire allows).
                if need_flush:
                    reader.flush_input()
                    need_flush = False
                # Once recording has started, a slow reply is still data worth
                # having: the fault being chased makes the firmware miss its
                # commutation deadline, which slows the serial poll too.
                tmo = RESPONSE_TIMEOUT_AFTER_TRIGGER_S if recorded else None
                for space, base, length, members in plan:
                    blob = reader.read_mem(space, base, length, tmo)
                    for name, off, ln in members:
                        values[name] = decode_value(blob[off:off + ln])
            except RuntimeError:
                misses += 1
                need_flush = True
                if now - last_status >= 1.0:
                    print("%-8.2f  ... waiting for the target (%d miss(es))"
                          % (now, misses), flush=True)
                    last_status = now
                time.sleep(0.005)
                continue
            except Exception:                                     # noqa: BLE001
                need_flush = True
                if not reader.reopen():
                    time.sleep(0.05)
                continue

            sweeps += 1
            elapsed = time.monotonic() - t0
            misses = 0
            last_status = -1.0

            if not recorded:
                # Sampling already runs; decide whether this sweep starts the
                # record.  The trigger is evaluated against live values, so a
                # condition like `zero_crosses>100` fires on the crossing sweep
                # itself, not one sample later.
                fired = False
                try:
                    fired = bool(eval(start_when, {"__builtins__": {}}, dict(values)))
                except Exception:                                # noqa: BLE001
                    pass
                if fired:
                    recorded = True
                    rec_t0 = time.monotonic()
                    event_at = elapsed
                    print("\n*** start-when fired at t=%.3f s: %s\n"
                          % (elapsed, start_when), flush=True)
                    # Replay the ring so the moments before the event survive.
                    # Keep it off stdout: replaying several seconds would bury
                    # the live samples that follow, which are the point.
                    n_ring = len(ring)
                    for t_ring, v_ring in ring:
                        emit(t_ring, v_ring, quiet=True)
                    ring.clear()
                    if n_ring:
                        print("    (replayed %d buffered sample(s) into the CSV)"
                              % n_ring, flush=True)
                    if n_ring:
                        print("    (replayed %d buffered sample(s) into the CSV, "
                              "%.2f..%.2f s)"
                              % (n_ring, ring_first if False else 0, 0)
                              if False else
                              "    (replayed %d buffered sample(s) into the CSV)"
                              % n_ring, flush=True)
                else:
                    ring.append((elapsed, dict(values)))
                    while ring and (elapsed - ring[0][0]) > buffer_s:
                        ring.popleft()
                    continue

            if recorded:
                if rec_t0 is None:
                    rec_t0 = time.monotonic()
                emit(elapsed, values)

            if interval > 0:
                spent = time.monotonic() - sweep_start
                if spent < interval:
                    time.sleep(interval - spent)
    except KeyboardInterrupt:
        print("\nstopped after %d sample(s), %d miss(es)" % (samples, misses))
        return 0
    finally:
        if csv_file:
            csv_file.close()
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
    ap.add_argument("--interval", type=float, default=0.0,
                    help="seconds between samples in --watch (default 0 = as "
                         "fast as the link allows, ~600 Hz).  A round trip is "
                         "26 bytes = 1.12 ms at 232558 Bd.")
    ap.add_argument("--csv", help="also write samples to this CSV file")
    ap.add_argument("--duration", type=float, default=0.0,
                    help="stop after N seconds of RECORDED samples (0 = run "
                         "until Ctrl-C).  Time spent waiting for the target "
                         "does not count.")
    ap.add_argument("--buffer", type=float, default=0.0,
                    help="keep this many seconds of samples in a ring buffer "
                         "BEFORE the first recorded sample is due, so the "
                         "moments just before an event are not lost.  Sampling "
                         "starts immediately either way; this only controls "
                         "what gets kept.")
    ap.add_argument("--start-when", default="",
                    help="record only once this expression first becomes true, "
                         "e.g. 'zero_crosses>100' or 'commutation_interval<200'. "
                         "Sampling runs continuously from the first reply, so "
                         "the transition itself is captured (with --buffer).")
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
                             args.interval, args.verbose, args.duration,
                             args.csv, args.buffer, args.start_when)
        except RuntimeError as exc:
            print("FAILED: %s" % exc, file=sys.stderr)
            return 1

    ap.print_help()
    return 2


if __name__ == "__main__":
    raise SystemExit(main())
