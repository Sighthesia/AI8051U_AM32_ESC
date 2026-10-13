---
name: stc-ai8051u-power-fault-analysis
description: Analyze AI8051U dual-ESC DRV8320 power-stage captures and power-bringup results. Use when gate on/off causes nFAULT transients, a fixed PWM or commutation step triggers nFAULT, ENABLE stays high while nFAULT pulses, or production AM32 startup differs from manual six-step tests.
---

# AI8051U Power Fault Analysis

## Scope map

- `C1`: `CTRL_RX`, confirms the host is still sending KISS frames.
- `C2`: `nFAULT`, active-low open-drain DRV8320 fault output, externally pulled
  up by R16 (10 kOhm) to 5 V.
- `C3`: `ENABLE`, P3.5, DRV8320 gate-driver enable.
- `C4`: selected phase node, often A phase.

## Correct interpretation

An nFAULT low pulse coincident only with ENABLE transitions can be normal
DRV8320 wake/sleep behavior. TI DRV832x datasheet SLVSDJ3D specifies up to
about 1 ms wake timing and describes nFAULT activity while internal regulators
enable/disable. Do not classify that pulse as a persistent OCP/GDF fault by
itself.

The decisive test is:

1. `gate on` with PWM off;
2. wait at least 2 ms;
3. read status and confirm `nf=0 gate=1 pwm=0`;
4. apply one fixed PWM or one static commutation step;
5. observe whether nFAULT falls while ENABLE remains high.

If gate-only recovers but a specific step causes nFAULT, the fault is in the
power combination, not UART or ENABLE wake. For this board:

| Step | AM32 combination | Floating phase |
|---:|---|---|
| 1 | A-B | C |
| 2 | C-B | A |
| 3 | C-A | B |
| 4 | B-A | C |
| 5 | B-C | A |
| 6 | A-C | B |

`step 3` specifically uses C-phase PWM, A-phase low-side, B floating. Inspect
the A-low/C-high gate paths, MOSFETs, phase wiring, dead time, and DRV8320
GDF/OCP/CPUV conditions.

## Capture discipline

- Keep C2/C3/C4 configured before triggering; add C1 if input continuity is
  needed.
- Do not query or auto-configure the oscilloscope while a stopped frame must be
  preserved. On the SDS824X HD workflow, `get_acquisition_status_tcp()` and
  waveform reads using WFSU can replace the stopped frame.
- Prefer one configured stopped-frame capture of all channels. If raw DAT2 is
  unavailable for a channel, preserve the screen capture and treat that channel
  as visual evidence only.
- Use the immediate no-WFSU read only when the stopped frame is known to remain
  intact.

### SDS824X HD trigger-level ordering

The SDS824X HD trigger configuration has an ordering trap verified on the
AI8051U bench setup. `C1:TRLV 2.5` is accepted and reads back as `2.50E+00`,
but a later `TRMD SINGLE`, `TRMD STOP`, `TRMD NORM`, `TRMD AUTO`, or `ARM` can
reset the C1 trigger level to `0.00E+00`. Configure the acquisition mode first,
then write the trigger source/slope/level last:

```text
TDIV 2US
TRMD SINGLE          # or the required arm/run command
C1:TRSL POS
C1:TRLV 2.5
```

Always read back `trigger_select`, `trigger_slope_c1`, and
`trigger_level_c1` before starting the firmware stimulus. Do not proceed until
the level is nonzero and appropriate for the measured gate signal. The
adapter's `configure_acquisition_tcp()` may emit trigger-mode commands after
the level; verify the instrument state after every configuration call.

For a gate capture use a short timebase and a single, bounded stimulus. For
example, with C1=`HOC`, C2=`LOA`, C3=`nFAULT`, and C4=`ENABLE`, arm on the C1
positive edge, run `gate on` followed by one `step`, inspect the stopped frame,
then send `alloff`. Do not use a full six-step script when the goal is a single
gate edge; its cleanup can leave the downloaded frame showing the final
all-off state instead of the triggering edge.

## Production versus power-bringup

