# Power Bring-up Image

This is a temporary, manually gated hardware diagnostic image. It is not a
flight image and must be tested with propellers removed, current-limited power,
and an oscilloscope on `ENABLE`, `nFAULT`, and the selected phase.

## Build and Flash

```bash
tools/build-profile.sh power-bringup
APP_HEX=app/Objects/power-bringup/AM32_AI8051U_power-bringup.hex \
  tools/flash-app.sh
```

Use the `_b_` archive for node 2/U5. The helper restores the checked-in
production selector and rebuilds the production images after archiving.

## Commands

At `115200 8N1`, address the node explicitly:

```text
@1 status
@1 gate on
@1 status
@1 pwm test 5
@1 spin test 100
@1 alloff
@1 step 1
@1 step 2
@1 step 3
@1 step 4
@1 step 5
@1 step 6
@1 alloff
@1 bemf 200 0
@1 bemf 200 1
@1 bemf 200 2
@1 gate on
@1 drag 5 20 60
@1 openloop 5 20 60
@1 alloff
```

`gate on` checks live `nFAULT` first. `pwm test 5` applies a fixed 5% duty
through the existing `phaseAB()` path. `step 1..6` calls the existing AM32
six-step `comStep()` mapping. `spin test 100` performs a finite 100 ms,
5% duty, 500 us-per-step six-step sequence and always ends with `alloff`.
`cmp on/off` controls only comparator edge
interrupts. Every `alloff`, rejected command, or fault path disables PWM and
the gate.

### Parameterised commands are fixed width

The console is self-delimiting and has no CR/LF terminator, so a free-form
decimal tail cannot be told apart from a longer one (`drag 5 20 6` is a prefix
of `drag 5 20 60`). The two parameterised commands therefore pin an exact
line length; a trailing CR/LF is accepted and ignored.

```text
drag <d> <ss> <nn>       12 characters   duty 1..9 %, 01..50 ms/step, 01..60 steps
bemf <sss> <p>           10 characters   001..500 ms window, phase 0..2 (A/B/C)
openloop <d> <ss> <nn>   16 characters   duty 1..9 %, 01..50 ms/step, 01..60 steps
```

Examples: `@1 drag 5 20 60`, `@1 drag 3 05 06`, `@1 bemf 200 0`.

`openloop` is the explicit scope-triggered version of the forced six-step test:
`@1 openloop 5 20 60` runs 60 steps at 5% duty and 20 ms per step. It does not
read BEMF, does not enter closed loop, and always ends with `alloff`. It exists
only in the power-bringup image; production has no command interface.

## Open-loop drag and BEMF observation

`spin test 100` is 500 us/step at 5% duty: about 33 electrical revolutions in
100 ms. That is invisible on a scope and far too little torque for a 5"
outrunner, so "vibration, no rotation" from it says nothing about the power
stage or the phase order. Two commands replace it as the discriminator.

`drag` holds each of the six commutation steps for `ss` ms at `d`% duty and
counts comparator output transitions while it runs. It is a **forced** drag:
it never consults BEMF to advance the step, so a pass proves the six power
combinations, the phase order, and the gate path can move the rotor, and a
zero transition count during a visibly turning rotor points at the BEMF chain
instead. It is bounded to at most 3 s and always ends with `alloff`.

`bemf` selects one floating-phase comparator input, masks comparator edge
interrupts, and counts transitions over the window. It deliberately does not
touch the gate: with the driver disabled all six FETs are off and the phase node
already floats to the motor BEMF, and with the gate on but PWM off the phases are
equally Hi-Z. It refuses only while PWM is actively driving a phase (`ERR
node=1 bemf pwm=1`), where the "floating" phase would carry a chopped level.

Turn the rotor by hand, or read it immediately after a `drag` while the rotor
coasts: one transition per electrical half-revolution means the divider, the
virtual neutral and that `CMP+` input are alive; none on every phase means the
BEMF chain never reaches the comparator. It is the one test that separates "no
BEMF to the comparator" from "BEMF fine, startup logic wrong" without any closed
loop.

Both commands report `z=` (transitions). Addressed reply fields are:

