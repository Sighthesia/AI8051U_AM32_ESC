#!/usr/bin/env python3
"""Read, check and save AM32 parameters over the ESC bus (the AC-03 entry).

Link (docs/ESC_BUS_EXTERNAL_RX.md): USB UART TX -> ESC P1.6/CN3.2 (RX); ESC
P1.7/CN3.1 (open drain) -> USB UART RX; GND; 500000 baud 8-O-1.  P1.7 only
sinks, so R30/R2 on the FC board is the pull-up; unplug the FC TX from CN3.2.

Only PARAM_REQ is sent (READ/WRITE/SAVE/RELOAD): no CTRL path, so no throttle.
Everything is validated before the port opens.  WRITE stages one byte; SAVE
persists it and takes effect after a power cycle.  SAVE stalls the CPU for
4-6 ms and needs an idle node, so it gets a 100 ms timeout.  A failed set sends
RELOAD to discard the staged bytes.  node_address answers on the old address
until the power cycle.

  configure.py --port DEV --node 3 get|set|reload ...

Exit codes: 0 success, 1 device/link failure, 2 rejected command line.
"""

import argparse
import os
import sys
import time
from collections import Counter, namedtuple

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.dont_write_bytecode = True  # the repository tracks __pycache__/gen_vectors*.pyc
import gen_vectors as wire

BAUD, FC = wire.BAUD, wire.FC
NODE_MIN, NODE_MAX = 1, 6
OP_READ, OP_WRITE, OP_SAVE, OP_RELOAD = range(4)
OP_NAME = ("READ", "WRITE", "SAVE", "RELOAD")
STATUS = {0: "OK", 1: "offset out of range", 2: "read-only", 3: "node is armed",
          4: "value out of range", 5: "flash write refused (range)", 6: "unknown op",
          7: "flash erase failed", 8: "flash byte write failed", 9: "flash read-back mismatch"}
PARAM_RSP_LEN = 6
READ_TIMEOUT = 0.020        # protocol section 5.4: one transaction per 20 ms
SAVE_TIMEOUT = 0.100        # 4-6 ms erase plus the missed superframes
ATTEMPTS = 3

Param = namedtuple("Param", "name offset low high even", defaults=(False,))
# AM32 EEPROM byte offsets (docs/ESC_BUS_PROTOCOL.md section 5); battery_cells
# is capped at 9 to stay inside this board's pack voltage scaling.
PARAMS = tuple(Param(*row) for row in (
    ("direction", 17, 0, 1), ("sine_start", 19, 0, 1),
    ("complementary_pwm", 20, 0, 1), ("variable_pwm", 21, 0, 1),
    ("stuck_rotor", 22, 0, 1), ("advance", 23, 0, 3),
    ("pwm_khz", 24, 8, 48), ("startup_power", 25, 50, 150),
    ("motor_kv", 26, 1, 255), ("motor_poles", 27, 2, 32, True),
    ("brake_on_stop", 28, 0, 1), ("stall_protection", 29, 0, 1),
    ("beep_volume", 30, 0, 11), ("low_voltage_cutoff", 36, 0, 1),
    ("low_cell_voltage", 37, 0, 100), ("sine_changeover", 40, 5, 25),
    ("drag_brake", 41, 1, 10), ("driving_brake", 42, 1, 10),
    ("current_limit", 44, 0, 99), ("sine_power", 45, 1, 10),
    ("auto_advance", 47, 0, 1), ("voltage_divider", 181, 20, 250),
    ("mv_per_amp", 182, 10, 250), ("current_offset", 183, 0, 250),
    ("battery_cells", 184, 1, 9), ("startup_duty_percent", 185, 10, 100),
    ("node_address", 186, 1, 6),
))
BY_NAME = {param.name: param for param in PARAMS}
BY_OFFSET = {param.offset: param for param in PARAMS}

class UsageError(Exception):
    """Command line rejected; raised before the port is opened."""

class ConfigError(Exception):
    """Link or device failure."""

def allowed(param):
    return ("even %d..%d" if param.even else "%d..%d") % (param.low, param.high)

def label(op, offset):
    if op in (OP_SAVE, OP_RELOAD):
        return OP_NAME[op]
    return "%s %s" % (OP_NAME[op], BY_OFFSET[offset].name if offset in BY_OFFSET
                      else "offset %d" % offset)

def parse_value(param, text):
    try:
        value = int(text, 10)
    except ValueError:
        raise UsageError("%s=%r is not an integer (allowed: %s)"
                         % (param.name, text, allowed(param))) from None
    if not param.low <= value <= param.high or (param.even and value % 2):
        raise UsageError("%s=%d is out of range %s" % (param.name, value, allowed(param)))
    return value

