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
  as evidence that the AM32 startup chain is healthy.
- The remaining failure is “audible startup tone but no verified continuous
  rotation”. The next discriminator is the production BEMF/automatic-start
  chain: ENABLE, first commutation, comparator output/zero-cross events, and
  continued commutation must be observed together. Power-bringup static steps
  do not validate that closed-loop path.
