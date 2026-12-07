#!/usr/bin/env python3
"""No-hardware host tests for tools/escbus/configure.py.

The delivered CLI is driven through `configure.main()` with a fake pyserial
port backed by a small ESC model.  The model decodes requests with
`gen_vectors.parse_frame`, echoes the request sequence in every PARAM_RSP, and
records the exact operation order, so the tests can pin the contract rather
than the implementation details:

  * the shared golden bytes for PARAM_REQ / PARAM_RSP (section 5.2 layout),
  * exact SEQ echo matching and rejection of stale or foreign replies,
  * the full command line is validated before the port is opened,
  * `set` order is RELOAD, WRITE*, SAVE, RELOAD, READ* (verify),
  * a partial failure sends RELOAD and discards the staged bytes,
  * node_address keeps answering on the old address until the power cycle.

No serial port is opened and no CTRL frame is built or accepted.

Run:
    python3 -B tools/escbus/test_configure.py
"""

import contextlib
import io
import os
import sys
import time
import unittest
from collections import Counter, deque

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)
sys.dont_write_bytecode = True  # keep the tracked gen_vectors pyc untouched
import configure as cfg
import gen_vectors as wire


class Model:
    """Parameter half of one ESC node, for the fake serial port.

    Replies echo the request SEQ (the contract the current matcher enforces).
    `armed` refuses WRITE/SAVE/RELOAD with status 3; `refuse_write` refuses one
    offset with status 4 while keeping RELOAD available, which is how the
    discard-staged-bytes path is exercised.
    """

    DEFAULTS = {1: 2, 3: 2, 4: 18, 17: 0, 18: 0, 19: 0, 20: 1, 21: 0, 22: 1, 23: 2,
                24: 24, 25: 60, 26: 43, 27: 14, 28: 0, 29: 0, 30: 5, 31: 0, 36: 1,
                37: 80, 40: 5, 41: 10, 42: 10, 43: 255, 44: 0, 45: 5, 47: 0,
                181: 80, 182: 50, 183: 0, 184: 6, 185: 25, 186: 3}

    def __init__(self, node=3, armed=False, mute=False, refuse_write=None):
        self.node = node
        self.armed = armed
        self.mute = mute
        self.refuse_write = refuse_write
        self.flash = bytearray(192)
        for offset, value in self.DEFAULTS.items():
            self.flash[offset] = value
        self.ram = bytearray(self.flash)
        self.pending = deque()
        self.inject = []
        self.received = []
        self.ops = []          # (op, offset, seq) for every accepted PARAM_REQ
        self.reloads = 0
        self.saves = 0

    def reboot(self):
        if 1 <= self.flash[186] <= 6:
            self.node = self.flash[186]

    def write(self, data):
        msg_type, src, dst, seq, payload = wire.parse_frame(bytes(data))
        self.received.append((msg_type, src, dst, seq, bytes(payload)))
        if msg_type != wire.TYPES["PARAM_REQ"]:
            raise AssertionError("configure.py sent a non-PARAM_REQ frame")
        if self.mute:
            return
        self.pending.extend(data)                  # R30: every sender hears itself
        for injected in self.inject:
            self.pending.extend(injected)
        self.inject.clear()
        if dst not in (self.node, wire.BROADCAST) or src == self.node:
            return
        op, offset = payload[0], payload[1]
        self.ops.append((op, offset, seq))
        self.pending.extend(self._reply(payload, seq))

    def _reply(self, payload, seq):
        op, offset = payload[0], payload[1]
        value = payload[3] | (payload[4] << 8)
        status = 0
        if op == cfg.OP_READ:
            if offset > 191:
                status = 1
            value = self.ram[offset] if offset <= 191 else 0
        elif op == cfg.OP_WRITE:
            if offset > 191:
                status = 1
            elif offset == self.refuse_write:
                status = 4
            elif self.armed:
                status = 3
            elif value > 0xFF:
                status = 4
            else:
                self.ram[offset] = value
            value = self.ram[offset] if offset <= 191 else 0
        elif op == cfg.OP_SAVE:
            if self.armed:
                status = 3
            else:
                self.flash[:] = self.ram
                self.saves += 1
            value = 0
        elif op == cfg.OP_RELOAD:
            if self.armed:
                status = 3
            else:
                self.ram[:] = self.flash
                self.reloads += 1
            value = 0
        else:
            status = 6
        return wire.build_frame("PARAM_RSP", self.node, cfg.FC, seq,
                                [op, offset, status, value & 0xFF, (value >> 8) & 0xFF, 0])


