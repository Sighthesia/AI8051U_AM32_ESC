# Icey Reference Control-Chain Regression Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Restore the AM32 motor-control execution shape to the Icey 2.18 AI8051U reference while retaining the current UART1 transport, 9-byte KISS input protocol, addressed console, and dual-target build.

**Architecture:** Keep the current C251 project structure, but restore the motor callback ownership to `TMR4 -> tenKhzRoutine`, `TMR0 -> PeriodElapsedCallback -> commutate`, and `CMP -> interruptRoutine`. Keep UART transport and serial parsing outside that control chain: the UART ISR services rings, `escSerialPoll()` feeds `signalSetInput()`, and the reference main loop consumes the published input state. Current-board pins stay in the hardware layer; low-side encoding, ENABLE settling, and ADC timing remain Stage 2 differences.

**Tech Stack:** Keil C251/uVision through Wine, AI8051U SFRs, C89-compatible C, Python host/static gates, shell build scripts.

## Global Constraints

- Use `docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18` as the Stage 1 control-chain reference.
- Preserve UART1 on P1.6/P1.7, TMR2 baud generation, RX/TX rings, TI-clear-before-SBUF ordering, and REN loopback suppression.
- Preserve the 9-byte frame `[0]=0x0F`, `[1..4]=erpm[0..3]`, `[5]=shared throttle`, `[6]=counter`, `[7]=throttle^counter`, `[8]=CRC8`.
- Preserve `@<node>`, `@0`, `@*`, addressed replies, wrong-node silence, and reply-only console behavior.
- Production remains on `ESC_IMAGE_PROFILE_PRODUCTION`; profile helpers must restore it.
- Do not add a second UART, P3.0/P3.1 software UART, unsolicited production logging, or runtime parameter storage.
- Stage 1 uses `LOOP_FREQUENCY_HZ=20000UL`; disable `ESC_TMP_PROD_CONSOLE` and the P3.1 occupancy probe.
- Keep ADC on P0.6/ADC14 and P1.0/ADC0; never configure P1.6/P1.7 as ADC inputs.
- Do not silently resolve Stage 2 differences. Record `CCnNE`, ENABLE read-back settling, and ADC timing in the deviation matrix.
- Each implementation stage ends with an English conventional commit.

---

### Task 1: Freeze the clean production baseline

**Files:** `app/Inc/targets.h`, `app/Mcu/8051u/Src/board_init.c`, `app/Mcu/8051u/Src/stc8051u_it.c`, `app/Src/main.c`

**Interfaces:** No UART or frame-layout changes. The result has `ESC_TMP_PROD_CONSOLE=0`, `LOOP_FREQUENCY_HZ=20000UL`, and no P3.1 ISR probe.

- [ ] **Step 1:** Record `git status --short` and the existing diffs; do not revert unrelated user work.
- [ ] **Step 2:** Set `ESC_TMP_PROD_CONSOLE` to `0` and `LOOP_FREQUENCY_HZ` to `20000UL` in `app/Inc/targets.h`.
- [ ] **Step 3:** Remove the guarded P3.1 setup from `enableCorePeripherals()` and the guarded `P31=1/P31=0` writes from `TWENTY_KHZ_IRQHandler()`; keep `T4IF=0; tenKhzRoutine();`.
- [ ] **Step 4:** Run `python3 tools/verify-image-profile.py`, `python3 tools/verify-app-project.py`, and `git diff --check`.
- [ ] **Step 5:** Commit with `git commit -m "refactor: remove temporary control-chain diagnostics"`.

### Task 2: Align initialization, timers, and PWM ownership with Icey

**Files:** `app/Mcu/8051u/Src/board_init.c`, `app/Mcu/8051u/Src/board_timers.c`, `app/Mcu/8051u/Src/board_pwm.c`, `app/Mcu/8051u/Src/board_gpio.c`, `app/Mcu/8051u/Inc/peripherals.h`, `tools/verify-board-init-order.py`

**Reference:** `docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/peripherals.c`

**Interfaces:** `initCorePeripherals()` remains the single entry point. TMR0 owns COM timing, TMR1 owns the free-running interval counter, TMR4 owns the 20 kHz callback, and TMR2 remains the UART baud generator.