def describe(param, value):
    if param.name == "motor_kv":
        return "%d (%d KV)" % (value, 40 * value + 20)
    if param.name == "low_cell_voltage":
        return "%d (%.2f V/cell)" % (value, 2.50 + value / 100.0)
    if param.name == "current_limit":
        return "0 (off)" if value == 0 else "%d A" % value
    if param.name == "mv_per_amp":
        return "%d mV/A" % value
    if param.name == "current_offset":
        return "%d mV" % value
    return "%d" % value

def take_frame(buf, rejects):
    """Extract one complete, CRC-valid frame; drop one byte on every rejection."""
    while True:
        index = buf.find(b"\xB5\xEB") if len(buf) >= 2 else -1
        if index < 0:
            if buf[-1:] == b"\xB5":
                del buf[:-1]
            else:
                buf.clear()
            return None
        del buf[:index]
        if len(buf) < wire.HEADER_LEN:
            return None
        if buf[5] > wire.MAX_PAYLOAD:
            rejects["length"] += 1
            del buf[0]
            continue
        total = wire.HEADER_LEN + buf[5] + wire.CRC_LEN
        if len(buf) < total:
            return None
        try:
            frame = wire.parse_frame(bytes(buf[:total]))
        except ValueError as exc:
            rejects["crc" if "crc" in str(exc) else "invalid"] += 1
            del buf[0]
            continue
        del buf[:total]
        return frame

def match(frame, node, op, offset, seq, stats):
    """Return (status, value) for our reply; count and drop everything else."""
    msg_type, src, dst, frame_seq, payload = frame
    if src == FC:                                   # R30 loopback of our own frame
        stats["echo"] += 1
        return None
    if src != node or dst != FC or msg_type != wire.TYPES["PARAM_RSP"]:
        stats["foreign"] += 1
        return None
    # Section 5.2: op, param, status, value at 3-4 (little-endian), rsv at 5.
    if len(payload) != PARAM_RSP_LEN or payload[5] != 0:
        stats["malformed"] += 1
        return None
    if payload[0] != op or payload[1] != offset:
        stats["unmatched"] += 1
        return None
    if frame_seq != seq:
        stats["wrong_seq"] += 1
        return None
    return payload[2], payload[3] | (payload[4] << 8)

def transact(port, node, op, offset, value, state):
    timeout = SAVE_TIMEOUT if op == OP_SAVE else READ_TIMEOUT
    stats, rejects = Counter(), Counter()
    for _ in range(ATTEMPTS):
        seq = state["tx"]
        state["tx"] = (seq + 1) & 0xFF
        request = wire.build_frame("PARAM_REQ", FC, node, seq,
                                   [op, offset, 0, value & 0xFF, (value >> 8) & 0xFF])
        port.reset_input_buffer()
        try:
            port.write(request)
        except OSError as exc:
            raise ConfigError("write failed: %s" % exc) from exc
        buf = bytearray()
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            port.timeout = max(deadline - time.monotonic(), 0.0)
            chunk = port.read(1)
            if not chunk:
                continue
            buf.append(chunk[0])
            while True:
                frame = take_frame(buf, rejects)
                if frame is None:
                    break
                reply = match(frame, node, op, offset, seq, stats)
                if reply is not None:
                    return reply
    raise ConfigError("no PARAM_RSP from node %d for %s after %d attempts of %.0f ms; "
                      "echo=%d foreign=%d unmatched=%d wrong_seq=%d malformed=%d bad_crc=%d"
                      % (node, label(op, offset), ATTEMPTS, timeout * 1000.0, stats["echo"],
                         stats["foreign"], stats["unmatched"], stats["wrong_seq"],
                         stats["malformed"], rejects["crc"]))