class FakePort:
    def __init__(self, model):
        self.model = model
        self.timeout = 0.002

    def write(self, data):
        self.model.write(data)

    def read(self, count):
        if self.model.pending:
            return bytes([self.model.pending.popleft()])
        time.sleep(min(self.timeout, 0.001))
        return b""

    def reset_input_buffer(self):
        self.model.pending.clear()

    def close(self):
        pass


class ConfigureTest(unittest.TestCase):
    def setUp(self):
        self._real_open = cfg.open_port
        self.opened = []
        self.port = None
        self.model = None

    def tearDown(self):
        cfg.open_port = self._real_open

    def use(self, model=None):
        """Install a fake port; every CLI call in this test goes through it."""
        self.model = model or Model()
        self.port = FakePort(self.model)
        self.opened = []

        def fake_open(path):
            self.opened.append(path)
            return self.port

        cfg.open_port = fake_open
        return self.model

    def run_cli(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = cfg.main(list(argv))
        return code, out.getvalue(), err.getvalue()


class WireContract(ConfigureTest):
    def test_shared_corpus_bytes(self):
        """The encoder must reproduce the golden frames both repos share."""
        cases = (
            ("PARAM_REQ read motor_kv", cfg.OP_READ, 26, 0),
            ("PARAM_REQ write motor_kv=43", cfg.OP_WRITE, 26, 43),
            ("PARAM_REQ save", cfg.OP_SAVE, 0, 0),
        )
        for name, op, offset, value in cases:
            _, msg_type, src, dst, seq, payload = next(e for e in wire.CORPUS if e[0] == name)
            got = wire.build_frame("PARAM_REQ", cfg.FC, dst, seq,
                                   [op, offset, 0, value & 0xFF, (value >> 8) & 0xFF])
            self.assertEqual(got, wire.build_frame(msg_type, src, dst, seq, payload), name)

        _, msg_type, src, dst, seq, payload = next(
            e for e in wire.CORPUS if e[0] == "PARAM_RSP read ok")
        got = wire.build_frame("PARAM_RSP", src, cfg.FC, seq,
                               [cfg.OP_READ, 26, 0, 42, 0, 0])
        self.assertEqual(got, wire.build_frame(msg_type, src, dst, seq, payload))
        self.assertEqual(bytes(payload[3:6]), bytes([42, 0, 0]),
                         "section 5.2 keeps value at 3-4 and rsv at 5")

    def test_ranges(self):
        for param in cfg.PARAMS:
            with self.subTest(param=param.name):
                self.assertEqual(cfg.parse_value(param, str(param.low)), param.low)
                self.assertEqual(cfg.parse_value(param, str(param.high)), param.high)
                with self.assertRaises(cfg.UsageError):
                    cfg.parse_value(param, str(param.low - 1))
                with self.assertRaises(cfg.UsageError):
                    cfg.parse_value(param, str(param.high + 1))
        with self.assertRaises(cfg.UsageError):
            cfg.parse_value(cfg.BY_NAME["motor_poles"], "13")
        with self.assertRaises(cfg.UsageError):
            cfg.parse_value(cfg.BY_NAME["battery_cells"], "10")
        with self.assertRaises(cfg.UsageError):
            cfg.parse_value(cfg.BY_NAME["pwm_khz"], "24k")

    def test_list_needs_no_port(self):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            self.assertEqual(cfg.main(["list"]), 0)
        text = out.getvalue()
        for param in cfg.PARAMS:
            self.assertIn(param.name, text)
        self.assertIn("40*raw + 20", text)
        self.assertIn("2.50 V + raw/100", text)
        self.assertIn("Current limiting remains locked", text)
        self.assertIn("battery_cells        184  1..9", text)
        self.assertIn("node_address         186  1..6", text)


class Matching(ConfigureTest):
    def _rsp(self, seq=0x40, src=3, dst=cfg.FC, op=cfg.OP_READ, offset=26, status=0,
             value=43, rsv=0):
        return (wire.TYPES["PARAM_RSP"], src, dst, seq,
                bytes([op, offset, status, value & 0xFF, value >> 8, rsv]))

    def test_exact_seq_echo(self):
        stats = Counter()
        self.assertEqual(cfg.match(self._rsp(seq=0x40), 3, cfg.OP_READ, 26, 0x40, stats),
                         (0, 43))
        # A reply carrying the node's own counter is stale, even with matching
        # op/param: the current contract is an exact echo of the request SEQ.
        self.assertIsNone(cfg.match(self._rsp(seq=0x41, value=99),
                                    3, cfg.OP_READ, 26, 0x40, stats))
        self.assertIsNone(cfg.match(self._rsp(seq=0x77, value=99),
                                    3, cfg.OP_READ, 26, 0x40, stats))
        self.assertEqual(stats["wrong_seq"], 2)

    def test_filter_classes(self):
        cases = (
            ("echo", self._rsp(src=cfg.FC), 3, cfg.OP_READ, 26, 0x40, "echo"),
            ("wrong source", self._rsp(src=4), 3, cfg.OP_READ, 26, 0x40, "foreign"),
            ("broadcast dst", self._rsp(dst=wire.BROADCAST), 3, cfg.OP_READ, 26, 0x40,
             "foreign"),
            ("wrong op", self._rsp(op=cfg.OP_WRITE), 3, cfg.OP_READ, 26, 0x40, "unmatched"),
            ("wrong param", self._rsp(offset=27), 3, cfg.OP_READ, 26, 0x40, "unmatched"),
            ("rsv set", self._rsp(rsv=1), 3, cfg.OP_READ, 26, 0x40, "malformed"),
        )
        for name, frame, node, op, offset, seq, counter in cases:
            with self.subTest(name=name):
                stats = Counter()
                self.assertIsNone(cfg.match(frame, node, op, offset, seq, stats))
                self.assertEqual(stats[counter], 1)

    def test_framing_resync(self):
        buf, rejects = bytearray(), Counter()
        good = wire.build_frame("PARAM_RSP", 3, cfg.FC, 0x50,
                                [cfg.OP_READ, 26, 0, 43, 0, 0])
        frames = []
        for byte in b"\x00\xB5\x00\xFF" + good:
            buf.append(byte)
            while True:
                frame = cfg.take_frame(buf, rejects)
                if frame is None:
                    break
                frames.append(frame)
        self.assertEqual(len(frames), 1)
        self.assertEqual(frames[0][3], 0x50)

        bad = good[:-1] + bytes([good[-1] ^ 0xFF])
        for byte in bad:
            buf.append(byte)
            while cfg.take_frame(buf, rejects) is not None:
                pass
        self.assertGreaterEqual(rejects["crc"], 1)


class Cli(ConfigureTest):
    def test_get(self):
        model = self.use()
        code, out, err = self.run_cli("--port", "fake", "get", "motor_kv", "motor_poles")
        self.assertEqual(code, 0, err)
        self.assertIn("motor_kv             @ 26  43 (1740 KV)", out)
        self.assertIn("motor_poles          @ 27  14", out)
        self.assertEqual([op for op, _, _ in model.ops], [cfg.OP_READ, cfg.OP_READ])

    def test_set_order_save_and_readback(self):
        model = self.use()
        code, out, err = self.run_cli("--port", "fake", "set",
                                      "motor_kv=44", "motor_poles=16")
        self.assertEqual(code, 0, err)
        # Initial RELOAD, the staged writes, SAVE, final RELOAD, then READ-back.
        self.assertEqual([(op, offset) for op, offset, _ in model.ops],
                         [(cfg.OP_RELOAD, 0), (cfg.OP_WRITE, 26), (cfg.OP_WRITE, 27),
                          (cfg.OP_SAVE, 0), (cfg.OP_RELOAD, 0),
                          (cfg.OP_READ, 26), (cfg.OP_READ, 27)])
        self.assertEqual([seq for _, _, seq in model.ops], list(range(7)))
        self.assertEqual(model.flash[26], 44)
        self.assertEqual(model.flash[27], 16)
        self.assertEqual(model.saves, 1)
        self.assertEqual(model.reloads, 2)
        for needle in ("staged   motor_kv", "saved    all staged bytes",
                       "verified motor_kv", "verified motor_poles", "power-cycled"):
            self.assertIn(needle, out)

    def test_validation_before_io(self):
        model = self.use()
        code, out, err = self.run_cli("--port", "fake", "set",
                                      "motor_kv=44", "motor_poles=13")
        self.assertEqual(code, 2)
        self.assertIn("even 2..32", err)
        self.assertEqual(self.opened, [])
        self.assertEqual(model.received, [])

    def test_rejected_command_lines_never_open_the_port(self):
        cases = (
            (["--port", "fake", "set", "battery_cells=10"], "1..9"),
            (["--port", "fake", "set", "motor_poles=13"], "even 2..32"),
            (["--port", "fake", "set", "no_such=1"], "unknown parameter"),
            (["--port", "fake", "--node", "7", "get"], "outside 1..6"),
            (["get", "motor_kv"], "--port"),
        )
        for argv, needle in cases:
            with self.subTest(argv=" ".join(argv)):
                model = self.use()
                code, out, err = self.run_cli(*argv)
                self.assertEqual(code, 2)
                self.assertIn(needle, err)
                self.assertEqual(self.opened, [])
                self.assertEqual(model.received, [])

    def test_armed_node_is_refused(self):
        model = self.use(Model(armed=True))
        code, out, err = self.run_cli("--port", "fake", "set", "motor_kv=45")
        self.assertEqual(code, 1)
        self.assertIn("status 3", err)
        self.assertEqual(model.ram[26], 43)
        self.assertEqual(model.flash[26], 43)
        # The initial RELOAD and the cleanup RELOAD are both refused.
        self.assertEqual([op for op, _, _ in model.ops], [cfg.OP_RELOAD, cfg.OP_RELOAD])
        self.assertEqual(model.reloads, 0)
        self.assertIn("FAILED", err)
        self.assertIn("warning:", err)

    def test_partial_write_failure_discards_staging(self):
        model = self.use(Model(refuse_write=27))
        code, out, err = self.run_cli("--port", "fake", "set",
                                      "motor_kv=44", "motor_poles=16")
        self.assertEqual(code, 1)
        self.assertIn("status 4", err)
        self.assertIn("discarding staged writes", err)
        self.assertEqual([(op, offset) for op, offset, _ in model.ops],
                         [(cfg.OP_RELOAD, 0), (cfg.OP_WRITE, 26),
                          (cfg.OP_WRITE, 27), (cfg.OP_RELOAD, 0)])
        self.assertEqual(model.ram[26], 43)
        self.assertEqual(model.flash[26], 43)
        self.assertEqual(model.reloads, 2)

    def test_node_address_waits_for_power_cycle(self):
        model = self.use()
        code, out, err = self.run_cli("--port", "fake", "set", "node_address=5")
        self.assertEqual(code, 0, err)
        self.assertEqual(model.flash[186], 5)
        self.assertEqual(model.node, 3)
        self.assertIn("power-cycled", out)
        self.assertIn("node 3 keeps answering", out)
        model.reboot()
        self.assertEqual(model.node, 5)

    def test_reload_command(self):
        model = self.use()
        code, out, err = self.run_cli("--port", "fake", "reload")
        self.assertEqual(code, 0, err)
        self.assertEqual([op for op, _, _ in model.ops], [cfg.OP_RELOAD])
        self.assertEqual(model.reloads, 1)
        self.assertIn("reloaded", out)

    def test_silent_node(self):
        self.use(Model(mute=True))
        code, out, err = self.run_cli("--port", "fake", "get", "motor_kv")
        self.assertEqual(code, 1)
        self.assertIn("no PARAM_RSP from node 3 for READ motor_kv", err)
        self.assertNotIn("Traceback", err)

    def test_injected_bad_frames_do_not_win(self):
        good = wire.build_frame("PARAM_RSP", 3, cfg.FC, 0,
                                [cfg.OP_READ, 26, 0, 43, 0, 0])
        bad_crc = good[:-1] + bytes([good[-1] ^ 0xFF])
        wrong_seq = wire.build_frame("PARAM_RSP", 3, cfg.FC, 0x77,
                                     [cfg.OP_READ, 26, 0, 99, 0, 0])
        for name, injected in (("bad CRC", bad_crc), ("wrong SEQ", wrong_seq)):
            with self.subTest(name=name):
                model = self.use()
                model.inject = [injected]
                code, out, err = self.run_cli("--port", "fake", "get", "motor_kv")
                self.assertEqual(code, 0, err)
                self.assertIn("@ 26  43", out)
                self.assertNotIn("99", out)

    def test_timeouts_and_help(self):
        self.assertEqual(cfg.READ_TIMEOUT, 0.020)
        self.assertGreater(cfg.SAVE_TIMEOUT, 0.020)
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            with self.assertRaises(SystemExit) as caught:
                cfg.main(["--help"])
        self.assertEqual(caught.exception.code, 0)
        self.assertIn("PARAM_REQ", out.getvalue())

    def test_no_serial_and_no_ctrl(self):
        model = self.use()
        with self.assertRaises(AssertionError):
            model.write(wire.build_frame("CTRL", cfg.FC, wire.BROADCAST, 0, [0] * 8))
        model.received.clear()
        code, out, err = self.run_cli("--port", "fake", "get", "motor_kv")
        self.assertEqual(code, 0, err)
        self.assertTrue(all(entry[0] == wire.TYPES["PARAM_REQ"] for entry in model.received))
        self.assertNotIn("serial", sys.modules)


class FakeReply:
    """One SERIAL_CONTROL message as pymavlink would decode it."""

    def __init__(self, mavlink, payload=b"", flags=cfg.MavlinkSerial.FLAG_REPLY, kind="SERIAL_CONTROL"):
        self._mavlink = mavlink
        self._kind = kind
        self.flags = flags
        self.data = bytes(payload) + bytes(70 - len(payload))
        self.count = len(payload)
        self.base_mode = 0

    def get_type(self):
        return self._kind

    def get_srcSystem(self):
        return 1


class FakeMav:
    def __init__(self):
        self.sent = []

    def serial_control_send(self, device, flags, timeout, baud, count, data):
        self.sent.append({"device": device, "flags": flags, "baud": baud,
                          "payload": bytes(data[:count])})


class FakeConn:
    def __init__(self, mavlink, replies=()):
        self.mavlink = mavlink
        self.mav = FakeMav()
        self.replies = list(replies)
        self.closed = False

    def recv_match(self, type=None, blocking=True, timeout=0):
        return self.replies.pop(0) if self.replies else None

    def close(self):
        self.closed = True


class MavlinkTransportTest(unittest.TestCase):
    """The SERIAL_CONTROL bridge is byte plumbing; no flight controller needed."""

    def make(self, replies=()):
        mavlink = type("M", (), {"MAV_MODE_FLAG_SAFETY_ARMED": 128})
        conn = FakeConn(mavlink, replies)
        return cfg.MavlinkSerial("/dev/null", cfg.BAUD, conn=conn), conn

    def test_write_relays_to_serial3_without_reconfiguring_the_port(self):
        port, conn = self.make()
        frame = wire.build_frame("PARAM_REQ", cfg.FC, 3, 0x30, [0, 26, 0, 0, 0])
        self.assertEqual(port.write(frame), len(frame))
        port.write(b"\xB5")
        first, second = conn.mav.sent
        self.assertEqual(first["device"], cfg.MavlinkSerial.DEVICE)
        self.assertEqual(first["flags"], cfg.MavlinkSerial.FLAG_RESPOND)
        self.assertEqual(first["payload"], frame)
        # 0 means "do not call begin()": the port must keep 500000 8-O-1.
        self.assertEqual(first["baud"], 0)
        self.assertEqual(second["baud"], 0)

    def test_read_drains_reply_bytes(self):
        port, conn = self.make()
        conn.replies.append(FakeReply(conn.mavlink, b"\x01\x02"))
        self.assertEqual(port.read(4), b"\x01\x02")
        self.assertEqual(port.read(4), b"")       # nothing left, refetches
        self.assertEqual(len(conn.mav.sent), 2)

    def test_reset_input_buffer_discards_stale_bytes(self):
        port, conn = self.make()
        conn.replies.append(FakeReply(conn.mavlink, b"\xAA"))
        self.assertEqual(port.read(1), b"\xAA")
        conn.replies.append(FakeReply(conn.mavlink, b"\xBB"))
        self.assertEqual(port.read(1), b"\xBB")
        port.reset_input_buffer()
        self.assertEqual(port.read(1), b"")

    def test_armed_flight_controller_aborts(self):
        port, conn = self.make()
        heartbeat = FakeReply(conn.mavlink, kind="HEARTBEAT")
        heartbeat.base_mode = 128
        conn.replies.append(heartbeat)
        with self.assertRaises(cfg.ConfigError):
            port.write(b"\xB5")

    def test_close_closes_the_link(self):
        port, conn = self.make()
        port.close()
        self.assertTrue(conn.closed)


if __name__ == "__main__":
    unittest.main(verbosity=2)
