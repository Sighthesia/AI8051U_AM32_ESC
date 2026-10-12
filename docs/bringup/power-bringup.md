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
