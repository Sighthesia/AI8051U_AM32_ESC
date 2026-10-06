# Spec Contract: Runtime nFAULT Lockout Across Software Reset

- **Created**: 2026-10-07
- **Status**: Completed
- **Target Files/Modules**: `app/Mcu/8051u/Src/board_protection.c`, `app/Src/main.c`, `app/Src/signal.c`, `tools/verify-esc-build-contract.py`, `.specs/2026-10-06-seekfree-am32-dual-esc-port.md`, `.superpowers/sdd/2026-10-06-seekfree-am32-dual-esc-port/final-review-fix-report.md`

## 1. Core Objective
Keep a runtime nFAULT latched and the power stage disabled; the fault response must not enter a software reset that clears the latch.

## 2. Hard Constraints & Negative Rules
- [x] **C-01**: Do not rely on linker-managed or absolute XDATA surviving SWRST because START251 clears the complete XDATA range; use the permitted non-returning hardware-fault halt instead.
- [x] **C-02**: Fault latch cannot be cleared by input, stop/resume, arming, start, or automatic software reset; no automatic clear is added.
- [x] **C-03**: Do not modify `docs/ref/**`, revert user deletion/progress changes, or add Task 6 features.
- [x] **C-04**: Commit the completed work with an English conventional commit message.

## 3. Atomized Acceptance Criteria
- [x] **AC-01**: A live nFAULT fault halts without entering an automatic reset that clears the lockout.
- [x] **AC-02**: The non-returning halt disables interrupts/watchdog and holds ENABLE low until manual power-cycle; no automatic clearing path is added.
- [x] **AC-03**: `signalLockout`, timeout, `resume`, input publish, and `startMotor` cannot bypass the fault lockout.
- [x] **AC-04**: Source gate and mutation selftest cover the fault latch and prove the fault path cannot return to automatic reset.
- [x] **AC-05**: Update applicable warning/HEX baseline evidence and append the final review fix report, preserving the physical-validation boundary.
- [x] **AC-06**: Run full static gates, dual-target build with zero C warnings, both HEX/MAP gates, protocol/profile tests, and diff checks.

## 4. Edge Cases & Boundary Conditions
- A brief nFAULT low pulse during running must remain stopped after the pin returns high; this path does not issue SWRST.
- Signal-loss reset behavior without a driver fault must remain unchanged.

## 5. Execution & Verification Log
- [x] Read current design/spec and inspect viable SWRST-persistent state mechanism; ruled out XDATA because START251 clears the full XDATA space.
- [x] Implement non-returning fault lockout and checker/selftest.
- [x] Run required build and verification gates; update evidence and commit.
