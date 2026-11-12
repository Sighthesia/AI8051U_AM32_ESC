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
Physical 500 kbaud throughput and interrupt latency remain untested.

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