class MavlinkSerial:
    """ESC bus through the flight controller's SERIAL_CONTROL bridge.

    The ESC's CN3 pins are not reachable with a USB UART here, so the flight
    controller relays bytes instead: MAVLink SERIAL_CONTROL on SERIAL3 hands raw
    bytes to the ESC and returns whatever the ESC sends back. That needs the
    flight controller to expose SERIAL3 (SERVO_ESCB_PASS) instead of running its
    own control loop, otherwise two writers share one wire.

    Exposes the same write/reset_input_buffer/read trio as a pyserial port so the
    transaction code above is shared, not duplicated.
    """

    DEVICE = 103          # SERIAL_CONTROL_SERIAL3
    FLAG_RESPOND = 2
    FLAG_REPLY = 1
    FETCH_TIMEOUT_MS = 60

    def __init__(self, path, baud, conn=None):
        self.baud = baud
        self._buf = bytearray()
        if conn is None:
            os.environ.setdefault("MAVLINK20", "1")
            try:
                from pymavlink import mavutil
            except ImportError as exc:
                raise ConfigError("the mavlink transport needs pymavlink: %s" % exc) from exc
            try:
                conn = mavutil.mavlink_connection(path, baud=115200, source_system=255,
                                                  robust_parsing=True)
            except OSError as exc:
                raise ConfigError("cannot open %s: %s" % (path, exc)) from exc
            heartbeat = conn.wait_heartbeat(timeout=10)
            if heartbeat is None:
                conn.close()
                raise ConfigError("no flight controller heartbeat on %s" % path)
            armed = mavutil.mavlink.MAV_MODE_FLAG_SAFETY_ARMED
            if heartbeat.base_mode & armed:
                conn.close()
                raise ConfigError("flight controller reports armed; refusing to configure")
            self.mavlink = mavutil.mavlink
            self.sysid = heartbeat.get_srcSystem()
        else:
            self.mavlink = conn.mavlink
            self.sysid = 1
        self.conn = conn

    def _fetch(self, payload=b""):
        data = bytearray(70)
        data[:len(payload)] = payload
        # baudrate 0: never call begin(). The port is already open at 500000
        # 8-O-1 by AP_ESCBase, and begin() would reset it to 8N1, which the ESC
        # replies (8-O-1) would no longer frame correctly.
        self.conn.mav.serial_control_send(
            self.DEVICE, self.FLAG_RESPOND, self.FETCH_TIMEOUT_MS, 0,
            len(payload), data)
        deadline = time.monotonic() + (self.FETCH_TIMEOUT_MS + 400) / 1000.0
        while time.monotonic() < deadline:
            msg = self.conn.recv_match(type=["SERIAL_CONTROL", "HEARTBEAT"],
                                       blocking=True, timeout=0.05)
            if msg is None or msg.get_srcSystem() != self.sysid:
                continue
            if msg.get_type() == "HEARTBEAT":
                if msg.base_mode & self.mavlink.MAV_MODE_FLAG_SAFETY_ARMED:
                    raise ConfigError("flight controller armed during configuration")
                continue
            if not msg.flags & self.FLAG_REPLY:
                continue
            self._buf.extend(bytes(msg.data[:msg.count]))
            if self._buf:
                return

    def write(self, data):
        self._fetch(bytes(data))
        return len(data)

    def reset_input_buffer(self):
        self._buf.clear()

    def read(self, count):
        if not self._buf:
            self._fetch()
        taken = bytes(self._buf[:count])
        del self._buf[:count]
        return taken

    def close(self):
        self.conn.close()


def open_port(args):
    if args.transport == "mavlink":
        return MavlinkSerial(args.port, BAUD)
    sys.path.insert(0, os.path.join(HERE, "..", "flash", "vendor"))
    try:
        import serial
        port = serial.Serial(args.port, BAUD, bytesize=8, parity=serial.PARITY_ODD,
                             stopbits=1, timeout=0.002, write_timeout=1.0)
    except (ImportError, OSError) as exc:
        raise ConfigError("cannot open %s: %s (needs pyserial)" % (args.port, exc)) from exc
    return port

def checked(port, node, op, offset, value, state):
    status, readback = transact(port, node, op, offset, value, state)
    if status:
        raise ConfigError("node refused %s: status %d (%s), node holds %d"
                          % (label(op, offset), status, STATUS.get(status, "unknown"), readback))
    return readback

def build_plan(args):
    if not NODE_MIN <= args.node <= NODE_MAX:
        raise UsageError("--node %d is outside %d..%d" % (args.node, NODE_MIN, NODE_MAX))
    if not args.port:
        raise UsageError("give --port /dev/ttyUSB0 (a dedicated USB UART on the ESC bus) "
                         "or, with --transport mavlink, the flight controller's USB console")
    if args.command == "get":
        if not args.names:
            return list(PARAMS)
        for name in args.names:
            if name not in BY_NAME:
                raise UsageError("unknown parameter %r; run `configure.py list`" % name)
        return [BY_NAME[name] for name in args.names]
    if args.command == "set":
        items, seen = [], set()
        for text in args.assignments:
            name, sep, raw = text.partition("=")
            if not sep:
                raise UsageError("expected name=value, got %r" % text)
            name = name.strip()
            if name not in BY_NAME:
                raise UsageError("unknown parameter %r; run `configure.py list`" % name)
            if name in seen:
                raise UsageError("%s is given twice in one set" % name)
            seen.add(name)
            param = BY_NAME[name]
            items.append((param, parse_value(param, raw.strip())))
        return items
    if args.command == "reload":
        return []
    raise UsageError("unknown command %r" % args.command)

