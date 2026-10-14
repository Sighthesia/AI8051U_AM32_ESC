#!/usr/bin/env python3
"""Host-side reference tests for the FC-to-ESC broadcast protocol."""

from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def crc8(data):
    crc = 0
    for value in data:
        crc ^= value
        for _ in range(8):
            crc = ((crc << 1) ^ 0x07) & 0xFF if crc & 0x80 else (crc << 1) & 0xFF
    return crc


def make_throttle_frame(slots, counter, throttle=0):
    """9-byte broadcast frame (design doc 6.2).

    [0]=0x0F, [1..4]=erpm[0..3] per-node slots, [5]=throttle (shared),
    [6]=counter, [7]=throttle^counter, [8]=crc8 over [0..7].
    """
    if len(slots) != 4:
        raise ValueError("exactly four eRPM slots are required")
    frame = bytearray([0x0F, *slots, throttle & 0xFF, counter & 0xFF,
                       (throttle ^ counter) & 0xFF])
    frame.append(crc8(frame))
    return bytes(frame)


@dataclass
class Decode:
    accepted: bool
    input_us: int = 0
    slot: int = 0


class Decoder:
    def __init__(self, node):
        self.node = node
        self.counter = None
        self.buf = bytearray()
        self.ascii = bytearray()
        self.overflow = False
        self.stop_latched = False
        self.input_us = 1500
        self.nfault_active = False
        self.signal_timeout = 0xFFFF
        self.armed = False
        self.zero_throttle_ticks = 0
        self.executed_commands = []
        self.published_inputs = []
        self.commit_overflow = False
        self.reply_intents = []

    def frame(self, frame):
        if len(frame) != 9 or frame[0] != 0x0F:
            return Decode(False)
        if frame[8] != crc8(frame[:8]) or frame[7] != (frame[5] ^ frame[6]):
            return Decode(False)
        if self.counter is not None:
            delta = (frame[6] - self.counter) & 0xFF
            if not 0 < delta < 128:
                return Decode(False)
        if self.stop_latched:
            return Decode(False)
        if self.commit_overflow:
            self.commit_overflow = False
            return Decode(False)
        self.counter = frame[6]
        # throttle is the shared byte 5; the per-node field is the eRPM slot.
        self.input_us = 1000 + frame[5] * 1000 // 255
        self.published_inputs.append(self.input_us)
        self.signal_timeout = 0
        return Decode(True, self.input_us, self.node - 1)

    def feed(self, data):
        frames, lines = [], []
        for byte in data:
            if self.buf:
                self.buf.append(byte)
                if len(self.buf) == 9:
                    decoded = self.frame(self.buf)
                    if decoded.accepted:
                        frames.append(decoded)
                    self.buf.clear()
                continue
            if byte == 0x0F:
                self.buf = bytearray([byte])
                self.ascii.clear()
            elif byte in (10, 13):
                # CR/LF is compatibility noise, not the command delimiter.
                self.ascii.clear()
                self.overflow = False
            elif 0x20 <= byte <= 0x7E and not self.overflow:
                if byte == ord("@") and self.ascii:
                    self.ascii.clear()
                if len(self.ascii) < 47:
                    self.ascii.append(byte)
                    candidate = self.ascii.decode("ascii")
                    if command_complete(candidate):
                        lines.append(candidate)
                        self.ascii.clear()
                else:
                    self.ascii.clear()
                    self.overflow = True
        return frames, lines

    def rx_overflow(self):
        self.buf.clear()
        self.ascii.clear()
        self.overflow = False

    def poll_with_overflow(self, data, overflow_after):
        """Model a drain interrupted by an ISR overflow after N popped bytes."""
        frames, lines = [], []
        for index, byte in enumerate(data, 1):
            if index == overflow_after:
                self.rx_overflow()
                return frames, lines, True
            new_frames, new_lines = self.feed(bytes([byte]))
            frames.extend(new_frames)
            lines.extend(new_lines)
            for line in new_lines:
                self.command(line)
        return frames, lines, False

    def command(self, line):
        route = route_command(line, self.node)
        if not route.execute:
            return Route(False, "silent")
        command = line.strip().partition(" ")[2] if line.strip().startswith("@") else line.strip()
        if command not in ("stop", "resume", "ping", "status", "report", "?"):
            return Route(False, "silent")
        # Model the C commitCommand() boundary: overflow aborts before any state
        # mutation or reply intent; after acceptance, later overflow is separate.
        if self.commit_overflow:
            self.commit_overflow = False
            return Route(False, "silent")
        self.executed_commands.append(line)
        if command == "stop":
            self.stop_latched = True
            self.input_us = 0
            self.signal_timeout = 0xFFFF
            self.armed = False
            self.zero_throttle_ticks = 0
            if route.reply == "target":
                self.reply_intents.append("stop")
            return route
        if command == "resume":
            if (line.strip().startswith("@") and route.reply == "target" and
                    line.strip().split(" ", 1)[0] == f"@{self.node}" and self.stop_latched and
                    self.input_us == 0 and not self.nfault_active):
                self.stop_latched = False
                self.counter = None
                self.reply_intents.append("resume")
                return route
            return Route(False, "silent")
        self.reply_intents.append(command)
        return route