`power-bringup` disables the AM32 20 kHz background control path and exposes
manual addressed commands. `production` runs AM32 KISS input, arming, startup
commutation, BEMF polling/closed-loop switching, and signal timeout reset.
Therefore a power-bringup `step` passing does not prove production startup is
correct; it only proves that the selected static power combination can be held
without immediate nFAULT.

Always use `@1 alloff` after a fault. Keep propellers removed, current-limit
the supply, and avoid long fixed-PWM or static-step heating tests.

## Open-loop drag as the power-stage discriminator

`spin test 100` is 500 us/step at 5% duty (about 33 electrical revolutions in
100 ms). It is invisible on a scope and has far too little torque for a 5"
outrunner, so "vibration, no rotation" from it is not evidence about the power
stage at all. Use `drag` instead:

```text
@1 gate on
@1 drag 5 20 60        # duty 5 %, 20 ms/step, 60 steps (<= 3 s), fixed width
@1 alloff
```

`drag <d> <ss> <nn>` is 12 characters exactly (`d` = 1..9 % duty, `ss` = 01..50
ms/step, `nn` = 01..60 steps) because the console is self-delimiting with no
CR/LF terminator, so a variable-length tail cannot be told from a longer one.
It holds each of the six commutation steps for `ss` ms and counts comparator
transitions (`z=`). It never consults BEMF to advance a step, so it is a forced
drag, not the AM32 start path.

Read the result as:

- `lo=0`: the step enabled only a high side. With no low-side return phase there
  is no current path and no torque, so the rotor cannot move whatever BEMF does.
  This was the actual "beeps but will not spin" root cause (2026-10-13), **not**
  a BEMF fault -- see "Low-side return phase" below.
- `lo>=1`, `z>0` and the rotor turns: the six power combinations, phase order
  and gate path are good. The remaining fault is upstream of the power stage
  (BEMF chain, zero-cross timing, or startup state machine).
- `lo>=1`, `z=0` while the rotor turns: the float-phase BEMF chain
  (divider -> `CMP+` -> virtual neutral -> `CMPRES`) never crosses. Confirm with
  `bemf <sss> <p>` (10 characters; 001..500 ms, phase 0..2) on each phase while
  turning the rotor by hand or while it coasts after a drag.
- nFAULT falling during the drag: a power-combination fault. Fall back to the
  static `step` table above.

`tools/test-open-loop-drag.py` runs the whole sequence, checks `nf=0` on every
reply, and always ends with `alloff`. It is a UART/diagnostic driver, not a
substitute for probes on ENABLE, nFAULT and the phase nodes.

## Low-side return phase (`lo=`)

A six-step drive conducts through **two** phases at a time: one high side
chopping and the opposite low side held on (upstream
`docs/ref/AM32/Mcu/g431/Src/phaseouts.c` `comStep`:
`case 1: phaseAPWM(); phaseBLOW(); phaseCFLOAT();`). On this MCU the low-side
output enable is `CCnNE` (`CCER1.b2` = CC1NE, `CCER1.b6` = CC2NE,
`CCER2.b2` = CC3NE; manual §27.9.17, same positions the vendor `zf_pwm.c`
derives). `CCnNP` is only polarity and enables nothing, so a phase whose low
side is not enabled floats.

`pwm test 5`, `step N` and `drag` report `lo=` = how many low-side return phases
the step's `CCER` actually enabled (register read-back):