def cmd_set(port, node, plan, state):
    saved = False
    try:
        checked(port, node, OP_RELOAD, 0, 0, state)
        for param, value in plan:
            readback = checked(port, node, OP_WRITE, param.offset, value, state)
            if readback != value:
                raise ConfigError("node %d accepted WRITE %s=%d but reports %d"
                                  % (node, param.name, value, readback))
            print("staged   %-20s = %s" % (param.name, describe(param, value)))
        checked(port, node, OP_SAVE, 0, 0, state)
        saved = True
        checked(port, node, OP_RELOAD, 0, 0, state)
        print("saved    all staged bytes to flash (SAVE status 0)")
        bad = 0
        for param, value in plan:
            readback = checked(port, node, OP_READ, param.offset, 0, state)
            if readback == value:
                print("verified %-20s = %s" % (param.name, describe(param, readback)))
            else:
                bad += 1
                print("MISMATCH %-20s = %d, expected %d" % (param.name, readback, value))
        if bad:
            print("error: %d parameter(s) did not read back after SAVE" % bad, file=sys.stderr)
            return 1
        print("saved %d parameter(s) on node %d." % (len(plan), node))
        print("note: saved settings take effect after the ESC is power-cycled.")
        for param, value in plan:
            if param.name == "node_address":
                print("      node_address=%d: node %d keeps answering until then."
                      % (value, node))
        return 0
    except ConfigError as exc:
        print("error: %s" % exc, file=sys.stderr)
        print("note: %s with RELOAD ... "
              % ("re-reading the saved copy" if saved else "discarding staged writes"),
              end="", file=sys.stderr)
        try:
            checked(port, node, OP_RELOAD, 0, 0, state)
            print("ok", file=sys.stderr)
        except ConfigError as reload_exc:
            print("FAILED: %s" % reload_exc, file=sys.stderr)
            print("warning: the ESC RAM copy may still hold partial values; power-cycle "
                  "it before the next SAVE", file=sys.stderr)
        return 1

def execute(args):
    if args.command == "list":
        print("%-20s %3s  %s" % ("name", "off", "allowed"))
        for param in PARAMS:
            print("%-20s %3d  %s" % (param.name, param.offset, allowed(param)))
        print("\nKV = 40*raw + 20; low_cell_voltage = 2.50 V + raw/100. "
              "Current limiting remains locked until sensor gain calibration. "
              "WRITE stages one byte; SAVE persists it and applies after a power cycle.")
        return 0
    plan = build_plan(args)
    port = open_port(args)
    state = {"tx": 0}
    try:
        if args.command == "get":
            for param in plan:
                value = checked(port, args.node, OP_READ, param.offset, 0, state)
                print("%-20s @%3d  %s" % (param.name, param.offset, describe(param, value)))
            return 0
        if args.command == "set":
            return cmd_set(port, args.node, plan, state)
        checked(port, args.node, OP_RELOAD, 0, 0, state)
        print("reloaded: staged writes discarded, RAM copy re-read from flash")
        return 0
    finally:
        port.close()

def build_parser():
    parser = argparse.ArgumentParser(prog="configure.py", description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", metavar="DEV", help="USB UART on the ESC bus")
    parser.add_argument("--transport", choices=("serial", "mavlink"), default="serial",
                        help="serial: USB UART wired to CN3; mavlink: relay through the "
                             "flight controller's SERIAL3 bridge (default: serial)")
    parser.add_argument("--node", type=int, default=3, metavar="N",
                        help="node address 1..6 (default: 3, the release image)")
    commands = parser.add_subparsers(dest="command", metavar="command")
    commands.add_parser("list", help="print the parameter names, offsets and ranges")
    get = commands.add_parser("get", help="read parameters by name")
    get.add_argument("names", nargs="*", metavar="NAME", help="names (default: all)")
    set_cmd = commands.add_parser("set", help="write parameters, SAVE them and verify")
    set_cmd.add_argument("assignments", nargs="+", metavar="NAME=VALUE",
                         help="one or more parameters, validated before anything is sent")
    commands.add_parser("reload", help="discard staged writes, re-read the saved copy")
    return parser

def main(argv=None):
    parser = build_parser()
    args = parser.parse_args(argv)
    if not args.command:
        parser.error("a command is required: list, get, set or reload")
    try:
        return execute(args)
    except (UsageError, ConfigError) as exc:
        print("error: %s" % exc, file=sys.stderr)
        return 2 if isinstance(exc, UsageError) else 1
    except KeyboardInterrupt:
        print("interrupted", file=sys.stderr)
        return 130

if __name__ == "__main__":
    sys.exit(main())