@dataclass
class Route:
    execute: bool
    reply: str


def route_command(line, node):
    line = line.strip()
    target = None
    if line.startswith("@"):
        prefix, sep, line = line.partition(" ")
        if not sep or prefix not in ("@0", "@*", "@1", "@2", "@3", "@4", "@5", "@6"):
            return Route(False, "silent")
        target = prefix[1:]
    addressed = target in tuple(str(node) for node in range(1, 7))
    execute = not addressed or int(target) == node
    if not execute:
        return Route(False, "silent")
    if not addressed:
        return Route(line == "stop", "silent")
    if line not in ("ping", "status", "report", "stop", "resume", "?"):
        return Route(False, "silent")
    return Route(True, "target")


def command_complete(line):
    """Mirror the firmware's delimiter-free complete-command recognition."""
    target = None
    command = line
    if line.startswith("@"):
        prefix, sep, command = line.partition(" ")
        if not sep or prefix not in ("@0", "@*", "@1", "@2", "@3", "@4", "@5", "@6"):
            return False
        target = prefix[1:]
    addressed = target in tuple(str(node) for node in range(1, 7))
    if command == "stop":
        return True
    return addressed and command in ("resume", "ping", "status", "report", "?")


def verify_c_contract():
    source = (ROOT / "app/Src/esc_serial.c").read_text()
    main = (ROOT / "app/Src/main.c").read_text()
    assert "signalGetInput()!=0U" in source and "driverFaultPresent()" in source
    resume = source[source.index('strcmp(command,"resume")'):source.index('strcmp(command,"ping")')]
    assert "signalSetInput" not in resume and "signaltimeout" not in resume
    commit_marker = "static bit commitCommand(command_kind_t kind, uint8_t targeted, uint8_t address,\n                         command_result_t *result)\n{"
    assert "counter_valid=0U" in source[source.index(commit_marker):]
    assert "if(escSerialStopLatched())" in main
    gate = main[main.index("if(!armed && inputSet && adjusted_input==0U)"):]
    assert "armed=1" in gate
    unlock = gate[:gate.index("} else {")]
    # 解锁音是 playInputTune（上游 main.c:1376-1389），不是 playStartupTune
    #（上电窗口专用）。但它阻塞约 300ms 且内部 __disable_irq()，绝不能在
    # TMR4 ISR 里执行：ISR 只置 input_tune_pending，production 主循环在
    # escSerialPoll() 后消费并播放。
    assert "playStartupTune()" not in unlock
    assert "playInputTune()" not in unlock
    assert "delayMillis" not in unlock and "delayMicros" not in unlock
    assert "__disable_irq" not in unlock and "__enable_irq" not in unlock
    assert "input_tune_pending" in unlock
    tail = main[main.index("playStartupTuneWithPowerStageWindow();"):]
    assert tail.index("escSerialPoll()") < tail.index("input_tune_pending=0") < tail.index("playInputTune()")
    # zero_input_count grows every zero-throttle control cycle, outside the
    # ~1 s armed_timeout_count gate: incrementing only past the gate needs
    # ~31 s to arm.
    assert "++zero_input_count>30U" not in gate
    assert "zero_input_count++" in gate
    assert "armed_timeout_count>LOOP_FREQUENCY_HZ" in gate
    assert gate.index("zero_input_count++") < gate.index("armed_timeout_count>LOOP_FREQUENCY_HZ")
    # Non-zero input while unarmed clears both the gate and the count.
    reset = gate[gate.index("} else if(!armed && inputSet)"):]
    assert "armed_timeout_count=0" in reset and "zero_input_count=0" in reset
    # Serial throttle arrives as servo microseconds (1000..2000, design 5.3);
    # the unidirectional branch must convert to AM32 input scale through the
    # servo thresholds (upstream signal.c:96-101). A bare copy leaves zero
    # throttle at adjusted_input=1000: the arming gate never opens, and a
    # forced arm would run ~half throttle at zero stick.
    setinput = main[main.index("void setInput(void)"):main.index("void advanceincrement(void)")]
    assert "} else adjusted_input=input_snapshot;" not in setinput
    assert "fields.servo.low_threshold" in setinput and "fields.servo.high_threshold" in setinput
    uart = (ROOT / "app/Mcu/8051u/Src/uart.c").read_text()
    assert "rx_overflow_sticky = 1" in uart
    assert "if (esc_uart_rx_drop != 0xFFFFU)" in uart
    take_start = uart.index("bit uartRxOverflowTake(void)")
    take = uart[take_start:uart.index("static void uartTxKickBody", take_start)]
    assert "EA = 0" in take and "rx_overflow_sticky = 0" in take
    assert "uartRxOverflowTake()" in source and source.count("uartRxOverflowTake()") >= 3
    poll = source[source.index("void escSerialPoll(void)"):]
    loop = poll[poll.index("while(uartRxPop(&byte))"):]
    assert loop.index("uartRxOverflowTake()") < loop.index("escSerialOnRxByte(byte)")
    after_byte = loop[loop.index("escSerialOnRxByte(byte)"):]
    assert after_byte.index("uartRxOverflowTake()") < after_byte.index("processCommand()")
    assert "resetParserAfterRxOverflow();\n            return;" in after_byte
    finish = source[source.index("static void finishThrottleFrame(void)"):source.index("void escSerialOnRxByte")]
    assert "ESC_IRQ_SAVE(irq_state)" in finish
    protected_publish = finish[finish.index("ESC_IRQ_SAVE(irq_state)"):]
    assert protected_publish.index("uartRxOverflowTake()") < protected_publish.index("signalSetInput(input_us)") < protected_publish.rindex("ESC_IRQ_RESTORE(irq_state)")
    assert "uartTx" not in protected_publish and "halDelay" not in protected_publish
    assert "stop_latched=1U" in source and "stop_latched=0U" in source
    commit_start = source.index(commit_marker)
    commit_end = source.index("void escSerialInit(void)", commit_start)
    commit = source[commit_start:commit_end]
    assert commit.index("ESC_IRQ_SAVE(irq_state)") < commit.index("uartRxOverflowTake()")
    assert commit.index("uartRxOverflowTake()") < commit.index("result->kind=kind") < commit.rindex("ESC_IRQ_RESTORE(irq_state)")
    assert "signalSetInput(0U)" in commit and "stop_latched=0U" in commit
    assert "result->reply=" in commit and "result->input_snapshot=" in commit
    assert not any(token in commit for token in ("uartTx", "sprintf", "halDelay"))
    assert "while(" not in commit
    process = source[source.index("static void processCommand(void)"):source.index("static void resetParserAfterRxOverflow")]
    assert "static bit commandBufferIsComplete(void)" in source
    assert "if(commandBufferIsComplete())" in source
    assert "if(byte=='\\r' || byte=='\\n')" in source
    assert process.count("commitCommand(kind,targeted,address,&result)") == 1
    for command in ("CMD_STOP", "CMD_RESUME", "CMD_PING", "CMD_STATUS", "CMD_REPORT", "CMD_HELP"):
        assert f"kind={command}" in process
    assert "commitCommandIfNoRxOverflow" not in source
    for branch in ("CMD_STOP", "CMD_RESUME", "CMD_PING", "CMD_STATUS", "CMD_REPORT", "CMD_HELP"):
        assert f"result.kind=={branch}" in process
    assert process.index("commitCommand(kind,targeted,address,&result)") < process.index("escSerialStopMotor()")
    assert process.index("commitCommand(kind,targeted,address,&result)") < process.index("sprintf(response")