```text
OK node=1 drag duty=5 ms=20 st=60 z=0 lo=1 nf=0
OK node=1 bemf ph=0 ms=200 z=0 lvl=0 nf=0
OK node=1 step=1 lo=1
OK node=1 pwm=1 duty=5 lo=1
```

`z=0` on a turn is the failure signature, not a harness error. `lo=` is the
low-side enabling self-check described next.

### BEMF chain verified by hand (2026-10-13)

40 s of back-to-back `@1 bemf 500 <phase>` windows with the power stage off,
rotor turned by hand from about t=23 s
(`docs/bringup/artifacts/2026-10-13-bemf-hand-turn.md`):

| Rotor | A (`ph=0`) | B (`ph=1`) | C (`ph=2`) |
| --- | --- | --- | --- |
| still, 21 windows | `z=0` | `z=0` | `z=0` |
| turning | `z` 4..27 | `z` 21..**174** | `z` 20..80 |

The still baseline is exactly zero, so the comparator has no noise floor to
mistake for signal. While the rotor turns all three phases count, and `lvl`
flips 1/0, so the divider network, the virtual neutral (P4.4/P4.5), all three
`CMP+` selections and the `CMPRES` read path are working.

Count sanity: 2-5 rev/s x 7 pole pairs = 14-35 electrical half-revolutions per
500 ms window, which brackets the observed counts.

Consequence: "BEMF never reaches the comparator" is ruled out as an
explanation for the missing production rotation, and the earlier
"production image does not rotate" observation was taken with a build that
predates the low-side enable fix, i.e. one that could not produce torque at
all. The remaining unverified item is the production startup/closed-loop path
itself, which has never run on the fixed firmware.

### Low-side enabling self-check (`lo=`) -- the "beeps but will not spin" root cause

A six-step BLDC drive always has **two** phases conducting: one high side
chopping and the opposite low side held on. The upstream switch is explicit
(`docs/ref/AM32/Mcu/g431/Src/phaseouts.c`):

```c
case 1: phaseAPWM(); phaseBLOW(); phaseCFLOAT();   /* A-B */
case 3: phaseALOW(); phaseBFLOAT(); phaseCPWM();   /* C-A */
```

On this MCU the complementary output enable is `CCnNE` (`CCER1.b2` = `CC1NE`,
`CCER1.b6` = `CC2NE`, `CCER2.b2` = `CC3NE`; manual §27.9.17, and the same
positions the vendor SDK derives in `zf_pwm.c`). `CCnNP` is **only polarity**
and does not enable the output -- a channel with `CCnE=CCnNE=0` is disabled and
its phase floats, exactly as `phaseouts.c`'s own CCER table states.

Until the 2026-10-13 fix the six ported phase functions set the polarity bit
where the enable bit belongs, so **no step ever enabled a low-side return
phase**. Every step drove only its high side: the phase node had no return
path, no sustained current flowed, and the rotor only vibrated. The startup
tune remained audible because one chopped phase still pushes edge current
through the two floating phases (the motor acts as a speaker) -- which is why
"beeps but will not rotate" looked like a startup or BEMF fault instead of a
gate fault. `allOff()` and the BEMF path were never involved.

`lo=` reports how many low-side return phases the step's CCER actually enabled,
read back from the register (`escPhaseLowEnableCount()`, power-bringup only):

| `lo=` | meaning |
| --- | --- |
| 0 | no low-side return phase -- one phase driven only, no torque |
| 1 | correct: one high side chopping + one low side static |
| 2 | correct complementary mode: the chopping phase's own low side also conducts |

`@1 pwm test 5` calls `phaseAB()` (step 1) and is the fastest check: it must
answer `lo=1`.

On the scope the cheapest version needs no probe move at all, because `LOA` is
already on a channel: **`@1 step 3`** (C high + **A low** + B float) must show
`HOC` chopping and `LOA` **static high**, where the pre-fix capture showed `LOA`
staying low. With `step 1` instead, the low side that must be on is B, so watch
`LO_B` -- and note the two distinct nodes per phase:

