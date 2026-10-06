# AI8051U AM32 Board Validation

Board under test: two-node ESC, U1 (A) and U5 (B), `docs/Netlist_五寸六旋翼_双路BLDC电调_2026-09-14.tel`.
Firmware: AM32 2.21 on AI8051U-34K64-QFN48, external 40 MHz crystal.

This document is the pre-flight and post-flash procedure for one board. Software
gates are automated and run before every flash; the measurements below are not,
and each one stays **NOT VERIFIED** until someone puts a probe on the pin and
records the number. A gate that passes tells you the image is the one you asked
for — never that the board behaves.

## 0. Safety envelope

- **No propellers.** Remove props before any image that can enable the power stage.
- **No profile auto-enables the power stage.** `ESC_POWER_STAGE_ENABLE` is 0 in
  every profile (enforced by `#error` in `app/Inc/esc_image_profile.h` and by
  `tools/verify-image-profile.py`). The gate drivers only come up from an
  explicit runtime call, i.e. a bench `test run` with `nFAULT` healthy.
- **Never flash without `APP_HEX=`.** Bare `tools/flash-app.sh` dies rather than
  guess. A bare flash after `build-profile.sh` cannot silently install a
  diagnostic image: the helper deletes the default HEX before rebuilding it.
- **`nFAULT` low locks up and does not auto-restart.** That is intended. If
  `nFAULT_1` is low after power-on, fix the hardware before looking at firmware.
- **`ENABLE_1` is pulled down by R17 (10k).** Drivers are off during reset even
  with no firmware running.

## 1. Software gates (run first, every time)

```sh
python3 tools/verify-esc-build-contract.py     # hardware contract in targets.h
python3 tools/verify-image-profile.py          # profile mapping, selector = PRODUCTION
python3 tools/verify-isr-shared-state.py       # cross-ISR volatile contract
python3 tools/verify-runtime-config.py         # runtime config record layout
python3 tools/verify-esc-image.py \
    app/Objects/AM32_AI8051U.hex app/Listings/AM32_AI8051U.map
git diff --check
```

`verify-esc-image.py` parses the Intel HEX and the Keil MAP rather than matching
text: it checks record framing and checksums, rejects any record type other than
`00`/`01`, confirms the image fits the 34 KB IROM window, confirms the reset
`LJMP`, confirms all five vectors (`1, 4, 5, 20, 21`) sit at
`0xFF0000 + 8*n + 3` as 3-byte `LJMP`s with the rest of each 8-byte slot
erased, confirms no other slot in `0..31` holds a vector, and confirms the
source profile is `PRODUCTION` with power stage, motor test, telemetry and the
console compiled off.

It also refuses a HEX/MAP pair that came from different builds. Only one
`app/Listings/AM32_AI8051U.map` survives a profile build, so pairing a HEX with a
stale MAP is easy to do by accident. The MAP's `Program Size:` line reports
`code` (used CODE class) and `const` (HCONST); both live in the `0xFF0000` space
the HEX is generated from, so `code + const` must equal the parsed byte count
exactly. That ties the two files together by content instead of by timestamp,
which matters because `build-profile.sh` legitimately rewrites both files when it
rebuilds the factory image.

To gate a diagnostic image, name its profile — the structural checks are
identical and only the switch expectations change:

```sh
python3 tools/verify-esc-image.py --expect-profile timing \
    app/Objects/AM32_AI8051U.hex app/Listings/AM32_AI8051U.map
python3 tools/verify-esc-image.py --expect-profile full-bringup \
    app/Objects/AM32_AI8051U.hex app/Listings/AM32_AI8051U.map
```

Run those **inside** the helper's build window, while the selector is on that
profile — `build-profile.sh` restores `PRODUCTION` before it returns, so once it
finishes `--expect-profile timing` will correctly report that the source tree is
on `PRODUCTION`. Power stage, motor test and telemetry must be off for every
profile the gate accepts. The saved copy at `app/Objects/<profile>/` is the
artefact to flash; the HEX and MAP at the default paths are the factory rebuild,
which is why the gate always names both files explicitly.

After each `tools/build-profile.sh <profile>`, re-run
`python3 tools/verify-image-profile.py` and confirm the selector is back on
`PRODUCTION`.

