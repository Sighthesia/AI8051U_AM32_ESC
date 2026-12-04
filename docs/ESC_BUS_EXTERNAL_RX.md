# ESC Bus external receive (P1.6 / P1.7)

Build with

```fish
python3 firmware/DirectApp/tools/build_escbus_rx.py --pin16   # P1.6 / CN3.2
python3 firmware/DirectApp/tools/build_escbus_rx.py --pin17   # P1.7 / CN3.1 (archived experiment)
```

Output goes to `firmware/DirectApp/bench-variants/escbus_p16_rx/` or
`…/escbus_p17_rx/`. The build saves and restores the Keil BenchRun Define field,
does not prune, and does not overwrite an existing archive unless
`--force-archive=<variant>` names it. `SHA256SUMS`, `build.log`, `firmware.map`
and `provenance.json` identify the image. This command does not flash hardware.

This is a bench experiment, not qualified flight firmware.

## Macro seams

| Macro | `targets.h` | Route |
|---|---|---|
| `ESC_BUS_P16_RX` | default 0 | UART1 RXD on **P1.6** (netlist CN3.2), ordinary 8-O-1 |
| `ESC_BUS_P17_RX_EXPERIMENT` | default 0 | HDSEL receive on TXD/**P1.7** (CN3.1, through a BAT54 diode) |
| `ESC_BUS_EXTERNAL_RX` | derived | `P16_RX \|\| P17_RX_EXPERIMENT`; the shared receive path is guarded by this |

Both require `ESC_BUS_ENABLED=1`, and defining both routes at once is a compile
error. The default DirectApp target keeps its empty Define field: neither macro
is on, so the disabled build is unchanged.

## The two routes

`P_SW1.S1_S=10` selects P1.6 RX / P1.7 TX in both cases; only the frame format
and the pin modes differ.

- **P1.6** is the pin the netlist wires through 100 Ω to CN3.2. It is a plain
  digital input, and reception is ordinary UART at `SCON=0xD0`, `USARTCR2=0x06`
  (500 kbaud, 8-O-1). No HDSEL.
- **P1.7** goes through 33 Ω and a BAT54 diode to CN3.1, shared with the flight
  controller. The manual documents HDSEL but does not name its receive pin, so
  reception through TXD/P1.7 must be proven on hardware. `USARTCR2=0x0E` turns
  HDSEL on for this route only.

Neither route drives P1.7: both pins are released as high-impedance inputs
(`P1M1 |= 0xC0`, `P1M0 &= ~0xC0`). Driving CN3.1 through the diode fights the
other MCU.

The wire direction the netlist implies is FC TX (P13.1, pin 2) → CN3.2 → ESC
P1.6 RX, and ESC P1.7 diode → CN3.1 → FC RX (P13.0, pin 1). That is what the
`--pin16` image assumes. A scope check on both CN3 lines is still the acceptance
step: 500 kbaud 8-O-1 on the ESC side must not be a 115200 KISS broadcast.
The P1.6 route has now completed a short zero-throttle arming bench check:
FC source `435dcf208e`, HEX SHA256 `8055c9c7964267b3da2ee80067ecc61572804b29dc11b2fad082f31385e70d94`;
ESC source `3726ab2`, archive `05fb5fd`, HEX SHA256
`0e32c987629dcf23e86c1e467b0f65ce7be67de5b6683a7456157f9b131e9b7b`.
Instrument-decoded CRC-valid frames showed ARM 0 → 1 → 0 for a three-second
handshake, all throttles zero, polling off. The operator confirmed successful
ESC arming. The FC remained disarmed and the test parameter returned to zero.
Raw decode evidence and qualifications are in the FC repository at
`docs/bench/escbus-zero-throttle-handshake.json` (commit `285f1611ed`).
This verifies the short P1.6 zero-throttle handshake, not P1.7 reception,
telemetry, nonzero motor control, sustained throughput or flight.

Firmware sends no TEL and no printf bytes in either mode; `putchar` is compiled
out and the transmit half is never enabled.

## Input semantics

Node address is 1. EEPROM settings select SERIAL_IN; fixed-throttle bench
injection is disabled. Only valid ESC Bus CTRL frames from the FC can supply
input. Wire throttle zero maps to internal AM32 zero; 1..255 map to normalized
47..2047. ARM=1 grants permission for the existing zero-input arming handshake,
not forced arming. ARM=0 and the 100 ms link timeout clear input, duty, arming
counters and switching state.

The UART ISR only enqueues bytes into a 64 byte SPSC ring; the foreground loop
parses at most eight bytes per pass and the bench duty ceiling is still applied
every 20 kHz tick. Queue overflow discards pending data and resets the parser.
Sustained 500 kbaud throughput and worst-case interrupt latency remain untested;
the short zero-throttle handshake above is the current hardware evidence.

## Receive-only v2 fixes and diagnostics

Build the newly named variant with
`python3 firmware/DirectApp/tools/build_escbus_rx.py --pin16-v2`.
This does not overwrite the archived original P1.6 or P1.7 images.

The original external receiver follows the zero-input path that sets
`old_routine=1`. On the subsequent first nonzero input, its `!old_routine`
gate skips `startMotor()` but still sets `running=1`. The v2 receiver always
performs the first driven commutation at that transition, keeps polling mode
selected, and enables comparator interrupts only after mode changeover.
A host test compiles the production setInput/startMotor functions; replacing
the fixed gate with the original reproduces the missing first-phase assertion.
Physical rotation still requires bench verification of the newly flashed image.

The original arming sound disables global interrupts for three 100 ms delays
inside the 20 kHz interrupt. V2 uses a bounded three-stage tick sequence without
delays or disabling EA. ARM=0, bus timeout, or nonzero input cancels the sound
and restores the PWM prescaler/period before motor commands continue. The old
main-loop signal-loss pseudo-reset is disabled when ESC Bus owns failsafe;
otherwise a bus outage could ultimately reach the macro's permanent loop.
ARM=0 and bus timeout also disable pending commutation timer interrupts.

V2 retains the 10% bench PWM ceiling and default disabled DirectApp gates.
It still sends no TEL or printf. UART priority 1 is below comparator priority 2
and commutation priority 3, while the 20 kHz task is priority 0. ISR workload
and physical latency are not established by code size or host tests.

RAM counters `escbus_foreground_passes`, `escbus_arm_notifications`,
`escbus_rx_overflows`, `escbus_starts` and `escbus_commutations` support
future diagnosis. They do not transmit on the bus. Re-read their addresses
from the exact image's map; this board has no SWD-accessible ESC runtime state
through the flight-controller probe.

`python3 tools/escbus/test_motor_state.py` runs startup/restart/cap and tone
boundary/cancel checks. `--negative-start` proves the old gate fails the
first-phase assertion. Existing host protocol/ring tests remain required.

## Compact CTRL-only variant (v3)

```fish
python3 firmware/DirectApp/tools/build_escbus_rx.py --pin16-v3-compact
```

This compatibility image is fixed to Node 1 / motor 1 on arm B, CW. It writes
`firmware/DirectApp/bench-variants/escbus_p16_rx_v3_compact/` and refuses to
alter an existing archive. It is `ESC_BUS_P16_RX=1` plus
`ESC_BUS_COMPACT_CTRL=1`; the default `ESC_BUS_NODE_ADDRESS=1` is equivalent to
the former explicit Node 1 define. `targets.h` rejects the compact macro without
a receive-only route and addresses outside 1..6.

## Fixed HEXA X node identity images

The compact CTRL frame has no node/destination field. Each ESC therefore needs
a distinct image with its fixed `ESC_BUS_NODE_ADDRESS`; a node consumes only its
matching 1-based throttle slot. Build with `--node1` through `--node6`:

| option | image name | node / motor | arm | propeller rotation |
|---|---|---:|:---:|:---:|
| `--node1` | `escbus_p16_node1_compact` | 1 | B | CW |
| `--node2` | `escbus_p16_node2_compact` | 2 | E | CCW |
| `--node3` | `escbus_p16_node3_compact` | 3 | F | CW |
| `--node4` | `escbus_p16_node4_compact` | 4 | C | CCW |
| `--node5` | `escbus_p16_node5_compact` | 5 | A | CCW |
| `--node6` | `escbus_p16_node6_compact` | 6 | D | CW |

Each image is P1.6 receive-only and compact-CTRL-only, retains the existing
10% bench ceiling and safety gates, has no TEL/printf, and leaves P1.7
high-impedance. Node provenance records the node, motor, arm and rotation as well
as source and protocol hashes. Existing archive directories are never
replaced; the builder refuses a node build if its target directory already
exists, even when a force option is supplied. Validate the table with:

```sh
python3 firmware/DirectApp/tools/test_build_escbus_rx.py
```

No node image is archived in this working tree yet, so this document quotes no
HEX hash for them: a hash here would describe an image that
`bench-variants/manifest.json` cannot verify. Build one node at a time from a
clean source commit and commit its archive together with `provenance.json`.

## TEL on this route

`ESC_BUS_TEL` defaults to 1, so the snapshot builder and the transmit path are
compiled into every image; only the runtime poll decides whether a node
answers. Legacy 16 byte CTRL is the only format with a poll field, so a node
that must report telemetry is built without `ESC_BUS_COMPACT_CTRL`
(`--node1-tel`..`--node6-tel`).

P1.7 is the transmit pin and is driven open-drain with a high latch: it can sink
but never push, and an idle pin is released (`AI8051U_ESC_PITFALLS` 2.4). The
UART ISR only sets a byte-done flag; the next byte is written from the 20 kHz
tick, so the send point keeps the commutation jitter bound and a 22 byte TEL
frame spans 1.1 ms, well inside the 6 ms poll window.

Nothing here has been bench verified: unlike the zero-throttle handshake, the
TEL route needs a scope on CN3.1 and a flight controller with
`SERVO_ESCB_POLL=1`.

The receive path differs from v2 in what counts as motor control. Only the fixed
12 byte compact CTRL (`B5 EC`, CRC-16 over SEQ..THR[5]) reaches
`escbusAppApplyCtrl`; the legacy decoder chain and the TEL transmitter are not
instantiated, and the map lists them as uncalled segments. There is no
automatic dual-format unlock: exactly one parser is compiled in, so noise cannot
switch a node between two interpretations of the same bytes.
`escbus_compact_feed` resynchronises by sliding a 12 byte window one byte at a
time, so a false sync pair inside a payload is rejected by the CRC instead of
stepping over a real frame. SEQ is not filtered: a duplicate, jumped or wrapped
sequence is a complete state snapshot, matching the legacy receiver.

That single-parser rule is not frame-origin authentication. A compact frame has
no type, destination or length field to check against its container, so any
CRC-valid 12 byte window anywhere in the byte stream is accepted as motor
control; the CRC only proves those twelve bytes are self-consistent. The
absolute statements in `docs/ESC_BUS_PROTOCOL.md` §4.2.1 about legacy frames or
management frames never being accepted apply to a node receiving through the
legacy parser, which has TYPE/dst/LEN to reject them.
`tools/escbus/test_escbus.c::test_compact_inside_legacy_mgmt` pins the known
case: a legal legacy `PARAM_RSP` whose payload starts with a compact CTRL is
accepted. Sending management frames to a compact CTRL-only node is an
unsupported configuration, not a tested one.

ARM still requires the zero-throttle handshake (`zero_input_count` plus
`directAppMotorEnablePermitted()`), so no single foreign frame can spin a motor
by itself; but an accepted frame is applied as a state snapshot with no source
authentication, which is a weaker property than "only throttle is affected".

Paired upgrade: the flight controller must select the same format with
`SERVO_ESCB_FMT=1`, which takes effect after a reboot because the FC worker
latches it once when it starts. A compact ESC under a legacy FC cannot parse a
legacy `CTRL` frame because the sync pair differs, so an ordinary CTRL stream
produces no frame on the compact parser; a legacy ESC under a compact FC sees a
sync byte it does not accept. That does not cover a legacy frame whose payload
happens to embed a CRC-valid compact CTRL, and the current FC runtime path only
ever emits the 8 byte legacy `CTRL` payload, so mixed sending is unsupported
rather than proven harmless.

Unchanged from v2: the 10 % `BENCH_DUTY_CEILING`, no TEL and no printf
(`putchar` is compiled out and the transmit half is never enabled), `P1.7` left
high-Z, and the closed DirectApp gates. The BenchRun Define field is restored
after the build.

Retained window: `escbusAppProcess` still surrounds `escbusAppHandleCompact`
with `ET4=0`, so the 20 kHz arming/timeout tick is excluded while a decoded
frame updates shared state. That exclusion has been narrowed but not removed
and has never been measured; it is an unmeasured window, not a jitter fix, and
no receive-path timing claim rests on it.

```
ESC source cd98c4f31683cbfd0a832f99429e9042fd42bd1d, archive ffb7014,
HEX sha256 433b7800137f7924eba01114f544712df25828fe53d97f322baa9297eca29e80,
code 18670, 0 Error(s), 168 Warning(s)
FC source 6bdb3f13dfca3f2d9e9437343092545f7bea277f,
ELF sha256 5ab64d3f3326e3139bd2c30e9fe33883629dccf54d17f18a5f6d2e30d346a0cb,
HEX sha256 591da59d2b433cf6da4347bb7f9256dc418e0fe2c0807439cb12a1cf0d22c04c
```

The hashes identify build outputs. Neither image is known to be flashed and no
compact frame has been decoded on the wire; the paired build record is in the FC
repository at `docs/bench/escbus-compact-build.json`.

## Bench safety

BenchRun gates permit motor coil energization (including startup tones), but this
image retains the bench duty ceiling and never forces nonzero throttle. Use a
prop-free secured motor and a current-limited supply. The bench protections are
not qualified; a low ceiling is not overcurrent protection.

## Companion flight controller

`/home/Sighthesia/0_Files/Producing/Hardware/MCU/Infineon/ardupilot`. Use its
AP_ESCBase protocol 52 implementation; the protocol 51 / 115200 KISS broadcast is
incompatible. A build on either side does not identify the firmware actually
flashed — compare SHA256 on both ends.

Run `python3 tools/escbus/run_host_tests.py --strict`,
`python3 firmware/DirectApp/tools/verify_direct_app.py` and
`python3 tools/escbus/check_sync.py` before archiving an image.