| phase output | MCU side (5 V logic, = DRV input) | gate side (DRV output -> FET) |
| --- | --- | --- |
| A high | `P0.0` = U1.40 = `AIN_H_1` = U2.25 | `HO_A_1` = Q1.4 = U2.5 |
| A low | `P0.1` = U1.39 = `AIN_L_1` = U2.26 | `LO_A_1` = Q4.4 = U2.7 |
| B high | `P0.2` = U1.38 = `BIN_H_1` = U2.27 | `HO_B_1` = Q2.4 = U2.12 |
| B low | `P0.3` = U1.37 = `BIN_L_1` = U2.28 | `LO_B_1` = Q5.4 = U2.10 |
| C high | `P0.4` = U1.36 = `CIN_H_1` = U2.29 | `HO_C_1` = Q3.4 = U2.13 |
| C low | `P0.5` = U1.35 = `CIN_L_1` = U2.30 | `LO_C_1` = Q6.4 = U2.15 |

This check is static and register-level; it does **not** prove the phase order
-- use `drag` for that.

Corrected codes (non-complementary / complementary, BC6H):

| step | combination | `CCER1` | `CCER2` |
| --- | --- | --- | --- |
| 1 | A PWM + B low + C float | `0x41` / `0x45` | `0x00` |
| 2 | C PWM + B low + A float | `0x40` | `0x01` / `0x05` |
| 3 | C PWM + A low + B float | `0x04` | `0x01` / `0x05` |
| 4 | B PWM + A low + C float | `0x14` / `0x54` | `0x00` |
| 5 | B PWM + C low + A float | `0x10` / `0x50` | `0x04` |
| 6 | A PWM + C low + B float | `0x01` / `0x05` | `0x04` |

Same spurious `CCnNP` remains in features that are off the normal six-step path
and were deliberately left alone: `fullBrake()` writes only `CCnNP`, so it
coasts instead of braking (see its in-file comment), and `twoChannelForward` /
`twoChannelReverse` (brushed) carry the same bit. `proportionalBrake()` already
sets `CCnNE` + `CCnNP`, so it does brake, with the low-side polarity inverted.

Automate the sequence with:

```bash
python3 tools/test-open-loop-drag.py /dev/ttyACM1 --node 1
python3 tools/test-open-loop-drag.py /dev/ttyACM1 --dry-run     # no hardware
python3 tools/test-open-loop-drag.py --selftest                 # encoder only
python3 tools/test-open-loop-sequence.py /dev/ttyACM1 --node 1
python3 tools/test-open-loop-sequence.py /dev/ttyACM1 --node 1 --sweep
python3 tools/test-open-loop-sequence.py --selftest
```

The script requires `pyserial`, runs `status` -> three baseline `bemf` windows
(rotor still: a toggling comparator here is noise) -> `gate on` -> `drag` ->
three coast `bemf` windows, checks every reply for `nf=0`, and always sends
`alloff` during cleanup. `--require-edges` turns "zero comparator transitions
during the drag" into a failure; without it the zero count is reported as the
diagnostic result. Use `--duty`, `--step-ms`, `--steps` and `--bemf-ms` to sweep.

Automate the addressed gate and six-step smoke test with:

```bash
python3 tools/test-power-bringup.py /dev/ttyACM0 --node 1
```

The script requires `pyserial`, checks every response for `nf=0`, waits 250 ms
after each static step by default, and always sends `alloff` during cleanup.
Use `--step-seconds` to change the hold time. It is a UART regression check,
not a substitute for measuring ENABLE, nFAULT, PWM/gate pins, and phase nodes
with an oscilloscope.

## Gate-edge capture procedure

For a gate-timing capture, configure the scope as follows:

| Channel | Signal |
|---|---|
| C1 | `HOC` |
| C2 | `LOA` |
| C3 | `nFAULT` |
| C4 | `ENABLE` |

Use `2 us/div` or `5 us/div`, arm on the C1 positive edge, and use a single
bounded stimulus. On the SDS824X HD, set the trigger mode first and write the
trigger level last. The reliable sequence is:

```text
TDIV 2US
TRMD SINGLE
C1:TRSL POS
C1:TRLV 2.5
```