def run_tests():
    verify_c_contract()
    # 9-byte frame: [0]=0x0F [1..4]=erpm[0..3] [5]=throttle [6]=counter
    #                [7]=throttle^counter [8]=crc8 over [0..7]
    frame = make_throttle_frame([11, 22, 33, 44], 7, throttle=11)
    assert len(frame) == 9
    assert frame[7] == (11 ^ 7)
    assert Decoder(1).frame(frame).input_us == 1043
    node4 = Decoder(4).frame(frame)
    assert node4.input_us == 1043          # throttle is shared, not per node
    assert node4.slot == 3
    assert frame[1 + node4.slot] == 44     # the per-node field is the eRPM slot
    decoder = Decoder(1)
    bad = bytearray(frame); bad[8] ^= 1
    assert decoder.frame(bad).accepted is False
    bad_crc_scope = bytearray(frame); bad_crc_scope[6] ^= 1
    assert decoder.frame(bad_crc_scope).accepted is False
    bad_xor = bytearray(make_throttle_frame([1, 2, 3, 4], 9, throttle=5))
    bad_xor[7] ^= 2
    bad_xor[8] = crc8(bad_xor[:8])
    assert Decoder(1).frame(bad_xor).accepted is False
    assert decoder.frame(frame).accepted
    assert decoder.frame(frame).accepted is False
    assert decoder.frame(make_throttle_frame([11, 22, 33, 44], 6, throttle=11)).accepted is False
    partial = Decoder(1)
    assert partial.feed(frame[:4])[0] == []
    assert partial.feed(frame[4:])[0][0].accepted
    stream = Decoder(1)
    frames, lines = stream.feed(b"@1 pi\r\n@2 ping" + bytes(bad_xor))
    assert lines == ["@2 ping"]
    assert frames == []
    embedded = Decoder(1)
    embedded.feed(bytes([0x0F, ord('A'), ord('@'), ord('1'), 0, 0, 1, 1, 0]))
    assert embedded.ascii == bytearray()
    overflow = Decoder(1)
    overflow.feed(b"x" * 70)
    overflow.rx_overflow()
    assert overflow.feed(frame)[0][0].accepted
    multi = Decoder(1)
    _, multi_lines = multi.feed(b"@1 ping@1 status\r\n")
    assert multi_lines == ["@1 ping", "@1 status"]
    assert route_command("@1 ping", 1).reply == "target"
    assert route_command("@1 ping", 2).reply == "silent"
    assert route_command("@* stop", 1).reply == "silent"
    assert route_command("@0 stop", 2).execute
    assert route_command("stop", 1).execute
    assert route_command("status", 1).reply == "silent"
    # Header-valued bytes anywhere after byte zero are payload, not resync.
    special = Decoder(1)
    special_frame = None
    for counter in range(256):
        candidate = make_throttle_frame([15, 13, 10, 44], counter, throttle=15)
        if all(value in candidate[1:] for value in (15, 13, 10)):
            special_frame = candidate
            break
    assert special_frame is not None
    assert all(value in special_frame[1:] for value in (15, 13, 10))
    assert special.feed(special_frame)[0][0].accepted
    consecutive = Decoder(1)
    f1 = make_throttle_frame([1, 2, 3, 4], 1, throttle=1)
    f2 = make_throttle_frame([1, 2, 3, 4], 2, throttle=1)
    published, _ = consecutive.feed(f1 + f2)
    assert [item.input_us for item in published] == [1003, 1003]
    consecutive.rx_overflow()
    assert consecutive.feed(f2)[0] == []
    f3 = make_throttle_frame([1, 2, 3, 4], 3, throttle=1)
    assert consecutive.feed(f3)[0][0].accepted
    latched = Decoder(1)
    assert latched.command("@* stop").reply == "silent"
    assert latched.stop_latched and latched.feed(f1)[0] == []
    assert latched.command("@2 resume").reply == "silent"  # wrong node
    latched.input_us = 1200
    assert latched.command("@1 resume").reply == "silent"  # non-zero input
    latched.input_us = 0
    latched.nfault_active = True
    assert latched.command("@1 resume").reply == "silent"  # nFAULT
    latched.nfault_active = False
    latched.signal_timeout = 0xFFFF
    assert latched.command("@* resume").reply == "silent"  # broadcast resume
    assert latched.command("@1 resume").reply == "target"
    assert not latched.stop_latched and latched.counter is None
    assert latched.signal_timeout == 0xFFFF and not latched.armed
    assert latched.zero_throttle_ticks == 0
    assert latched.feed(f1)[0][0].accepted  # fresh frame required; latch alone did not clear
    assert latched.signal_timeout == 0
    # Re-baselining accepts any first sequence after a prolonged stop.
    long_stop = Decoder(1)
    long_stop.counter = 1
    long_stop.stop_latched = True
    long_stop.input_us = 0
    long_stop.command("@1 resume")
    assert long_stop.feed(make_throttle_frame([1, 2, 3, 4], 240, throttle=1))[0][0].accepted
    # An ISR overflow after partial command/frame bytes aborts the whole drain.
    interrupted = Decoder(1)
    prior_input = interrupted.input_us
    frames, lines, overflowed = interrupted.poll_with_overflow(b"@1 stop\r\n", 5)
    assert overflowed and frames == [] and lines == []
    assert interrupted.executed_commands == []
    assert interrupted.input_us == prior_input and not interrupted.stop_latched
    frame_after_loss = make_throttle_frame([1, 2, 3, 4], 1, throttle=1)
    frames, lines, overflowed = interrupted.poll_with_overflow(frame_after_loss, 99)
    assert not overflowed and frames and frames[0].accepted and lines == []
    command_recovery = Decoder(1)
    _, lines, overflowed = command_recovery.poll_with_overflow(b"@1 ping", 99)
    assert not overflowed and lines == ["@1 ping"]
    assert command_recovery.executed_commands == ["@1 ping"]
    # Overflow is injected at the final-check/commit boundary for complete frames and commands.
    frame_commit_race = Decoder(1)
    frame_commit_race.commit_overflow = True
    assert frame_commit_race.frame(frame_after_loss).accepted is False
    assert frame_commit_race.published_inputs == [] and frame_commit_race.counter is None
    assert frame_commit_race.frame(frame_after_loss).accepted
    assert len(frame_commit_race.published_inputs) == 1
    for command in ("stop", "resume", "ping", "status", "report", "?"):
        raced = Decoder(1)
        if command == "resume":
            raced.stop_latched = True
            raced.input_us = 0
        before = (raced.stop_latched, raced.input_us, raced.signal_timeout,
                  raced.counter, list(raced.reply_intents))
        raced.commit_overflow = True
        assert raced.command(f"@1 {command}").reply == "silent"
        assert raced.executed_commands == []
        assert (raced.stop_latched, raced.input_us, raced.signal_timeout,
                raced.counter, raced.reply_intents) == before
        clean = Decoder(1)
        if command == "resume":
            clean.stop_latched = True
            clean.input_us = 0
        accepted = clean.command(f"@1 {command}")
        assert accepted.reply == "target"
        assert clean.reply_intents == [command]
    assert route_command("@* stop", 1).reply == "silent"
    print("OK: frame fields/CRC/slots/counter, streaming recovery, address routing")


if __name__ == "__main__":
    run_tests()