| `lo=` | meaning |
| --- | --- |
| 0 | no return phase -- one phase driven only, zero torque |
| 1 | correct: one high side chopping + one low side static |
| 2 | correct complementary mode (the chopping phase's low side also conducts) |

Until 2026-10-13 the six ported phase functions wrote `CCnNP` where `CCnNE` was
needed (`phaseAB` = `CCER1 0x81` = CC1E + CC2NP), so every step answered `lo=0`:
the rotor only vibrated, and the startup tune stayed audible because one chopped
phase still pushes edge current through the two floating phases (the motor is a
loudspeaker). **An audible startup tune is a signature of single-phase drive,
not evidence that the power stage is healthy.** Confirm a gate claim with `lo=`
before spending scope time on BEMF. The zero-probe-move scope check is
`@1 step 3` (C high + A low + B float): the existing `C2 = LOA` channel must go
**static high** where it used to stay low; `HOC` must chop at the same time.

Keep the two node types apart -- a phase output exists twice:

```text
P0.0 AIN_H_1 U1.40 -> U2.25   MCU side (5 V logic)   HO_A_1 Q1.4  U2.5   gate side
P0.1 AIN_L_1 U1.39 -> U2.26                          LO_A_1 Q4.4  U2.7
P0.2 BIN_H_1 U1.38 -> U2.27                          HO_B_1 Q2.4  U2.12
P0.3 BIN_L_1 U1.37 -> U2.28                          LO_B_1 Q5.4  U2.10
P0.4 CIN_H_1 U1.36 -> U2.29                          HO_C_1 Q3.4  U2.13
P0.5 CIN_L_1 U1.35 -> U2.30                          LO_C_1 Q6.4  U2.15
```

`lo=` is static and says nothing about phase order or direction; `drag` remains
the phase-order test.

## Oscilloscope operating record

The bench scope is a Siglent SDS824X HD at `192.168.10.2:5025`. Use the raw
TCP connection with `CHDR OFF`. The stable serial console device for the latest
captures is `/dev/ttyACM1`; `/dev/ttyACM0` has repeatedly disconnected during
stimulus and must not be assumed to be the active control port.

For gate and wake captures, the current channel map is:

```text
C1 = HOC
C2 = LOA
C3 = nFAULT
C4 = ENABLE
```

### Probe points (node 1: U1 = AI8051U, U2 = DRV8320HRTVR)

The netlist (`docs/Netlist_五寸六旋翼_双路BLDC电调_2026-09-14.tel`) gives both
ends of every signal. Each phase output exists **twice** -- the MCU-side logic
input to the driver and the driver's gate output -- and they are not the same
node:

```text
signal             MCU side (5 V logic)                 gate side (DRV -> FET)
A high  (HOA)      P0.0 = U1.40 = AIN_H_1 = U2.25       HO_A_1 = Q1.4 = U2.5
A low   (LOA)      P0.1 = U1.39 = AIN_L_1 = U2.26       LO_A_1 = Q4.4 = U2.7
B high  (HOB)      P0.2 = U1.38 = BIN_H_1 = U2.27       HO_B_1 = Q2.4 = U2.12
B low   (LOB)      P0.3 = U1.37 = BIN_L_1 = U2.28       LO_B_1 = Q5.4 = U2.10
C high  (HOC)      P0.4 = U1.36 = CIN_H_1 = U2.29       HO_C_1 = Q3.4 = U2.13
C low   (LOC)      P0.5 = U1.35 = CIN_L_1 = U2.30       LO_C_1 = Q6.4 = U2.15

nFAULT             U1.10 (R16 10k to 5 V) = U2.17 (active low)
ENABLE             U1.12 (R17 10k to GND) = U2.22
comparator out     P4.1 = U1.31 = CMP_O_1 = LED1.1  (high = LED lit)
BEMF dividers      A_BMEF_1 = U1.32, B_BMEF_1 = U1.25, C_BMEF_1 = U1.24
virtual neutral    V_NEUTRAL_1 = U1.30
```

Rules:

- **Clip every probe ground to board `GND`** (low-side shunt / FET source pad).
  Never clip the ground lead to a phase node (`SHA_1` = U2.6/Q1.4, `SHB_1`,
  `SHC_1`) or a high-side gate: the scope ground is common to all four channels
  and that shorts the phase through the probe.
- The gate side swings to the gate-drive rail and the high-side gates are
  referenced to `SHx` (up to VM + VCP). Keep 10x probes and size the vertical
  scale for that; only the low-side gates, the MCU-side pins, `nFAULT` and
  `ENABLE` are 0..5 V.
- If the board is not isolated from mains earth, feed the ESC from a
  current-limited bench supply and connect the scope ground *first*, before the
  supply ground, so the probe shield never becomes the return path.
- Which side the historical `HOC`/`LOA` captures probed is not recorded beyond
  the labels; keep whichever side was used so the before/after comparison lines
  up. For the low-side-enable fix either side works, because the gate output
  follows its logic input -- `LOA` going static high on `step 3` is the point.

Use `2 us/div` and `500 MSa/s` for HOC/LOA edge captures. Use `200 ms/div` for
the full `test-power-bringup.py` sequence or for checking an intermittent
nFAULT pulse. A `200 ms/div` CSV is an envelope/decimated record and cannot
measure gate dead time.

The reliable bench sequence is:

1. Set the scope mode/timebase and trigger source/slope.
2. Write the trigger level last (`C1:TRLV 2.5` for a 5 V gate).
3. Enter `SINGLE/ARM` and confirm the instrument is waiting for a trigger.
4. Use `/dev/ttyACM1` to send `@1 gate on`, wait for `gate=1 nf=0`, then send
   one requested static step.
5. Read all four stopped waveforms before sending `@1 alloff`.
6. Send `@1 alloff` and require the acknowledgement before ending the test.

Do not use the full smoke script when the goal is one gate edge: its cleanup
can leave the final all-off state in the downloaded frame. The full script is
appropriate for the 200 ms/div wake/fault regression capture and must be run
on `/dev/ttyACM1` when that device is the stable console port.

## Current project status (2026-10-12)

- Service UART physical check passed: `@1 ping` returned `PONG node=1 fw=2.21`.
- Production startup tone is audible; production continuous rotation remains
  unverified.
- Power-bringup `gate on` passes after the normal nFAULT wake pulse.
- Short and 200 ms/div captures on `/dev/ttyACM1` now show static step 2 and
  step 3 producing HOC while LOA remains low, ENABLE remains high, and nFAULT
  remains high throughout the held step. The latest one-second step-3 repeat
  did not reproduce the historical repeated nFAULT lows.
- The latest full-script 200 ms/div capture showed ENABLE rising, a single
  approximately 382 us nFAULT-low wake pulse, nFAULT recovery, then HOC about
  284 us later. This is consistent with DRV8320 wake behavior, not a sustained
  step fault.
- A historical 2026-10-11 capture did show repeated step-3 nFAULT lows while
  ENABLE remained high. Keep it as an intermittent/historical observation; it
  is not reproduced by the latest `/dev/ttyACM1` captures.
- `spin test 100` causes vibration but not continuous rotation; do not use it
  as evidence that the AM32 startup chain is healthy. It is superseded by
  `drag`.
- 2026-10-13: power-bringup gained `drag <d> <ss> <nn>` and `bemf <sss> <p>`
  plus `tools/test-open-loop-drag.py`. Both are built and pass the static
  gates; neither has been run on hardware yet. The first run should be
  `@1 drag 5 20 60` with probes on ENABLE/nFAULT/HOC.
- 2026-10-13 (later): the audit found `spin test 100` / "audible tone, no
  rotation" was caused by the six commutation steps never enabling a low-side
  return phase (`lo=0`); `phaseouts.c` was corrected to set `CCnNE`, and
  `pwm test 5` / `step N` / `drag` now report `lo=`. Not yet verified on
  hardware. Check `@1 pwm test 5` -> `lo=1` and `LOA` static high through
  `@1 step 3` (no probe move: `C2 = LOA` is already connected) first, then `@1 drag 5 20 60`.
- The remaining failure is "audible startup tone but no verified continuous
  rotation". The 2026-10-13 low-side fix removes the most likely cause (no
  torque at all). If torque is confirmed and rotation still fails, the next
  discriminator is the production BEMF/automatic-start chain: ENABLE, first
  commutation, comparator output/zero-cross events, and continued commutation
  observed together. Power-bringup static steps do not validate that closed-loop
  path; `drag`/`bemf` first clear whether the BEMF chain can reach the
  comparator at all.
