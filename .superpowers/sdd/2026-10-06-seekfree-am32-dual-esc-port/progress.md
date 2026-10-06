# SDD ledger — plan: docs/superpowers/plans/2026-10-06-seekfree-am32-dual-esc-port.md

## Preflight Scan

| Task | Shared file/interface | Finding | Ruling |
| --- | --- | --- | --- |
| 1 -> 2 | `app/Mcu/8051u/Src/mcu.c`, `board_init.c`, `main.c` | Skeleton needs temporary no-op safety symbols and a linkable initializer; Task 2 must replace them without duplicate definitions. | Task 1 owns temporary stubs only; Task 2 removes each replaced stub before enabling real HAL ownership. |
| 1 -> 3 | `app/AM32_AI8051U.uvproj`, `mcu.h`, source groups | Task 3 adds ADC/UART/ISR sources to the same two targets created by Task 1. | Target XML is edited serially; every new C file is registered in both targets before its stage build. |
| 1 -> 4 | `app/Src/main.c`, `targets.h`, `esc_serial.c` | Task 4 replaces the empty main and consumes the serial stub; Task 5 later replaces the same serial stub. | Preserve public file paths and interfaces; replace bodies in place, without retaining duplicate `main` or serial definitions. |
| 2 -> 3 | `peripherals.h`, timers, UART, ADC, `board_init.c` | Task 3 depends on Task 2 timer/GPIO ownership and extends the initializer. | Task 2 establishes HAL ownership and startup order; Task 3 only adds ADC/UART/ISR code and does not move the order. |
| 2 -> 4 | `phaseouts.h`, `commutate.h`, `peripherals.h` | Task 4 consumes the AM32-compatible HAL names from Task 2. | HAL headers retain upstream-shaped names and signatures; algorithm changes are prohibited. |
| 3 -> 4 | `stc8051u_it.c`, shared ADC/UART state | Task 3 must build before AM32 callback definitions exist. | Task 3 ISR stage clears flags and performs HAL byte/sample work only; Task 4 adds AM32 callback calls and shared-state declarations. |
| 4 -> 5 | `main.c`, `signal.c`, `common.h`, `esc_serial.h` | Task 5 injects serial input into AM32 globals and main polling. | Task 4 leaves the documented serial injection seam; Task 5 is the only producer of serial `newinput` and `signaltimeout` updates. |
| 5 -> 6 | `esc_serial.c`, `esc_image_profile.h`, build scripts | Task 6 compiles targeted replies out of production and keeps them in service. | Protocol parser remains present in both profiles; only response/diagnostic write paths are profile-gated. |
| 6 -> 7 | profile selector, build artifacts, image gate | Task 7 validates the production selector and both target images after profile builds. | Profile helper always restores and rebuilds production before final gates. |

| Task | Own-text consistency | Result |
| --- | --- | --- |
| 1 | Creates the project and minimal link stubs, then runs XML/build checks. | Consistent after adding the serial stub and temporary safety stub. |
| 2 | Splits board ownership and checks init order. | Requires the existing order checker to be updated from retired `debugUartInit` semantics to `escSerialInit` plus guarded watchdog. |
| 3 | Adds five ISR vectors and hardware paths before AM32 core. | Consistent only when callbacks are deferred to Task 4; adopted above. |
| 4 | Replaces main and adds compile-time parameters, then runs core/static checks. | Consistent; it owns the first full ISR shared-state baseline. |
| 5 | Replaces serial stub with parser and host tests. | Consistent; protocol tests are host-side and do not require C251. |
| 6 | Adds profile gating and transactional build helper. | Consistent with production-silent requirement and existing profile checker. |
| 7 | Parses generated image/map pairs and updates docs/contracts. | Consistent; physical measurements remain explicitly unverified until hardware access. |

## Rulings

- **Ruling:** Update `tools/verify-board-init-order.py` as part of Task 2 to require `escSerialInit()` and preserve the watchdog/profile guard semantics. **Why:** the existing checker describes an earlier debug-UART startup boundary, while the confirmed design requires a serial protocol initialization boundary and production silence. **Cost if wrong:** a stale gate could reject a correct build or allow an unsafe startup order.
- **Ruling:** Defer AM32 callback calls in `stc8051u_it.c` until Task 4, while Task 3 still defines the five vector entries and hardware flag handling. **Why:** Task 3 must independently link before AM32 globals and callbacks exist. **Cost if wrong:** temporary duplicate stubs or undefined symbols could mask the real ISR integration boundary.
- **Ruling:** Accept the Task 2 interim `phase_comp_pwm=0` and the absence of ADC/UART initialization as stage-local scaffolding; Task 3 must insert ADC/UART into the guarded startup chain, and Task 4 must replace the temporary PWM value with AM32 runtime state and re-check live nFAULT before power-stage release. **Why:** these values cannot be wired correctly before the owning contexts exist, but leaving them unresolved would alter runtime behavior or weaken the hardware gate. **Cost if wrong:** the final firmware could use a fixed compensation value, miss ADC/UART startup, or briefly enable a faulted driver.
- **Ruling:** Keep the UART tail delay and bounded TX API unchanged through Task 3, but prohibit all TX calls from ISR/20kHz/CMP paths; Task 4/5 must route responses through main-context polling and snapshot 16-bit ISR-shared values with interrupts briefly masked. **Why:** the existing TX state machine performs a one-character tail delay in the TI ISR, and 8051 16-bit accesses can tear. **Cost if wrong:** console traffic could steal 20kHz budget or diagnostics could report torn ADC/counter values.

## Task Status

- Task 1: complete (commits 81b7f95..498ab9b, review clean)
- Task 2: complete (commits 498ab9b..8bb3e2b, review clean; follow-ups carried to Tasks 3/4)
- Task 3: complete (commits 8bb3e2b..982898a, review clean; ISR/main-context follow-ups carried to Tasks 4/5)
- Task 4: complete (commits 982898a..744f189, 4 review rounds, final review clean)
- Task 5: complete (commits 744f189..dbbf220, 5 review rounds, final review clean)
- Task 6: complete (commits 9b5ade8..8e51f52, review clean; profile failure/content verification follow-up is non-blocking)
- Task 7: complete (commits 8e51f52..9f935e3, 1 review round, final review clean)

## Final Review Follow-up

- Final whole-branch review found two load-bearing gaps: the CMP ISR gate used `P4INTE` while `CMP_Init()` disabled comparator `PIE/NIE`, and no AM32 start path enabled the DRV8320 power stage after arming. These are reopened for a focused safety/HAL fix before final review.
