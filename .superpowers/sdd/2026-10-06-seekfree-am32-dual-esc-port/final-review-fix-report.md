# Final Review Fix Report

Date: 2026-10-07

## Scope

This report records two focused final-review fixes. The first addresses the
initial comparator enable and runtime power-stage link findings. The follow-up
fix below closes an edge-rearm gap discovered in the CMP filtered early-return
path and makes power-stage enable failure explicit. Neither changes the
production profile selector, adds Task 6 features, modifies `docs/ref/**`, or
alters the preserved user deletion and SDD progress state.

## Fixes

1. Comparator vector 21 now uses the AI8051U comparator peripheral edge
   enables in `CMPCR1`: `PIE` for the currently expected rising edge and
   `NIE` for the falling edge. Masking clears both. The P4.1 GPIO-port
   interrupt remains disabled. `CMP_IRQHandler` masks comparator edges,
   clears the latched `CMPIF`, and then enters `interruptRoutine()`; the
   existing `PCMP/PCMPH` priority-3 configuration is unchanged.
2. Runtime power-stage release is now connected to AM32 motor start. The
   start path checks the live active-low nFAULT and the persistent fault
   latch before requesting `escSetPowerStageEnable(1)`. `allOff()` revokes
   the runtime enable and all existing stop, fault, low-voltage, and signal
   timeout paths converge on `allOff()`. Profile `ESC_POWER_STAGE_ENABLE`
   remains zero, so startup never auto-enables the bridge.
3. The source build-contract gate now checks CMP `PIE/NIE` control, rejects
   P4.1 GPIO interrupt enable writes, requires the P4.1 GPIO interrupt to be
   disabled, and checks the start/stop runtime power-stage calls.

## Verification

Passed:

- `python3 tools/verify-esc-build-contract.py --source-only`
- `python3 tools/verify-esc-build-contract.py --selftest`
- `python3 tools/verify-app-project.py`
- `python3 tools/verify-isr-vectors.py`
- `python3 tools/verify-isr-shared-state.py --selftest`
- `python3 tools/verify-isr-shared-state.py`
- `python3 tools/verify-esc-protocol.py`
- `python3 tools/verify-am32-function-matrix.py`
- `python3 tools/verify-image-profile.py`
- `tools/build-app.sh` for `AM32` and `AM32_B`
- build-log contract for both targets: `compile_warnings=0`, `L16=30`, `L30=5`
- both production HEX/MAP image gates
- `python3 -m py_compile tools/*.py`
- `git diff --check`

Build result: both targets link with `0 Error(s)` and 35 linker warnings,
all classified as expected L16/L30 warnings. Production remains selected and
both production images keep all profile-owned diagnostic and automatic
power-stage switches disabled.

## Remaining Boundary

No physical validation was performed. Crystal startup, comparator edge
polarity/timing, PWM COM behavior, nFAULT electrical lockout, UART behavior,
20 kHz budget, and motor operation remain hardware-validation items.

## Follow-up: CMP Re-arm and Failed Enable Safety

The CMP peripheral edge mapping follows the AM32 convention and the board's
non-inverted comparator output: `rising=1` arms only the falling CMP edge
(`NIE=1`, `PIE=0`), while `rising=0` arms only the rising edge (`PIE=1`,
`NIE=0`). `changeCompInput()` masks both edges and clears `CMPIF` before
switching the floating phase. The ISR masks/clears before filtering. A
filtered early return re-arms the same expected edge; a confirmed crossing
keeps CMP masked while TMR0 is scheduled, with the next commutation selecting
and arming the following phase/direction. GPIO `P4INTE` remains disabled.

`driverEnable()` and `escSetPowerStageEnable()` now report success. Runtime
state becomes enabled only after the guarded pin assertion succeeds and a
post-assertion fault/latch check remains clear. `startMotor()` checks that
result and the runtime state before setting `running`; failure leaves it
stopped, clears PWM compares, and calls `allOff()`. `allOff()` also disables
the commutation timer interrupt before clearing PWM and the runtime gate.

Additional source-contract selftest mutations reject a missing filtered-edge
re-arm, reversed CMP edge mapping, premature runtime-state commit, an omitted
start failure shutdown, and removed fault-latch protection.

Follow-up verification:

- `tools/verify-esc-build-contract.py --source-only` and `--selftest`
- `tools/verify-app-project.py`, `verify-isr-vectors.py`,
  `verify-isr-shared-state.py --selftest` and baseline, protocol,
  AM32 function matrix, and image profile checks
- Dual-target `tools/build-app.sh`: both targets `0 Error(s)`, each with 35
  linker warnings
- Build-log gate for both targets: `compile_warnings=0`, `L16=30`, `L30=5`
- Both production HEX/MAP gates and `test-verify-esc-image.py`: passed
- `test-build-profile.py`, board-init-order gate/selftest, Python syntax, and
  `git diff --check`: passed

## Final Review Fix Run

Commit under review before this focused fix: `78ba964`.

Implemented the requested blocking fixes without changing `docs/ref/**`, the
production `ESC_POWER_STAGE_ENABLE` value, the preserved user deletion, or the
SDD progress edits:

- CMP vector 21 uses `CMPCR1.PIE/NIE`; `rising=1` arms only the falling edge
  (`NIE`), `rising=0` arms only the rising edge (`PIE`). `changeCompInput()`
  masks and clears before changing phase, and filtered `interruptRoutine()`
  returns re-arm the same expected edge. `CMP_IRQHandler` still masks, clears
  `CMPIF`, then calls the AM32 routine. P4.1 GPIO interrupt and `PCMP/PCMPH`
  priority are unchanged.
