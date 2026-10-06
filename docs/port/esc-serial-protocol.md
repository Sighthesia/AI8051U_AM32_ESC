# ESC Control Serial Protocol

The bus is UART1, 115200 baud, 8N1. Both ESC nodes receive the same broadcast
throttle frames. The two TX outputs share a diode-OR bus, so only a uniquely
addressed command may produce a reply.

## FC-to-ESC throttle frame

The fixed frame is nine bytes:

| Offset | Bytes | Field | Meaning |
|---:|---:|---|---|
| 0 | 1 | Header | `0x0F` |
| 1..4 | 4 | `erpm[0..3]` | Four one-byte eRPM slots |
| 5 | 1 | Throttle | Unsigned 0..255 |
| 6 | 1 | Counter | Modulo-256 sequence number |
| 7 | 1 | XOR | `throttle ^ counter` |
| 8 | 1 | CRC8 | X.25/Maxim-style MSB-first polynomial `0x07`, init `0x00`, no reflection/xorout, over bytes 0..7 |

Node 1 selects slot 0 and node 2 selects slot 1. A valid throttle maps to
`1000 + floor(throttle * 1000 / 255)` microseconds and is atomically submitted
to AM32, clearing its signal timeout. Counters are accepted only when the modulo
delta from the last accepted value is 1..127; duplicates and backward/ambiguous
steps are rejected. Any rejected frame leaves input, timeout, and accepted
counter unchanged. A new `0x0F` while collecting restarts frame synchronization.
RX overflow discards the partial candidate.

The upstream AM32 `kiss_telemetry.c` builds ESC-to-FC telemetry packets; it is
not the FC-to-ESC throttle parser and its packet layout is different.

## ASCII commands

Lines end in CR or LF. `@1` and `@2` execute only on that node and may reply;
`@0`, `@*`, and an unprefixed line are broadcast-compatible and silent. Only
the safe `stop` command executes without a node address. Commands are `ping`,
`status`, `report`, `stop`, and `?`. Replies identify the responding node.
Production compiles reply transmission out; it never emits startup text or
unsolicited telemetry.

Examples:

```text
@1 ping       -> PONG node=1 fw=2.21
@2 stop       -> OK node=2 stop
@* stop       -> both stop, neither replies
```

Because TX is physically shared, never issue an unaddressed command expecting
a reply. Addressed requests are the only permitted response trigger. Replies
are queued from main-loop polling through the bounded UART TX ring; no ISR,
20kHz, or comparator path sends serial data. UART TX temporarily mutes REN and
restores it after the TI tail delay and residual-RX flush.
