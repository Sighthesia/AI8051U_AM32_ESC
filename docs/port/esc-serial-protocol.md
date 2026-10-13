# ESC Control Serial Protocol

The bus is UART1, 115200 baud, 8N1. Both ESC nodes receive the same broadcast
throttle frames. The two TX outputs share a diode-OR bus, so only a uniquely
addressed command may produce a reply.

## FC-to-ESC throttle frame

The fixed frame is eleven bytes (not the separate AM32 telemetry packet):

| Offset | Bytes | Field | Meaning |
|---:|---:|---|---|
| 0 | 1 | Header | `0x0F` |
| 1..6 | 6 | `slot[0..5]` | Six one-byte node throttle slots |
| 7 | 1 | Throttle | Shared validation field, fixed at `0`; non-zero frames are rejected |
| 8 | 1 | Counter | Modulo-256 sequence number |
| 9 | 1 | XOR | `throttle ^ counter` |
| 10 | 1 | CRC8 | X.25/Maxim-style MSB-first polynomial `0x07`, init `0x00`, no reflection/xorout, over bytes 0..9 |

Node address `1..6` selects `slot[address - 1]`. The shared throttle field is
must be zero and is rejected otherwise; it never drives the motor. A valid slot value maps to
`1000 + floor(slot * 1000 / 255)` microseconds and is atomically submitted to
AM32, clearing its signal timeout. Counters are accepted only when the modulo
delta from the last accepted value is 1..127; duplicates and backward/ambiguous
steps are rejected. Any rejected frame leaves input, timeout, and accepted
counter unchanged. Once byte 0 starts a candidate, the parser consumes exactly
ten more bytes; `0x0F`, CR, and LF inside those bytes are payload and never
restart or terminate it. A bad candidate is discarded; only subsequent idle
bytes are searched for the next `0x0F`. RX overflow discards the partial
candidate and flushes the receive ring before parsing resumes.
The RX HAL keeps a saturating 16-bit diagnostic drop count and a separate sticky
overflow flag. The main-loop parser atomically takes-and-clears that flag both
before and after draining RX; any observed loss resets parser state and flushes
the ring, including repeated losses after the diagnostic count has saturated.

The upstream AM32 `kiss_telemetry.c` builds ESC-to-FC telemetry packets; it is
not the FC-to-ESC throttle parser and its packet layout is different.

## ASCII commands

Lines end in CR or LF. `@1` through `@6` execute only on that node and may reply;
`@0`, `@*`, and an unprefixed line are broadcast-compatible and silent. Only
the safe `stop` command executes without a node address. Commands are `ping`,
`status`, `report`, `stop`, `resume`, and `?`. Replies identify the responding node.
Commands addressed to the other node are fully silent, including no error or
handshake. Unprefixed read/diagnostic commands do not reply; only broadcast
`stop` is permitted. This routing is host-tested but remains unverified on the
physical shared bus.
`stop` latches a per-node inhibit, immediately shuts down the power stage, and
ignores subsequent valid throttle frames for re-arming. Only a targeted
`@<this-node> resume` while the stored input is zero and nFAULT is inactive
clears the latch; normal AM32 arming conditions then still apply. `resume` is
never a broadcast command. A subsequent zero-throttle frame alone does not
release stop. Resume does not clear signal-loss lockout or mark input present;
a fresh valid throttle frame is required before AM32's arming path can proceed.
Resume clears the accepted-counter baseline, so the next valid frame establishes
a new baseline regardless of how long the stop lasted or how far the FC counter
advanced. It does not write the input, `inputSet`, `signaltimeout`, `armed`, or
the AM32 zero-throttle qualification counter. The first subsequent valid frame
is still required, followed by AM32's ordinary zero-throttle arming qualification.
Production compiles reply transmission out; it never emits startup text or
unsolicited telemetry.

Each complete command has one linearization point in a short IRQ-save section:
the parser takes the sticky RX-overflow flag, validates eligibility, commits
stop/resume state when applicable, and snapshots a bounded reply intent plus
status fields. If overflow is observed there, parser state is invalidated and
the command produces neither state changes nor a reply. TX and response string
formatting happen only after interrupts are restored. An overflow arriving after
that section does not revoke an already accepted command; it invalidates the
next parser/polling work instead. The protected section performs no TX, long
formatting, delay, or blocking operation.

Examples:

```text
@1 ping       -> PONG node=1 fw=2.21
@2 stop       -> OK node=2 stop
@* stop       -> both stop, neither replies
@1 resume     -> clears node 1 stop latch only when input=0 and nFAULT is clear
```

Because TX is physically shared, never issue an unaddressed command expecting
a reply. Addressed requests are the only permitted response trigger. Replies
are queued from main-loop polling through the bounded UART TX ring; no ISR,
20kHz, or comparator path sends serial data. UART TX temporarily mutes REN and
restores it after the TI tail delay and residual-RX flush.
The console utility supports `--node 0 --command stop` and
`--node '*' --command stop` for silent broadcast stop; broadcast mode rejects
all other commands.

## Production motor test helper

`tools/test-production-throttle.py` sends a bounded valid KISS sequence to a
production image. It is silent by design and does not claim that the motor
started; verify `ENABLE`, `nFAULT`, PWM, and phase waveforms on the scope.

```bash
python3 tools/test-production-throttle.py --port /dev/ttyACM0 --node 1
```

The default sequence is zero throttle for 3 seconds, the selected slot at
`throttle=30` for 1
second, then zero throttle for 1 second. Use propellers removed and
current-limited power.
