# Spec Contract: AM32 Minimal Closed-Loop Core

- **Created**: 2026-10-16
- **Status**: In Progress
- **Target Files/Modules**: `app/Src/minimal_engine.c`, `app/Inc/minimal_engine.h`, `app/Mcu/8051u/Inc/commutate.h`, bring-up documentation

## 1. Core Objective

Replace the experimental single-edge closed-loop timing in the production minimal
engine with the essential AM32 sensorless control skeleton: comparator filtering,
filtered 60-degree interval estimation, half-period commutation scheduling,
blanking, and controlled desynchronization recovery, while retaining the existing
validated AI8051U six-step/HAL implementation and production isolation.

## 2. Hard Constraints & Negative Rules

- [x] **C-01**: Preserve the validated AM32 six-step phase sequence and AI8051U
  HAL ownership; do not introduce a second motor-control algorithm or modify
  `phaseouts.c` mappings.
- [x] **C-02**: Keep production free of UART/KISS, ADC/current loop, armed state
  machine, watchdog dependency, and console vectors.
- [x] **C-03**: Use only verified comparator registers and existing TMR0/TMR1/TMR4
  contracts; do not add undocumented CMP filter register fields.
- [x] **C-04**: Keep C251 C89 declaration ordering, explicit 16/32-bit arithmetic,
  and ISR-shared `volatile` qualifiers.
- [ ] **C-05**: Do not claim closed-loop success from static checks; the resulting
  image requires a fresh no-prop oscilloscope validation.

## 3. Atomized Acceptance Criteria

- [x] **AC-01**: A comparator edge is accepted only after blanking, expected
  polarity confirmation, and a bounded dynamic timing window.
- [x] **AC-02**: Closed-loop commutation delay is derived from a filtered 60-degree
  interval as `interval / 2 - advance`, not directly from the current edge time.
- [x] **AC-03**: Valid zero-cross intervals use AM32-style weighted smoothing and
  reject abrupt period changes.
- [x] **AC-04**: Handoff requires consecutive valid edges and seeds the closed-loop
  interval from the measured open-loop half-step without an immediate false
  high-frequency schedule.
- [x] **AC-05**: Missing or invalid closed-loop edges cause a bounded fallback to
  open-loop ramp or safe shutdown, never indefinite noisy PWM commutation.
- [x] **AC-06**: Startup duty and ramp remain within compile-time constants and
  use explicit bounded arithmetic.
- [x] **AC-07**: All six production targets build with zero C251 errors; image,
  profile, source-contract, and ISR-shared-state gates pass.
- [x] **AC-08**: Documentation records the algorithmic deviation from AM32 and
  the exact on-board validation still required.

## 4. Edge Cases & Boundary Conditions

- A comparator edge can arrive while CMP is masked or during the blanking window;
  it must be discarded without immediate re-arm.
- TMR1 is a 16-bit microsecond counter; all accepted intervals must remain within
  its representable range.
- The first valid handoff edge has only a commutation-to-zero-cross measurement;
  it must seed, not masquerade as, a full 60-degree interval.
- A motor that is mechanically stalled can still produce PWM-coupled CMP edges;
  edge presence alone must not prevent fallback.
- A fallback retry must not repeatedly re-enable the bridge without a bounded
  retry policy or leave the timer interrupt enabled after `allOff()`.

## 5. Execution & Verification Log

- [x] Initial code and AM32 reference audit
- [x] Implementation
- [x] Automated build and static gates
- [ ] Fresh hardware waveform validation