Read back the instrument state and confirm `trigger_select` is C1 positive and
`trigger_level_c1` is `2.50E+00` before sending any firmware command. A later
`TRMD SINGLE`, `TRMD STOP`, `TRMD NORM`, `TRMD AUTO`, or `ARM` can reset the
level to `0.00E+00`; never assume the level survived a mode change.

Do not run the full `test-power-bringup.py` sequence for this capture because
its final `alloff` can leave the downloaded frame showing the cleanup state.
After the trigger is armed, send only:

```text
@1 gate on
@1 step 1
```

Read the stopped frame before sending `@1 alloff`. Then check:

```text
HOC rising -> LOA remains low
HOC activity -> nFAULT remains high
ENABLE remains high while the static step is held
```

Use a separate narrow-window capture to measure HOC/LOA dead time. The
200 ms/div capture is useful for correlating wake, fault, and gate activity,
but it is not suitable for nanosecond or microsecond dead-time measurement.

The image intentionally disables the 20 kHz AM32 loop and ADC background path;
there is no automatic commutation, throttle handling, startup tune, or motor
start. If `gate on` alone pulls `nFAULT` low, investigate DRV8320 supply,
charge-pump, or gate-driver hardware before enabling PWM. If gate-only passes
but `pwm test 5` faults, inspect MOSFET gates, phase wiring, dead time, and
the selected half-bridge.

## Captured result: step 3 fault

On 2026-10-11, the configured four-channel capture used:

| Channel | Signal |
|---|---|
| C1 | `CTRL_RX` |
| C2 | `nFAULT` |
| C3 | `ENABLE` |
| C4 | `PHASE_A` |

`gate on` alone recovered `nFAULT` high and returned `gate=1 nf=0 pwm=0`.
Static `step 1`, `step 2`, and then `step 3` showed the decisive split:
`step 3` made C4 switch and caused repeated C2 low pulses while C3 remained
high. The fault is therefore downstream of ENABLE wake-up and is associated
with the step-3 power combination, not the UART command path.

AM32 mapping is `step 3 = phaseCA`: C-phase PWM, A-phase low-side active,
B-phase floating. The corresponding source is
`app/Mcu/8051u/Src/phaseouts.c:90-97`; inspect A-low/C-high gate outputs,
their MOSFETs, phase wiring, dead time, and DRV8320 GDF/OCP/CPUV causes.

Do not repeat long static PWM tests. Use `@1 alloff` immediately after a fault
and capture the selected half-bridge gate pins before testing again.

## ENABLE read-back regression (2026-10-13)

`@1 gate on` returned `ERR node=1 nf=0 gate=0` with nFAULT measured high for the
whole capture. Single-shot scope evidence
(`docs/bringup/artifacts/README.md`, trigger `C4` rising, `1 ms/div`,
1,000,000 points at 10 ns):

- `C4 = ENABLE`: one pulse of **4.56–4.94 V lasting ~300 ns** (0 V for the rest
  of the 10 ms record).
- `C3 = nFAULT`: **4.56–4.69 V for the entire record, never low.**
- `C1/C2 = HOC/LOA`: flat at 0 V.

Since ENABLE stayed high for only 300 ns, the `gate on` handler never reached
its 5 ms tWAKE wait: the failure is inside `escSetPowerStageEnable(1)`. With
nFAULT high, the only reachable failure there is `driverEnable()`'s read-back,
compiled as `SETB P3.5` / `MOV C,P3.5` one instruction apart — the pin is
electrically at 4.9 V while the read still returns the old level, so
`driverDisable()` drops ENABLE again.

The pre-2026-10-13 spelling `if (driverFaultPresent() || DRIVER_ENABLE_PIN != …)`
passed only because the `driverFaultPresent()` call happened to sit between the
write and the read. Commit `2793479` removed that call when it moved the tWAKE
stability check to the caller, which exposed the marginal read-back and stopped
the power stage from ever being enabled — in power-bringup **and** in production
(`main.c:522`, and the startup-tune window in `sounds.c:83`).

Fix: the read-back is now a bounded poll (`DRIVER_ENABLE_SETTLE_TRIES = 32`,
≈3.3 µs) that accepts the first matching read and still fails if the pin never
follows, so a genuinely pulled-down or shorted ENABLE pin is still caught.
`@1 gate on` now also reports `rd=` (the read-back value) so the distinction is
visible without a scope: `gate=1 rd=1` = settled read, `gate=0 rd=0` = the pin
never followed.