- [ ] **Step 1:** Update `tools/verify-board-init-order.py` to require `configSystemClock`, `GPIO_Init`, `CMP_Init`, `UART1_Init`, `PWMA_Init`, `TMR0_Init`, `TMR1_Init`, `TMR4_Init`, `ADC_Init`, and `escSerialInit` in that order, while rejecting ADC setup on P1.6/P1.7.
- [ ] **Step 2:** Refactor `initCorePeripherals()` to that order while retaining current-board safety preamble and pin mappings. Do not enable the power stage from generic initialization.
- [ ] **Step 3:** Restore TMR4 reload math to `TMR4_RELOAD(1000000UL / LOOP_FREQUENCY_HZ)` and keep TMR1 out of UART baud generation.
- [ ] **Step 4:** Keep PWM reset safe: `PWMA_ENO=0`, `CCER1=CCER2=0`, configured ARR/CCR/CCMR/dead-time, and ordinary update `EGR=0x01`. COM updates remain `EGR=0x20` in `phaseouts.c`.
- [ ] **Step 5:** Run `python3 tools/verify-board-init-order.py`, `python3 tools/verify-esc-build-contract.py`, and `git diff --check`.
- [ ] **Step 6:** Commit with `git commit -m "refactor: align board initialization with Icey baseline"`.

### Task 3: Restore the six-step and zero-crossing callback chain

**Files:** `app/Mcu/8051u/Src/phaseouts.c`, `app/Mcu/8051u/Src/board_compare.c`, `app/Mcu/8051u/Inc/commutate.h`, `app/Mcu/8051u/Inc/phaseouts.h`, `app/Src/main.c`, `app/Mcu/8051u/Src/stc8051u_it.c`, and the phase/ISR static gates

**Reference:** `docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/commutate.c` and `phaseouts.c`

**Interfaces:** Keep `comStep`, `commutate`, `interruptRoutine`, `PeriodElapsedCallback`, `zcfoundroutine`, `getBemfState`, and `startMotor`. TMR0 calls `PeriodElapsedCallback` once per COM event; CMP masks/clears and calls `interruptRoutine`; neither calls UART.

- [ ] **Step 1:** Add a static phase table check for `1: phaseAB/C`, `2: phaseCB/A`, `3: phaseCA/B`, `4: phaseBA/C`, `5: phaseBC/A`, and `6: phaseAC/B`, where the suffix is the monitored floating phase.
- [ ] **Step 2:** Restore Icey step advance, expected BEMF edge, filter counting, interval capture, advance calculation, COM scheduling, and comparator re-arm. Do not add another `startMotor()` caller.
- [ ] **Step 3:** Keep the Stage 1 CCER table in one explicit block and record the current `CCnNE` alternative in the Stage 2 matrix; do not silently mix the alternatives. Every six-step CCER update is followed by `EGR=0x20`.
- [ ] **Step 4:** Keep the interrupt wrappers equivalent to `COM_TIMER_IRQHandler -> PeriodElapsedCallback`, `TWENTY_KHZ_IRQHandler -> tenKhzRoutine`, and `CMP_IRQHandler -> interruptRoutine`, while retaining `CONTROL_UART_IRQHandler -> uart1IsrBody`.
- [ ] **Step 5:** Run `python3 tools/verify-am32-function-matrix.py`, `python3 tools/verify-isr-vectors.py`, and `python3 tools/verify-isr-shared-state.py`.
- [ ] **Step 6:** Commit with `git commit -m "refactor: restore Icey commutation callback chain"`.

### Task 4: Isolate the current-board ADC adapter

**Files:** `app/Mcu/8051u/Src/adc.c`, `app/Mcu/8051u/Inc/adc.h`, `app/Mcu/8051u/Src/board_gpio.c`, `app/Src/main.c`, `app/Inc/targets.h`, and the ADC static gate

**Reference:** `docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/adc.c`

**Interfaces:** Produce `volatile uint16_t ADC_raw_volts/current`. `ADC_Init()` owns only P0.6/ADC14 and P1.0/ADC0. `ADC_Service()` is called from ordinary main-loop housekeeping, never from the TMR4 ISR.

- [ ] **Step 1:** Add a static check that maps current ADC channels to P0.6/ADC14 and P1.0/ADC0 and rejects P1.6/P1.7 ADC configuration.
- [ ] **Step 2:** Keep ADC power-up, right-aligned 12-bit setup, and channel selection in `ADC_Init()`; move conversion start/read into bounded `ADC_Service()` and remove `ADC_StartNextConversion()` from `tenKhzRoutine()`.
- [ ] **Step 3:** Preserve `uint32_t` intermediates for voltage/current scaling and do not change PID gains, startup thresholds, or protection decisions.
- [ ] **Step 4:** Run `python3 tools/verify-esc-build-contract.py`, `python3 tools/verify-isr-shared-state.py`, and `git diff --check`.
- [ ] **Step 5:** Commit with `git commit -m "refactor: isolate current-board ADC adapter"`.