## 2. P4.5 — BEMF virtual neutral

**NOT VERIFIED.** Measure at `V_NEUTRAL_1` (P4.5, which shares its pad with the
comparator's inverting input P4.4).

- Motors disconnected or held still, so the three phase sense voltages are at rest.
- `V(P4.5) ≈ (V_phaseA + V_phaseB + V_phaseC) / 3`, within the resistor network's
  tolerance. Measure the three phase divider nodes too, then compute the average.
- This is a divider, not an ADC channel. ADC on this part only covers P0.x/P1.x,
  and the BEMF pins are not ADC inputs — zero-crossing detection goes through the
  comparator only. Do not substitute an ADC reading.
- **Low `V(P4.5)` makes the comparator threshold wrong**, so a wrongly scaled
  `VOLTAGE_DIVIDER` in `app/Inc/targets.h` silently disables low-voltage
  protection. Record the measured value next to `VOLTAGE_DIVIDER = 80`
  (33k:4.7k → 8.021 → ×10) and confirm they agree.

## 3. P3.0 — 20 kHz period and ISR load (the timing image)

**NOT VERIFIED.** This is the measurement the timing profile exists for: the
20 kHz loop's cost is the one number in the design that is still an estimate
(`tenKhzRoutine()` is a ~220-line 32-bit PID routine in a 50 µs window).

Flash the timing image — **disconnect the U4/U8 USB-UART cable before powering
on** (see below):

```sh
APP_HEX=app/Objects/timing/AM32_AI8051U_timing.hex     tools/flash-app.sh  # U1
APP_HEX=app/Objects/timing/AM32_AI8051U_b_timing.hex   tools/flash-app.sh  # U5
```

Probe **P3.0** against board ground. In this image P3.0 is high only while
`tenKhzRoutine()` runs inside `TWENTY_KHZ_IRQHandler()`:

⚠ **Ignore the first ~3.5 seconds after power-on.** The timing profile keeps
`ESC_BRINGUP_LED=1` (that is what calls `escHeartbeatInit()` and puts P3.0 into
push-pull mode), so the boot stage beacon still runs first: P3.1 blinks the stage
count and P3.0 is still the 8 Hz liveness square wave, not the probe. Start the
scope **after** the beacon finishes — a P3.0 pattern that never settles into a
clean 50 µs period means you are still looking at the beacon. The two are made
mutually exclusive in code, so P3.0 never carries both at once.

| Measurement | Expected | Meaning if wrong |
| --- | --- | --- |
| Period | **50 µs** (20 kHz) | TMR4 reload wrong, or interrupts are being lost |
| High pulse | worst case < 50 µs; expect 20–55 % duty | see below |
| P3.1 | steady high, no activity | P3.1 moving means the stage beacon is still running |

Record **min / max / average** high-pulse width across motor states, not one
sample. High-pulse duty is the ISR load:

- ~20–30 % — healthy.
- Worst case approaching 100 % — the loop cannot fit its window. Reduce by
  disabling unused PID loops at the parameter level (preferred, no code change),
  or lower `LOOP_FREQUENCY_HZ`. **Do not** raise `PID_LOOP_DIVIDER` expecting the
  peak to drop: it only lowers the average, and the peak is the number that
  overruns.

The probe brackets `tenKhzRoutine()` only, so it **excludes** the ISR entry/exit
overhead (roughly 40–70 clocks). The reading is a lower bound; treat it as "how
much room is left before 50 µs", not as an exact cycle count.

**Why the USB-UART cable must come off.** P3.0 is the ISP RX pin and P3.1 the ISP
TX pin; the adapter's TX drives P3.0 too. This image configures P3.0 as a
push-pull output, so two outputs fight. `P3.0/P3.1` are diagnostic outputs only in
this image — no UART is routed to them.

## 4. P1.7 / CTRL_TX — before and after the BAT54

**NOT VERIFIED.** Two probe points, because they fail differently:

- **P1.7**, before the diode (UART1 TX output, via R2 33Ω to the bus).
- **CTRL_TX** on CN3, after the BAT54 — this is what the flight controller and the
  other MCU actually see.

Flash a **service** image for this (the console is where the traffic comes from),
connect at CN3, and drive `@1 status`:

```sh
tools/build-profile.sh service
APP_HEX=app/Objects/service/AM32_AI8051U_service.hex     tools/flash-app.sh  # U1
APP_HEX=app/Objects/service/AM32_AI8051U_b_service.hex   tools/flash-app.sh  # U5
python3 tools/debug-uart-console.py /dev/ttyACM0     # or a 115200 8N1 terminal
```

Check:

| Check | Expected | If it fails |
| --- | --- | --- |
| Idle level, both points | high, ≈ VCC | Port mode, not baud rate — see below |
| Start bit | clean low, ≈ 87 µs at 115200 | port mode / wiring |
| Idle-high **after** the diode | high | diode orientation, or load from the peer RX |

**A low idle level here is a port-mode fault, not a baud-rate fault.** The two
look alike on the wire (illegal bit patterns such as `0x3F`/`0xFF`), but the
cause is different. `P1SR` (`0x7EFE21`) and `P1DR` (`0x7EFE29`) both reset to
`1111,1111`, and **`0` is the fast/strong setting** — changing only the direction
bits leaves the pin at `SPEED_LOW + DRIVE_MEDIUM`, which loads the bus like a
quasi-bidirectional pin. Verify idle high near VCC before touching the baud rate.
P1.6 (RX) must be high-impedance with pulls off, or each MCU adds a ~4 kΩ pull-up
to the shared bus.

Also confirm **one node answers, one stays silent**. Two TX lines share the bus
through diodes: if both talk at once the signals superimpose into something
neither host nor MCU can parse. Always address explicitly (`@1 …`), and on a
single-node bench bring-up connect **one board at a time**.

## 5. Production image — silence is the pass condition

**NOT VERIFIED.** The default image carries KISS receive and the AM32 control loop
and nothing else: no console, no telemetry, no beacon, no motor test.

```sh
tools/build-profile.sh production
APP_HEX=app/Objects/production/AM32_AI8051U_production.hex     tools/flash-app.sh  # U1
APP_HEX=app/Objects/production/AM32_AI8051U_b_production.hex   tools/flash-app.sh  # U5
```

- Power on with the console port attached and **no flight controller sending**.
  The board must emit **nothing** on CN3. Silence is the expected result, not a
  fault — `@1 ping` on a production image is silent by design because there is no
  console compiled in. To prove the firmware is alive, use the full-bringup image
  instead (§7).
- Then send valid KISS frames from a flight controller. `esc_serial_frames_ok`
  must rise. Garbage on the wire must not make it speak: a lost frame is the
  designed behaviour, not a fault.
- Repeat for U5. Confirm both nodes read their own eRPM byte and do not contend
  for throttle.

## 6. Service image — single-node replies

**NOT VERIFIED.**

```sh
tools/build-profile.sh service
APP_HEX=app/Objects/service/AM32_AI8051U_service.hex   tools/flash-app.sh  # one node
python3 tools/debug-uart-smoke.py /dev/ttyACM0           # expects PONG
```

| Command | Expected |
| --- | --- |
| `@1 ping` | `HS …` handshake then `PONG node=1 …` |
| `@1 report` | boot self-check line (buffered at boot, **not** transmitted — this is the reply) + `trace=2345678` |
| `@1 status` | live fields + `trace=` + `rst=` + `boot=` + `tele=` |
| `@2 status` (U5 only) | replies from U5; U1 stays silent |

Reading the fields:

- `trace=2345678` — boot ran to completion. A shorter trace means it stopped
  before `playStartupTune()`.
- `rst=0` — no soft reset since power-on.
- `rst=1 …` — the previous soft reset was recorded (idle/armed timeout). Expected
  with no flight controller attached; stops once KISS frames arrive.
- `boot=0` — software reset; `boot=1` — power-on or watchdog.
- `tele=` — periodic telemetry interval. **Must be 0.** Non-zero means the one
  remaining unsolicited-TX path is open, and two nodes on the diode-OR bus would
  superimce.

If a node is silent where it should answer, check in this order: P1.6 RX wiring
(CN3.2 via R1 100Ω), RX/TX not swapped, common ground, baud rate, then whether the
crystal started.

## 7. Full-bringup image — does the firmware run at all?

**NOT VERIFIED.** Production and timing both drive P3.0/P3.1; the console does
not. Use this image when you need to prove the firmware is alive without a host.

```sh
tools/build-profile.sh full-bringup
APP_HEX=app/Objects/full-bringup/AM32_AI8051U_full-bringup.hex     tools/flash-app.sh
APP_HEX=app/Objects/full-bringup/AM32_AI8051U_b_full-bringup.hex   tools/flash-app.sh
```

**Disconnect the U4/U8 USB-UART cable first** — same reason as §3.

Count the boot blinks (LED1 or, better, the scope on P3.1):

| Blinks | Stops at |
| --- | --- |
| 0 | firmware not running: not flashed, stuck in USB download mode, or bad reset vector |
| 1 | `main()` entry — reset vector, startup code and clock are all correct |
| 2 | `initCorePeripherals` done — **crystal oscillating** |
| 3 | settings loaded, control-bus self-check **buffered in RAM** (nothing goes out on the bus — fetch it with `@n report`) |
| 4 | main loop entered, interrupts live, ESC control running |

After that, **P3.0 must show a clean 8 Hz square wave, 125 ms period** — that is
TMR4 divided from the 20 kHz interrupt, so it proves the interrupt is actually
being serviced rather than merely enabled. "LED is lit" does not prove that; the
square wave does.

## 8. Bench image — forced shutdown paths

**NOT VERIFIED.** This image adds the fixed-duty test command. It still does not
enable the power stage at boot.

```sh
tools/build-profile.sh bench
APP_HEX=app/Objects/bench/AM32_AI8051U_bench.hex     tools/flash-app.sh  # U1
APP_HEX=app/Objects/bench/AM32_AI8051U_b_bench.hex   tools/flash-app.sh  # U5
```

With props removed, drive `ENABLE_1`/`nFAULT_1` and watch the three shutdown
triggers. **Each must force both `allOff()` and `driverDisable()`** — the gate
drivers must go high-impedance, not merely stop switching:

| Trigger | Command | Expected |
| --- | --- | --- |
| Normal stop | `test arm` then `test run 10 2000`, then `test stop` | drivers off at `test stop` |
| Timeout | `test run 10 2000`, do not stop | drivers off after 2000 ms |
| nFAULT | pull `nFAULT_1` low mid-run | drivers off immediately, no auto-restart |

Bounds are enforced at 20 % duty and 2000 ms. `test arm` only authorises; it does
not start. A `test run` still needs a normal AM32 unlock and a healthy `nFAULT`.

## 9. Result record

Fill one row per board. Leave anything unmeasured as NOT VERIFIED rather than
guessing — several numbers here (ISR load, `delayMicros` calibration) are the
basis for safety-relevant decisions and must not be carried over from another
board without a fresh measurement.

| Check | Section | Value | Date | By |
| --- | --- | --- | --- | --- |
| Gates all pass | 1 | | | |
| P4.5 = phase average | 2 | | | |
| P3.0 period / high-pulse min, max, avg | 3 | | | |
| P1.7 + CTRL_TX idle high, clean start bit | 4 | | | |
| Production silent until KISS (U1, U5) | 5 | | | |
| Service single-node replies, `tele=0` | 6 | | | |
| Boot blinks, P3.0 8 Hz / 125 ms | 7 | | | |
| Bench `test stop` / timeout / nFAULT all force `allOff()` + `driverDisable()` | 8 | | | |

## 10. Known-unverified items carried from the design review

These are not covered by the steps above and remain open:

1. **ISR load is an estimate, not a measurement.** §3 measures it; until it is
   recorded, the worst case (three PID loops) is modelled at roughly 55–111 %
   depending on the real cycles-per-instruction of the 1T core.
2. **`delayMicros` is calibrated by constant** (`DELAY_MICROS_PER_TICK=3`), not by
   measurement. It decides whether the input-tune pause is ~120 ms or ~1.8 s —
   a 15× spread. Needs a scope measurement.
3. **Unlock stalls the 20 kHz loop for the input tune.** Upstream AM32 behaviour,
   preserved verbatim under the porting contract; UART frames are dropped and the
   comparator is unserviced during it. If a flight controller drops the link
   because of it, the only lever inside the contract is the
   `low_voltage_cut_off` parameter.
4. **No watchdog-covered proof of the soft-reset path** beyond `rst=`/`boot=`.