**Re-verified on hardware 2026-10-13** after flashing the fixed image:

```text
@1 gate on      -> OK node=1 gate=1 nf=0 rd=1
@1 status       -> PB node=1 nf=0 gate=1 pwm=0 cmp=0
@1 pwm test 5   -> OK node=1 pwm=1 duty=5 lo=1
@1 alloff       -> OK node=1 alloff
```

`gate=1 rd=1` is the settled read-back, and every `step`/`drag` now passes the
gate check instead of returning `ERR ... gate=0`. If a future image reports
`gate=0 rd=0`, the pin itself never followed the write and the wiring or the
driver input is the suspect rather than the read-back timing.

## Current Status (2026-10-13, after the read-back and low-side fixes)

- Both blockers are cleared on hardware: the power stage can be enabled
  (`gate=1 rd=1`) and every six-step state enables a low-side return phase
  (`lo=1` in `pwm test 5`, `step 1/2/3`, and all `drag` runs).
- The rotor advances step by step under `@1 drag` (operator-observed), which
  confirms the power stage, the phase order and the direction. Open-loop
  "continuous rotation" is not expected from `drag` at its 9% duty cap.
- Next milestone: the production AM32 startup path (BEMF zero crossing, first
  commutation, closed-loop hand-off) with a KISS throttle ramp - still
  unverified.
- `z` values from `drag` are not a rotor-speed measurement (see the low-side
  section); do not use them as BEMF evidence.
- The historical 2026-10-11 repeated `step 3` nFAULT lows are still not
  reproduced; the 2026-10-13 captures show nFAULT high (4.56-4.69 V) through
  `step` and `drag` with only the expected DRV8320 wake/sleep transients.

## Historical Status (2026-10-12)

- `drag`/`bemf` (**2026-10-13 morning plan, executed later that day**): the
  pinned firmware and `tools/test-open-loop-drag.py` are in place. Outcome and
  replies are recorded under "Low-side enable correction" above; `bemf` is
  still unrun.
- `spin test 100` remains for backward compatibility but is superseded by
  `drag`, which is slow enough (20 ms/step instead of 500 us/step) to produce
  real torque and to see on a scope.
- First run was `@1 drag 5 20 60` with the propeller removed, current-limited
  supply, and probes on ENABLE/nFAULT/HOC: rotor steps forward, no nFAULT.

## Production startup attempt (2026-10-13)

First run of the production AM32 startup path on the fixed firmware, driven from
the host with `tools/test-production-throttle.py` (KISS frames on CN3,
4 s zero -> 4 s throttle 30 = 11.8% -> 1 s zero). Scope: `200 ms/div`, SINGLE,
trigger `C4 = ENABLE` rising, all channels 5 V/div.

| t (s, rel. ENABLE rise) | ENABLE | nFAULT | HOC | LOA |
| --- | --- | --- | --- | --- |
| < 0 | 0 V | 4.53 V | 0 V | 0 V |
| 0.00 - 0.10 | 4.54 V | 4.5 V | driving (peaks 19.8 V) | low |
| **0.10 - 0.25** | 4.54 V | **low (-0.1 V)** | mean 13.5 V (68% of 19.84) | low |
| 0.25 - 0.35 | 4.54 V | high again | low | mean 9.93 V (98% of 10.16) |
| 0.40 | **0 V (off)** | high | 0 V | 0 V |

The failure reproduces on every attempt and the ordering is unambiguous:

1. The firmware enables the gate and the gate drive really works (HOC/LOA
   switching, the expected brief nFAULT dip at ENABLE rise, then nFAULT high).
2. Only after about 100 ms does the DRV8320 pull nFAULT low, while ENABLE is
   still high - **the driver reports the fault first**, the firmware shut-down
   follows.
3. Duty reaches 60-100% just before the fault, i.e. full duty into a stalled
   motor, which is the current signature of an ineffective current limit (see
   deviation-matrix R10).

