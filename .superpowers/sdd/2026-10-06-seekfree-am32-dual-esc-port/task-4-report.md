# Task 4 Report: AM32 2.21 Control Core

## Status

Implemented the Task 4 AM32 core and compile-time defaults for both AI8051U
targets. The existing user deletion of `docs/bringup/ai8051u-am32-validation.md`
was preserved and is not part of this task commit.

## Implemented files

- Added AM32 compatibility/public headers under `app/Inc/`.
- Added `app/Src/main.c`, `functions.c`, `signal.c`, `sounds.c`, `eeprom.c`,
  `firmwareversion.c`, and `kiss_telemetry.c`.
- Registered all new C files in both target groups of `app/AM32_AI8051U.uvproj`.
- Connected Task 3 TMR0, TMR4, and comparator ISR entries to AM32 callbacks.
- Changed comparator ISR order to mask phase interrupts, clear the latched flag,
  then enter the AM32 callback path.
- Replaced Task 2's temporary fixed `phase_comp_pwm` with AM32's runtime
  `temp_comp_pwm` state.
- Added a live `driverFaultPresent()` check before every driver enable request.
- Added `docs/port/am32-function-matrix.md` and
  `tools/verify-am32-function-matrix.py`.

## AM32 function matrix

The complete per-function matrix is in
`docs/port/am32-function-matrix.md`. The copied/ported control symbols are:

| AM32 symbol | Destination | Adaptation |
|---|---|---|
| `doPidCalculations` | `app/Src/main.c` | Explicit C251 fixed-width arithmetic |
| `getSmoothedCurrent` | `app/Src/main.c` | AI8051U ADC current sample |
| `commutate` | `app/Src/main.c` | PWMA six-step and comparator HAL |
| `PeriodElapsedCallback` | `app/Src/main.c` | TMR0 macros |
| `interruptRoutine` | `app/Src/main.c` | Comparator level and TMR0 scheduling |
| `startMotor` | `app/Src/main.c` | Existing driver/nFAULT safety gate remains active |
| `setInput` | `app/Src/main.c` | `newinput` is reserved for Task 5 serial injection |
| `tenKhzRoutine` | `app/Src/main.c` | TMR4 20 kHz entry and 32-bit voltage/current scaling |
| `advanceincrement` | `app/Src/main.c` | Empty unsupported sine-output branch; six-step path remains |
| `zcfoundroutine` | `app/Src/main.c` | TMR1/TMR0 macros |
| `map`, `getAbsDif` | `app/Src/functions.c` | Width-safe C251 arithmetic |
| `get_crc8`, `update_crc8` | `app/Src/functions.c` | Algorithm retained |
| Startup/input tone functions | `app/Src/sounds.c` | PWMA HAL and watchdog servicing |
| `default_settings[192]` | `app/Src/eeprom.c` | Compile-time table; flash writes are no-ops |

Unsupported DShot, DroneCAN, CRSF, PWM/PPM capture, bootloader checks, and
runtime parameter writes were not added. `escSerialPoll()` remains the only
input integration seam for Task 5.

## Compile-time defaults

`app/Src/eeprom.c` contains the complete AM32 2.21 192-byte default table.
`loadEEpromSettings()` copies that table into runtime settings. The target does
not erase or program flash from `save_flash_nolib()` or
`saveEEpromSettings()`.

The production watchdog switch was enabled after the AM32 main-loop and delay
paths gained watchdog reload points. The power-stage default remains disabled;
the existing runtime gate also checks the live nFAULT input before enabling it.

## Verification

Commands run:

```text
python3 tools/verify-am32-function-matrix.py
OK: AM32 Task 4 function matrix symbols and excluded input paths

python3 tools/verify-app-project.py
OK: verify-app-project passed (both targets and project settings)

tools/build-app.sh
AM32:   Program Size data=24.0 edata+hdata=721 xdata=0 const=538 code=5606
        0 Error(s), 43 Warning(s)
AM32_B: Program Size data=24.0 edata+hdata=721 xdata=0 const=538 code=5606
        0 Error(s), 43 Warning(s)
```

The build produced both `AM32_AI8051U.hex` and `AM32_AI8051U_b.hex`. The 43
warnings are linker-level L16 unused-segment and L30 vector-slot warnings;
the final build log has no `warning C` compiler warnings after the dead
assignment was removed.

`git diff --check` also passed.

`python3 tools/verify-isr-shared-state.py` was run but remains a failing legacy
Task 3 baseline: its hard-coded table refers to deleted `debug_uart.c` and
`motor_test.c` views, expects old 16-bit `commutation_interval`, and expects
declarations in headers no longer used by this Task 4 boundary. This is
recorded as a checker maintenance concern rather than hidden as a passing test.
Likewise, `verify-esc-build-contract.py --source-only` still hard-codes the
old `app/Mcu/8051u/Src/eeprom.c` path and is not a valid Task 4 gate.

## Remaining risks and concerns

1. The control core has not been validated on hardware. TMR0/CMP timing,
   comparator polarity, startup timing, and 20 kHz worst-case occupancy still
   require oscilloscope and motor-bench validation.
2. `advanceincrement()` is intentionally empty because the Task 4 target does
   not yet carry an AM32 sine table/output path. The six-step production path
   is the implemented path; this must be revisited if sine-start is enabled.
3. Task 5 must inject validated 1000..2000 microsecond values into `newinput`
   and must preserve the existing timeout and safety semantics.
4. The legacy ISR/shared-state and build-contract checkers need a follow-up
   update to the Task 4 file boundary.
