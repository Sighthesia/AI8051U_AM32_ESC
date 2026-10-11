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
```

`gate on` checks live `nFAULT` first. `pwm test 5` applies a fixed 5% duty
through the existing `phaseAB()` path. `step 1..6` calls the existing AM32
six-step `comStep()` mapping. `spin test 100` performs a finite 100 ms,
5% duty, 500 us-per-step six-step sequence and always ends with `alloff`.
`cmp on/off` controls only comparator edge
interrupts. Every `alloff`, rejected command, or fault path disables PWM and
the gate.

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