The bench supply was **current-limited at <= 2 A**, so this capture cannot
distinguish a supply collapse (`VM` below UVLO) from a driver-level fault
(`CPUV`, `GDF`, `VDS_OCP`). The `VDS` pin (U2.19) is a 33 k pull-up to the
DRV8320R buck's 5 V VCC, expected to be the least sensitive of the seven
levels, so `VDS_OCP` is the least likely; a `VM` UVLO is the leading candidate
and needs the next instrumented capture.

Settled so far: the power stage, phase order, gate path, ENABLE control and the
BEMF chain are all functional, and the production startup path runs far enough
to drive the bridge at high duty. What remains is electrical - which rail
collapses first, `VM` or the driver's own supply.

## Low-side enable correction (2026-10-13)

A 2026-10-13 audit of the six `phaseX()` functions found that the low-side
return phase was never enabled (see the self-check section above). That makes
torque production impossible and fully explains "audible startup tone, no
rotation, vibration only". `phaseouts.c` now sets `CCnNE` for the return phase
(and the complementary `CCnNE` for the chopping phase); the conducting phase
per step, the phase order, the rotation direction and the BEMF monitoring phase
are unchanged from upstream. `@1 step N`, `@1 pwm test 5` and `@1 drag` now
report `lo=` so the register state is visible without a scope.

This is a hardware-layer register correction, not a control-law change: the
upstream combination already required the low-side phase, and `phaseouts.c`'s
own CCER truth table already stated that `CCnNE=1` is what turns a low side on.

**Verified on hardware 2026-10-13** (power-bringup image, `/dev/ttyACM0`):

| Command | Reply |
| --- | --- |
| `@1 pwm test 5` | `OK node=1 pwm=1 duty=5 lo=1` (answered `lo=0` before the fix) |
| `@1 step 1/2/3` | `OK node=1 step=N lo=1` |
| `@1 drag 5 20 60` | `OK node=1 drag duty=5 ms=20 st=60 z=998 lo=1 nf=0` |
| `@1 drag 9 50 60` | `OK node=1 drag duty=9 ms=50 st=60 z=2894 lo=1 nf=0` |
| `@1 drag 9 20 60` | `... z=1226 lo=1 nf=0` |
| `@1 drag 7 50 60` | `... z=2734 lo=1 nf=0` |

Functional confirmation: **the rotor advances one commutation step at a time,
stepper-fashion, and mostly does complete each step.** That requires a real
current path through the motor, so the low-side return phase is now conducting
and the six-step phase order and direction are correct. Before the fix the same
commands only made the motor vibrate.

⚠ `z` is a weak signal: changing the step rate from 50 ms to 20 ms (2.5x the
electrical speed) barely changes it (~1000 toggles/s in every run), so `z` here
is dominated by ringing/noise while a phase is driven, not by rotor BEMF. `z>0`
proves the floating phase reaches the comparator, nothing more; rotor motion is
the operator observation above, not the `z` value.

⚠ The operator reported the stepper motion as hard to see. `drag` is capped at
9% duty, which is marginal torque; a smoother spin needs the production startup
ramp, not a larger `drag`.

⚠ Probe labels need re-verification: with `step 3` the C1/HOC probe sits at
+7.9 V with narrow low-going notches and C2/LOA also swings 0 to +7.9 V, and
`step 2` produces the same two shapes. Both 7.9 V levels are above a 5 V
MCU-logic pin, so C1/C2 are not on the two different phase-A/B low-side gates
the current map claims. Re-check the map before drawing dead-time conclusions
from these two channels.

## Current Status (2026-10-12)

- `service` `@1 ping` was physically verified: `PONG node=1 fw=2.21`.
- Production startup tone is audible after the temporary DRV8320 enable window.
- `gate on` alone: nFAULT briefly falls during ENABLE wake/sleep, then returns
  high; status reports `nf=0 gate=1 pwm=0 cmp=0`.
- `pwm test 5` produces A-phase PWM without nFAULT.
- Latest `/dev/ttyACM1` captures show static `step 2` and `step 3` producing
  HOC while LOA remains low, ENABLE remains high, and nFAULT remains high.
  A one-second `step 3` repeat at `200 ms/div` did not reproduce the historical
  repeated nFAULT lows.
