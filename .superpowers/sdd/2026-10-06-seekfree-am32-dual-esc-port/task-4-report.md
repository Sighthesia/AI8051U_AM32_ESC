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

## Task 4 Round 1 Review Fixes

The review findings were corrected in the follow-up commit. The ruling for
this round is to restore AM32 control decisions and state transitions while
retaining only the explicitly permitted AI8051U HAL, C251 width, and absent
hardware adaptations.

1. **AM32 control core restored.** `app/Src/main.c` now carries the AM32-shaped
   startup/unlock path, polling BEMF path, one-kHz current/stall PID gate,
   ramp limiting, zero-throttle brake/`temp_comp_pwm`, low-voltage handling,
   timeout shutdown/software reset, direction changes, bidirectional deadband,
   RC-car reverse/brake state, commutation interval/desync state, auto/manual
   advance, and polling-to-comparator transition. `setInput()` still consumes
   the 1000..2000 microsecond `newinput` seam; Task 5 remains responsible for
   producing it.

2. **Signal loss restored.** `tenKhzRoutine()` now retains the upper timeout
   threshold and calls `stopMotor()` plus `escSoftwareReset()` after the AM32
   timeout interval. `signal.c` provides `signalSetInput()`,
   `signalResetTimeout()`, and `signalTimeoutTick()` without adding a protocol
   parser.

3. **Defaults made explicit.** `default_settings[192]` now has exactly 192
   explicit byte initializers. Bytes 48..191 are explicitly zero-filled as the
   fixed tune/CAN/reserved region for this target. The matrix checker and build
   contract both count the initializers.

4. **ISR state contract repaired.** The shared-state checker now describes the
   actual Task 4 file boundary: 22 shared variables, current widths, and
   `common.h`/ADC extern views. Its selftest has 10 rejected mutations and
   passes. The main loop snapshots both 16-bit ADC values with interrupts
   briefly disabled before arithmetic. Comparator/TMR0/TMR4 paths do not call
   UART TX.

5. **Build-contract boundary repaired.** `verify-esc-build-contract.py` now
   points to `app/Src/eeprom.c`, checks the current seven-module HAL ownership,
   counts the explicit default table, and only checks profile switches actually
   defined by the still-unimplemented Task 6 profile header. Existing PWM,
   COM/UG, UART pin, production profile, project, and vector checks remain.

6. **Algorithm and width fixes.** `map()` is again the AM32 recursive midpoint
   algorithm. Width-sensitive PID and current-limit expressions use explicit
   32-bit operands, including the current limit target (`* 200L`).

7. **Sine/gimbal ruling.** The board has no AM32 sine table or gimbal output.
   `AM32_SINE_SUPPORT` is therefore a compile-time constant set to 0. The
   `advanceincrement()` body remains non-empty and writes safe zero compares in
   the disabled branch; the matrix and checker require the capability guard.

8. **Startup tune flow restored.** `main()` calls `playStartupTune()` after
   settings load. The tone functions preserve the call/return sequence and
   timing path through the valid PWMA HAL; they do not raise ENABLE or bypass
   live nFAULT gating.

9. **Matrix/checker strengthened.** The matrix now records AM32 source ranges,
   destination ranges, capability rulings, and explicit default-table layout.
   The checker validates required control symbols, required control fragments,
   the 192-byte table, the sine capability guard, and forbidden DShot/DroneCAN
   paths.

10. **Signal API restored.** `signal.c` is no longer an empty shell. It keeps
    input-set state, clamps the serial seam to 0/1000..2000 microseconds, and
    clears timeout only on an accepted input update. No Task 5 `@1` or 9-byte
    parser was added.

## Round 1 Verification

Commands and results:

```text
python3 tools/verify-am32-function-matrix.py
OK: AM32 Task 4 function matrix symbols and excluded input paths

python3 tools/verify-isr-shared-state.py --selftest
selftest ok: 10 mutations, all rejected

python3 tools/verify-isr-shared-state.py
OK: 22 shared ISR variables carry volatile in every declaration

python3 tools/verify-esc-build-contract.py --source-only
esc-build contract checks: PASS

python3 tools/verify-app-project.py
OK: verify-app-project 通过 (... / 源一致)

tools/build-app.sh
AM32:   0 Error(s), 40 Warning(s), code=6888
AM32_B: 0 Error(s), 40 Warning(s), code=6888

git diff --check
pass
```

The 40 build warnings are linker L16 unused-segment and L30 vector-slot
warnings. The final build has no C251 `warning C` compiler warnings. Generated
hex files are untracked build artifacts and remain outside the commit.

## Task 4 Round 2 Review Fixes

1. `tenKhzRoutine()` now calls `setInput()` on every TMR4 control tick, so a
   future Task 5 update of `newinput` reaches adjusted input, duty setpoint,
   current limiting, and PWM without a parser-side call. No parser was added.
