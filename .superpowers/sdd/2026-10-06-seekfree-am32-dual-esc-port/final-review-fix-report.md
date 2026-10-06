# Final Review Fix Report

Date: 2026-10-07

## Scope

This focused fix addresses the two blocking findings from the final branch
review. It does not change the production profile selector, add Task 6
features, modify `docs/ref/**`, or alter the preserved user deletion and SDD
progress state.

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