### Task 5: Reconnect the reference main loop to retained serial input

**Files:** `app/Src/main.c`, `app/Src/signal.c`, `app/Inc/signal.h`, `app/Src/esc_serial.c`, `app/Inc/common.h`, and protocol/static tests

**Reference:** `docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Src/main.c` and `Mcu/8051u/Src/input.c`

**Interfaces:** `escSerialPoll()` drains UART and calls `escSerialOnRxByte()`. A valid frame calls `signalSetInput()` once. The reference main loop consumes published input state and does not parse bytes or repeatedly call `startMotor()`.

- [ ] **Step 1:** Add a static/source test enforcing `escSerialOnRxByte -> finishThrottleFrame -> signalSetInput`, with no direct TMR4-to-`startMotor()` call and no repeated start trigger.
- [ ] **Step 2:** Restore reference startup, settings, direction, PWM, startup tune, watchdog, timeout, and housekeeping order; insert `escSerialPoll()` at the ordinary loop boundary and `ADC_Service()` outside ISRs.
- [ ] **Step 3:** Ensure only accepted frames refresh signal timeout. Invalid CRC/XOR, duplicate counter, overflow, and wrong-node commands must not update input or timeout.
- [ ] **Step 4:** Run `python3 tools/verify-esc-protocol.py`, `python3 tools/test-production-throttle.py --help`, and `git diff --check`.
- [ ] **Step 5:** Commit with `git commit -m "refactor: reconnect reference loop to serial input"`.

### Task 6: Verify UART independently, build both targets, and record Stage 2 gaps

**Files:** Usually verification-only; if needed, modify `app/Mcu/8051u/Src/uart.c`, `app/Mcu/8051u/Inc/uart.h`, `app/Src/esc_serial.c`, `app/Inc/esc_serial.h`, `.specs/2026-10-14-icey-reference-control-chain-regression.md`, and `docs/port/am32-deviation-matrix.md`

**Interfaces:** Preserve `UART1_Init`, `uart1IsrBody`, `uartRxPop`, `uartTxPush`, `escSerialPoll`, the 9-byte frame parser, node routing, and reply-only semantics.

- [ ] **Step 1:** Add/check assertions for P_SW1 S1_S=0b10, TMR2 baud source, SCON 8N1/REN, TI clear before SBUF, and REN suppression only around TX bursts.
- [ ] **Step 2:** Run `python3 -m py_compile tools/verify-esc-protocol.py tools/test-production-throttle.py tools/debug-uart-smoke.py`, `python3 tools/verify-esc-protocol.py`, and `python3 tools/verify-isr-vectors.py`.
- [ ] **Step 3:** Run the full static set: `verify-app-project.py`, `verify-image-profile.py`, `verify-am32-function-matrix.py`, `verify-isr-vectors.py`, `verify-isr-shared-state.py`, `verify-esc-protocol.py`, `verify-esc-build-contract.py`, and `git diff --check`.
- [ ] **Step 4:** Run `tools/build-app.sh`; both production targets must report `0 Error(s)` and zero C compiler warnings. Linker L16/L30 warnings may remain only in documented categories.
- [ ] **Step 5:** Run `python3 tools/verify-esc-image.py` and `python3 tools/verify-image-profile.py`; confirm production is selected and generated objects/listings remain ignored.
- [ ] **Step 6:** Add matrix rows `R-STAGE2-1` for `phaseouts.c` low-side `CCnNE`, `R-STAGE2-2` for `board_protection.c` ENABLE settling, and `R-STAGE2-3` for `adc.c/main.c` trigger/timing.
- [ ] **Step 7:** Update the contract with only proven static/build/host criteria, then commit with `git commit -m "docs: record Stage 1 baseline verification and Stage 2 gaps"`.

## Final self-review

- [ ] Every contract item C-01 through C-08 maps to a task.
- [ ] Every acceptance item AC-01 through AC-10 maps to a command or source assertion.
- [ ] No task configures P1.6/P1.7 as ADC or reintroduces P3.0/P3.1 software UART.
- [ ] No task changes PID gains, startup thresholds, commutation direction, or AM32 protection decisions.
- [ ] No task starts ADC conversion from the 20 kHz ISR or uses an unbounded UART wait.
- [ ] The production selector is restored before the final build is reported.
