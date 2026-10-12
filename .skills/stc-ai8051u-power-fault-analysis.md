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

## Current project status (2026-10-11)

- Service UART physical check passed: `@1 ping` returned `PONG node=1 fw=2.21`.
- Production startup tone is audible; production continuous rotation remains
  unverified.
- Power-bringup `gate on` passes after the normal nFAULT wake pulse.
- Fixed PWM and static steps 1, 2, 4, 5, 6 pass without nFAULT.
- Static step 3 switches phase A and produces repeated nFAULT lows while
  ENABLE remains high. Treat this as an A-low/C-high (`phaseCA`) power-path
  fault candidate until gate-pin and supply measurements prove otherwise.
- `spin test 100` causes vibration but not continuous rotation; do not use it
  as evidence that the AM32 startup chain is healthy.
- Latest four-channel configured capture used C1=`CTRL_RX`, C2=`nFAULT`,
  C3=`ENABLE`, C4=`PHASE_A`; on SDS824X HD preserve the stopped frame and do
  not query acquisition status before waveform download.