2. `actual_current` now comes from the interrupt-safe four-sample
   `getSmoothedCurrent()` window, and the current PID consumes that feedback.
3. Armed input loss uses the AM32 half-second threshold; unarmed loss uses the
   two-second threshold. Both paths clear PWM, running/armed/input and
   zero-input state before STC software reset. Valid input clears timeout via
   `signalSetInput()`.
4. Startup/minimum duty, current PID gains, reverse threshold, polling
   changeover, advance level, low-cell cutoff, ramp values, and comp-PWM are
   initialized from default settings fields rather than fixed control values.
5. The ISR checker now covers 34 actual cross-context variables, including
   duty setpoints, ramp/PID counters, brake countdown, advance, temperature
   compensation, current, and current-limit adjustment. Its selftest rejects
   ten malformed mutations.
6. All eight production safety switches are explicitly defined as zero in the
   production header and remain hard-gated by the build contract.
7. The matrix checker now verifies the `EEpromFields_t` union layout, 192
   explicit initializers, and key AM32 default-byte indices.
8. The recursive AM32 midpoint `map()` and explicit 32-bit products remain in
   place. C251 compiler warnings are zero.
9. Outdated ISR, phase-output, and peripheral ownership comments were cleaned;
   Task 5 parser and Task 6 profiles remain unimplemented by design.

## Round 2 Verification

```text
python3 tools/verify-am32-function-matrix.py
OK: AM32 Task 4 function matrix symbols and excluded input paths
python3 tools/verify-isr-shared-state.py --selftest
selftest ok: 10 mutations, all rejected
python3 tools/verify-isr-shared-state.py
OK: 34 shared ISR variables carry volatile in every declaration
python3 tools/verify-esc-build-contract.py --source-only
esc-build contract checks: PASS; production profile -> 8 switches all 0
python3 tools/verify-app-project.py
OK: verify-app-project 通过（2 targets / ... / 源一致）
tools/build-app.sh
AM32: 0 Error(s), 37 Warning(s), code=7256
AM32_B: 0 Error(s), 37 Warning(s), code=7256
git diff --check
pass
```

The 37 remaining warnings are linker L16/L30 warnings only; the build log has
no C251 `warning C` entries. Generated hex files remain untracked artifacts.

## Task 4 Round 3 Review Fixes

1. **Persistent signal-loss lockout.** `signalTimeoutTick()` no longer clears
   the timeout before a valid input. At either AM32 timeout threshold, the
   control path shuts down outputs and calls `signalLockout()` before software
   reset. `signal_seen` remains false until the next accepted
   `signalSetInput()` call, so there is no timeout period restart without new
   input. The zero-throttle arming countdown also requires `inputSet`, keeping
   a reset/boot with no accepted frame disarmed.
2. **Low-voltage cell-count retry and threshold ordering.** Cell count is
   recalculated while it remains zero whenever a non-zero battery reading is
   available. The low-cell runtime threshold is computed directly from the
   compile-time default field plus the AM32 250 mV base; the former late
   mutation of the EEPROM field was removed. Once known, the count is retained
   and its low-voltage comparison runs on every control tick.
3. **Atomic input seam and EA preservation.** `signalSetInput()` is the sole
   runtime writer of `newinput`; it clamps into a local then publishes input,
   `inputSet`, `signal_seen`, and timeout under the same short critical section.
   `setInput()` reads a consistent snapshot with `signalGetInput()`. The
   `ESC_IRQ_SAVE/RESTORE` helper preserves the incoming EA bit and is used for
   input, ADC/current snapshots, and the existing short commutation critical
   sections. No Task 5 parser was added.