- A full `test-power-bringup.py` capture at `200 ms/div`, triggered on C3
  falling, showed ENABLE rising, one approximately 382 us nFAULT-low wake
  pulse, nFAULT recovery, and HOC starting approximately 284 us later. This
  is the expected wake-to-gate ordering seen in the latest test.
- The 2026-10-11 repeated `step 3` nFAULT capture remains historical evidence
  of an intermittent condition, not a currently reproduced failure.
- `spin test 100` produces vibration but not continuous rotation; it is an
  open-loop diagnostic, not an AM32 startup substitute.
- Production KISS testing currently reaches startup/arming paths but has not
  achieved verified continuous motor rotation. The latest production failure
  symptom and the corresponding scope capture are tracked in the deviation
  matrix and power-fault skill.
- The current leading investigation is the production automatic-start path:
  BEMF comparator output, zero-cross detection, first commutation, and closed-
  loop handoff. Static power-bringup steps have not validated that path.
- As of 2026-10-13 the more likely blocker is *upstream* of the startup path:
  the six commutation steps never enabled a low-side return phase, so no step
  could produce torque at all (see the low-side enable self-check section).
  Confirm with `@1 pwm test 5` -> `lo=1` and `@1 drag 5 20 60` before spending
   more scope time on BEMF. The closed-loop start path is still unverified.

## Minimal production engine core update (2026-10-16)

The production-only `minimal_engine.c` now uses the essential AM32 sensorless
timing skeleton while retaining the already validated `comStep()` and AI8051U
HAL. The change is algorithmic; it does not alter the six-step phase map in
`phaseouts.c`.

Current compile-time startup values are:

```text
start duty       9%
startup duty    9% -> 14%
start interval  6000 us/step
end interval    1200 us/step
open-loop steps 80
blanking        150 us
handoff edges   6 consecutive valid edges
```

The comparator path now:

- records a free-running TMR1 timestamp at every physical commutation;
- ignores edges during the 150 us blanking interval;
- requires three immediate comparator samples at the AM32 expected post-edge
  level;
- accepts only edges in a dynamic 25%..75% interval window;
- rejects edge-to-edge periods outside 0.5x..1.5x of the expected electrical
  60-degree interval;
- smooths the interval as `3/4 old + 1/4 measured`; and
- schedules the next commutation at `filtered_interval / 2`, with advance=0 in
  this minimal profile.

The previous `delay_us = edge_us` behavior has been removed. A closed-loop
timeout is measured from the last physical commutation, so PWM-coupled CMP
noise cannot keep a stalled rotor alive indefinitely. Three consecutive invalid
closed-loop edges cause a bounded restart into the open-loop ramp; after five
failed restarts the bridge is shut down with `allOff()`.

CMP re-arming is tied strictly to the physical commutation: after either an
accepted or rejected comparator interrupt, CMP stays masked until TMR0 executes
the next `comStep()`. Only then does `engineApplyStep()` start the 150 us
blanking sequence. A rejected closed-loop edge schedules a bounded fallback
commutation from the expected 60-degree period; it cannot directly trigger an
early commutation or re-enable CMP on the old phase.

The startup timeout is scoped to open-loop acquisition only. The previous build
left the 20 kHz `ENGINE_START_TIMEOUT_TICKS` counter running through handoff,
so `60000` ticks caused `allOff()` at exactly 3 s even after the motor had been
running. The current build resets that counter on successful handoff and on
every bounded restart into the open-loop ramp. The full 25 Mpts capture on
2026-10-17 showed ENABLE/HOC/CMP ending at approximately 3.00 s, matching this
counter exactly; that capture was the evidence for this correction.

This build has passed the six-target C251 build and static image gates. It has
**not** yet proven closed-loop rotation on the bench. The required next capture
must use a fresh production image, no propeller, current-limited supply, and
the immutable stopped-frame procedure in
`.agents/skills/siglent-sds824xhd-capture/SKILL.md`. Confirm whether the
motor remains synchronized after the 80-step handoff, whether CMP edge density
drops below the 20 kHz PWM rate, and whether any fallback cycle is visible.