- Runtime power-stage enable is fail-closed. `driverEnable()` and
  `escSetPowerStageEnable()` report success; the runtime state is committed
  only after assertion and fault checks succeed. `startMotor()` leaves
  `running=0`, clears PWM, and returns on failure. `allOff()` disables TMR0,
  clears PWM, and revokes the runtime enable. The startup setter remains behind
  `escPowerStageEnabled() && !driverFaultPresent()`, while production remains
  `ESC_POWER_STAGE_ENABLE=0`.
- `verify-esc-build-contract.py` now covers CMP ISR ordering, filtered-edge
  re-arm, edge polarity, fault latch, failed enable rollback, start failure
  shutdown, `allOff()` shutdown, and the sole `driverEnable()` call relation.
  Its selftest rejects five targeted mutations.
- `verify-board-init-order.py` was updated from the obsolete direct
  `driverEnable()` startup call to the guarded
  `escSetPowerStageEnable(1)` request. Its selftest rejects 33 mutations,
  including removing or weakening either startup gate term.

### Commands and Results

Passed:

```text
python3 tools/verify-esc-build-contract.py --source-only
python3 tools/verify-esc-build-contract.py --selftest
python3 tools/verify-board-init-order.py
python3 tools/verify-board-init-order.py --selftest
python3 tools/verify-app-project.py
python3 tools/verify-isr-vectors.py
python3 tools/verify-isr-shared-state.py --selftest
python3 tools/verify-isr-shared-state.py
python3 tools/verify-esc-protocol.py
python3 tools/verify-am32-function-matrix.py
python3 tools/verify-image-profile.py
python3 tools/verify-esc-image.py --target AM32 --expect-profile production app/Objects/AM32_AI8051U.hex app/Listings/AM32_AI8051U.map
python3 tools/verify-esc-image.py --target AM32_B --expect-profile production app/Objects/AM32_AI8051U_b.hex app/Listings/AM32_AI8051U_b.map
python3 tools/test-verify-esc-image.py
python3 tools/test-build-profile.py
python3 -m py_compile tools/*.py
git diff --check
```

Dual-target builds passed:

```text
AM32:   0 Error(s), 35 Warning(s), code=9038
AM32_B: 0 Error(s), 35 Warning(s), code=9038
AM32:   compile_warnings=0, L16=30, L30=5
AM32_B: compile_warnings=0, L16=30, L30=5
```

Both production HEX/MAP image gates passed. Both images contain the five
expected vectors at `FF000B`, `FF0023`, `FF002B`, `FF00A3`, and `FF00AB`, use
the production profile, and keep all 14 production switches off.

`python3 tools/test-motor-test-safety.py` was not applicable and failed because
the current checkout intentionally has no `app/Src/motor_test.c`; this is an
obsolete Task 6 test, not a regression in the requested production path.

No physical board validation was performed. Crystal startup, comparator
polarity/timing, PWM COM behavior, nFAULT electrical lockout, UART behavior,
20 kHz timing margin, and motor operation remain hardware-validation concerns.

## Runtime nFAULT Follow-up

The final branch review found that the existing nFAULT checks covered startup,
arming, and re-enable requests, but not a fault arriving while the motor was
already running with no new serial command. `tenKhzRoutine()` now checks live
nFAULT at the start of each 20 kHz control tick while `running` is set. On a
fault, `driverFaultPresent()` performs the existing latch, `allOff()`, and
`driverDisable()` sequence; the control path then clears `running`, `armed`,
input state, and PWM duty, locks out signal input, and returns before the normal
PWM update. No UART work is performed from the ISR path and comparator/TMR
priority ownership is unchanged.

The source contract now requires the complete runtime-fault branch, its early
position before the regular PWM write, and the return/cleanup behavior. Its
self-test rejects removal of the runtime check, removal of the early return,
and removal of the PWM shutdown.

Verification for this follow-up:

- `tools/verify-esc-build-contract.py --source-only` and `--selftest`
- dual-target `tools/build-app.sh`: both targets `0 Error(s)`, `35` linker warnings,
  compile-time C warnings `0` (`L16=30`, `L30=5`)
- both production HEX/MAP gates, protocol/profile/project/ISR gates,
  Python syntax compilation, and `git diff --check`
- physical validation remains outstanding and is not represented as complete

## Runtime nFAULT Lockout Follow-up

The previous runtime-fault fix still allowed `signalLockout()` to make the next
20 kHz tick enter the normal signal-timeout software-reset path. Because
ordinary RAM is cleared by startup, that reset could clear the driver fault
latch after nFAULT returned high. The final fix removes the invalid XDATA-marker
assumption: `START251.A51` clears the complete configured XDATA range, including
any absolute address in that range.

When a running nFAULT is detected, the control path now clears AM32 state,
calls `allOff()`, and enters `escDriverFaultHalt()`. That path disables global
interrupts and the watchdog, forces ENABLE low, and never returns. Therefore it
cannot reach `escSoftwareReset()`; recovery requires a manual power cycle. The
fault latch remains protected from `resume`, input publication, and start paths.

The source gate and selftest cover the latch check, non-returning halt,
interrupt/watchdog disable, ENABLE shutdown, and ordering before the signal
timeout reset path. No `docs/ref/**` or Task 6 feature was added.

Verification:

- Source contract and mutation selftest passed.
- Protocol, profile, project, ISR vector/shared-state, board-init-order, and
  AM32 function-matrix gates passed.
- Both targets built with `0 Error(s)`, compile-time C warnings `0`, and 35
  expected linker warnings (`L16=30`, `L30=5`); `code=9134` per target.
- Both production HEX/MAP gates passed; each image uses 14046 bytes and keeps
  the five expected vectors/profile pairing.
- Python syntax compilation and `git diff --check` passed.
- Physical nFAULT electrical lockout, timing, and motor behavior remain
  unverified hardware boundaries.