4. **Advance, ramp and stall defaults.** Auto advance now maps duty to the
   AM32 13..23 level whenever enabled. Ramp rates are initialized from
   `max_ramp` using AM32 startup/low/high defaults and converted configuration;
   the ramp loop selects these values instead of replacing them with fixed
   10/16. Stall target uses `TARGET_STALL_PROTECTION_INTERVAL` (6500, matching
   AM32's generic default).
5. **EEPROM layout gate.** `verify-am32-function-matrix.py` parses the nested
   EEPROM member declarations, derives member offsets and total byte sizes, and
   checks the complete 192-byte union plus nested struct sizes and key offsets.
   Default byte checks remain separate and use zero-based table indexes.
6. **Scope preserved.** No `docs/ref/**` files changed. Task 5 parser and Task 6
   profiles remain unimplemented. The pre-existing deletion of
   `docs/bringup/ai8051u-am32-validation.md` remains untouched.

## Round 3 Verification

```text
python3 tools/verify-am32-function-matrix.py
OK: AM32 Task 4 function matrix symbols and excluded input paths

python3 tools/verify-isr-shared-state.py --selftest
selftest ok: 10 mutations, all rejected

python3 tools/verify-isr-shared-state.py
OK: 34 shared ISR variables carry volatile in every declaration

python3 tools/verify-esc-build-contract.py --source-only
esc-build contract checks: PASS; production profile -> 8 switches all 0

python3 tools/verify-app-project.py
OK: 2 targets / MemoryModel=3 / Optim=7 / INTVECTOR(0x0000) /
   CLOCK(40000000) / include heads / OutputNames / source consistency

tools/build-app.sh
AM32:   0 Error(s), 37 linker warnings, code=7501, C warning C count=0
AM32_B: 0 Error(s), 37 linker warnings, code=7501, C warning C count=0

git diff --check
pass
```

Both target builds generated their expected 23276-byte hex files. The 37
warnings per target are linker warnings; no C251 `warning C` diagnostics were
present in either target build log.

## Task 4 Round 4 Review Fixes

1. **Voltage-sample validity and retry.** `ADC_raw_volts` now starts at
   `0xFFFF`, which cannot be a completed 12-bit ADC result. `tenKhzRoutine()`
   ignores the voltage until a sample in `0..4095` has been published, then
   retries cell-count calculation on every control tick, including while not
   running. The low-cell runtime threshold is initialized from the loaded
   default setting plus AM32's 250 mV base before interrupts start.
2. **Fail-closed extreme undervoltage.** The board has no separate conversion
   ready flag, so the sentinel distinguishes “not sampled” from a real ADC
   sample, but a real bus below 2500 mV cannot reliably yield an AM32 cell
   count. With low-voltage cutoff enabled, this port treats that range as a
   critically low bus and stops a running motor. It does not reinterpret a
   nonzero sub-370mV reading as an initialized pack that can evade protection.
3. **No post-stop PWM write.** Both critically-low-bus and per-cell threshold
   shutdown paths call `stopMotor()`, force all PWM duty to zero, and return
   from the TMR4 control tick. Therefore the regular PWM update later in the
   tick is unreachable on either low-voltage stop path. The function-matrix
   checker asserts this ordering and the ADC sentinel/12-bit guard.
4. **Preserved contracts.** Signal timeout lockout, atomic `newinput` publish
   and EA restoration, smoothed current feedback, auto advance/ramp/stall
   configuration, 192-byte EEPROM layout, 34-variable shared-state contract,
   and all eight production-off switches remain checked. The ISR selftest
   mutation for the ADC voltage definition was updated to the new sentinel;
   all ten mutations are still rejected. No Task 5 parser or Task 6 profile
   implementation was added; `docs/ref/**` was not changed, and the user's
   deletion of `docs/bringup/ai8051u-am32-validation.md` remains untouched.

## Round 4 Verification

Commands run and results:

```text
python3 tools/verify-am32-function-matrix.py
OK: AM32 Task 4 function matrix symbols and excluded input paths

python3 tools/verify-isr-shared-state.py --selftest
selftest ok: 10 mutations, all rejected

python3 tools/verify-isr-shared-state.py
OK: 34 shared ISR variables carry volatile in every declaration

python3 tools/verify-esc-build-contract.py --source-only
source contract: 12 hardware fragments, 4 uniform writes, 1 forbidden-write checks, 8 production switches off, telemetry_on_interval[index 31] = 0
esc-build contract checks: PASS

python3 tools/verify-app-project.py
OK: verify-app-project 通过（2 targets / MemoryModel=3 / Optim=7 / INTVECTOR(0x0000) / CLOCK(40000000) / include heads / OutputNames / 源一致）

tools/build-app.sh AM32
Program Size: data=24.0 edata+hdata=815 xdata=0 const=744 code=7521
".\\Objects\\AM32_AI8051U" - 0 Error(s), 37 Warning(s).
OK node 1 (A route), app/Objects/AM32_AI8051U.hex (23329 bytes)

tools/build-app.sh AM32_B
Program Size: data=24.0 edata+hdata=815 xdata=0 const=744 code=7521
".\\Objects\\AM32_AI8051U_b" - 0 Error(s), 37 Warning(s).
OK node 2 (B route), app/Objects/AM32_AI8051U_b.hex (23329 bytes)

git diff --check
pass
```

Full build logs (complete compiler/linker output, 147 lines each):

- `.superpowers/sdd/2026-10-06-seekfree-am32-dual-esc-port/task-4-round4-AM32.log`
- `.superpowers/sdd/2026-10-06-seekfree-am32-dual-esc-port/task-4-round4-AM32_B.log`

Both logs contain 33 L16 and 5 L30 linker warnings, zero C251 `warning C`
diagnostics, and `0 Error(s)`. They are retained as standalone files rather
than duplicated into this report.
