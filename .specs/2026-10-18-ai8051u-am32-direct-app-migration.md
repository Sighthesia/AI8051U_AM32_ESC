# Spec Contract: AM32 Direct App for AI8051U Dual ESC

- **Created**: 2026-10-18
- **Status**: In Progress
- **Target Files/Modules**: New isolated Direct App build target under `AI8051U_AM32_ESC/firmware/`; source references under `ref/` are read-only.

## 1. Core Objective
Prepare an isolated AM32 AI8051U firmware target that boots as an application directly after chip reset without the custom AM32 bootloader, using the supplied dual-ESC netlist as the board definition. Preserve the existing reference project and make unsupported hardware assumptions explicit.

## 2. Hard Constraints & Negative Rules
- [x] **C-01**: Do not modify, move, delete, or regenerate files inside `ref/`.
- [x] **C-02**: Do not include or require the custom AM32 bootloader at flash address `0xFF0000`.
- [x] **C-03**: Reserve the `0xFFF800` data-flash/EEPROM sector and prevent application code from overlapping it.
- [x] **C-04**: Do not claim DShot, PWM throttle capture, UART configuration, voltage/current protection, or full flight readiness without code-path and hardware evidence.
- [x] **C-05**: Preserve source licensing/attribution from the referenced AM32 port; do not remove license notices.
- [x] **C-06**: Do not stage or commit the pre-existing/untracked `ref/` tree.

## 3. Atomized Acceptance Criteria
- [x] **AC-01**: Add an isolated Keil C251 project/build target and documentation for the direct-app image; keep all generated outputs inside the new target directory. (Keil C251 build verified: 0 Error(s), outputs under `firmware/DirectApp/Objects` and `Listings`)
- [ ] **AC-02**: The target uses reset/vector address zero (no `INTVECTOR(0x1000)` or `0xFF1000` application relocation) and emits an image suitable for direct AI8051U ISP programming. (Build+map verified: reset vector at FF0000 -> `?C_C51STARTUP`, HEX-386 base `:0200000400FFFB`; on-chip flashing still pending)
- [x] **AC-03**: Remove bootloader device-info probing and jump-dependent initialization from the direct-app path while retaining only required MCU startup setup.
- [ ] **AC-04**: Reserve EEPROM/data-flash at `0xFFF800`, verify image/linker limits, and describe first-boot settings initialization safely. (Partially verified: static/layout only; blank/invalid EEPROM disarm handling statically fixed, hardware confirmation pending)
- [x] **AC-05**: Provide a board target matching two independent AI8051U MCUs, six DRV8320H input nets per MCU, the mapped BEMF/comparator nets, enable/fault nets, and the actual analog sampling nets. (Static mapping verified)
- [x] **AC-06**: ADC channel configuration and buffer indexing match VBUS on P1.0/ADC0 and INA180 output on P0.6/ADC14; conversion scaling is either derived from the netlist and ADC configuration or explicitly left disabled pending bench calibration. (Static config verified; scaling uncalibrated; Direct App disables ADC/UART DMA paths until Keil C251 pointer/map and STC DMA address semantics are confirmed)
- [ ] **AC-07**: Startup establishes safe gate-driver/PWM states before enabling the driver; fault input behavior is documented and implemented where safely inferable. (Static Fail-safe implementation present; PWM/CMP/EXIT3/safety-pin initialization corrected. Bench evidence 2026-10-19: with the default image and 5 V logic only, ENABLE_1 = -5 mV, AIN_H_1 = 2 mV, nFAULT_1 = 4.93 V — the bridge is de-energised and the driver reports no fault. The driver-enable path itself is still untested because the throttle input blocker keeps the motor path unreachable.)
- [x] **AC-08**: Document throttle/config/telemetry interfaces as separate board nets; do not silently reuse unconnected P1.1 or confuse UART1 P3.0 with the shared P1.6/P1.7 UART3 control bus.
- [x] **AC-09**: Record features that remain unsupported/unverified and provide a staged single-ESC, current-limited validation checklist before dual-ESC use.
- [ ] **AC-10**: Independent review checks reset/vector and EEPROM layout, QFN48 pin mapping, ADC configuration/scaling, gate-driver safe startup, and protocol/interface claims; findings are resolved or recorded as blockers. (Partially verified; B2-B5, DMA xdata address model, GPIO/CMP init window remain blockers/pending. B1 closed 2026-10-19 by the hand-spin comparator probe; Keil build/map verified)
- [x] **AC-11**: Run available static/build checks; if Keil C251 is unavailable, report this plainly and list the exact Windows-side build/programming verification still required. (`tools/verify_direct_app.py`: 198 checks, 0 fail, 4 warn; Keil C251 build 0 Error(s) under Wine)

## 4. Edge Cases & Boundary Conditions
- A blank EEPROM/data-flash must not cause motor outputs to become active; default settings must be safe and well-defined.
- Both MCUs share the CN3 control UART nets; simultaneous transmit may contend even though each controls a separate bridge.
- The netlist connects PWM gate inputs to P0.0-P0.5, VBUS to P1.0, current sense to P0.6, and UART1 RX/TX to P3.0/P3.1. The reference AM32 target uses different ADC channels and assumes PWM input on P1.1.
- The 40 MHz external crystals and firmware/project clock declarations differ; timer, PWM, and UART rates must not be represented as validated until reconciled.
- DMA XDATA targets (`adc_dma_buffer`, `dma_buffer`, `aTxBuffer`) require Keil C251 pointer/map and STC DMA address-semantic confirmation; Direct App currently disables DMA paths until this mapping is proven.
- AI8051U's built-in ISP monitor remains part of chip operation; the requirement removes the custom AM32 bootloader, not the silicon ISP facility.

## 5. Execution & Verification Log
- [x] Inspect the supplied netlist, AM32 2.18 project, AI8051U manual, and TI DRV8320 documentation.
- [x] Implement isolated direct-app target and board-specific adaptation (static implementation).
- [~] Independent reviewer audit: static findings recorded; B2-B5, DMA xdata address model, GPIO/CMP init window remain blockers/pending (B1 closed 2026-10-19 on hardware); PWM/CMP/EXIT3/safety-pin init corrected statically; blank/invalid EEPROM disarm fixed statically.
- [x] Verify acceptance criteria and available checks: `tools/verify_direct_app.py` 198 checks / 0 fail / 4 warn; Keil C251 build 0 Error(s); hardware validation of the motor path pending.
- [x] B1 comparator zero-cross path enabled (`DIRECT_APP_B1_COMPARATOR_CLOSED=1`) with vector 21 in the map and no vector 41; interrupt priority (TMR0=3, CMP=2) and a shared 1 µs TMR0/TMR1 time base applied in code, all pending bench verification.
- [x] Code-level safety hardening applied: CMP/PWMA/EXIT3/GPIO guarded for AI8051U_DIRECT_APP; blank/invalid EEPROM disarm handling fixed; normal reference targets unchanged.
- [x] DMA paths disabled for Direct App pending Keil map confirmation of XDATA <0x10000 (`adc.c`, `peripherals.c`).
- [x] First power-up inspection of the default image measured on an SDS824X HD (2026-10-19, 5 V logic only, bus unpowered, motor disconnected, evidence in `firmware/DirectApp/bench/2026-10-19-scope-safeidle/`): P4.1 heartbeat 499.636 ms mean over 100 periods (2.00146 Hz, 50.000 % duty, -0.073 % vs nominal), P3.5 = -5 mV, P0.0 = 2 mV, P3.3 = 4.93 V. The gate-driver-is-off and MCU-is-alive claims now have bench evidence; PWM 24 kHz and MCLK output remain unmeasurable in this image, so B2 stays open. P4.1 high level of 2.97 V (weak-pull-up-like shape instead of push-pull) recorded as an open question.
- [x] Second scope session on the same image (2026-10-20, `firmware/DirectApp/bench/2026-10-20-scope-heartbeat-and-rails/`): 50 s four-channel frame, C1 full rate. Heartbeat 499.849 ms mean over 99 periods (+0.030 % vs nominal), sigma 48.6 us, duty 50.0001 %, and every period inside 499.748-499.980 ms, so no reset or watchdog event occurred in the window. P3.5 = -33 mV and P0.0 = 0 V (both within one LSB). A new transient screen (single-shot edge trigger at 1.0 V, i.e. between the DRV8320H VIH of 1.5 V and VIL of 0.8 V, 60 s per net) never fired on ENABLE_1 rising, AIN_H_1 rising or nFAULT_1 falling, which is stronger than a near-zero mean. The open P4.1 question is resolved: at 0.2 V/div the high level is 2.975 V and flat over 250 ms (last-minus-first -0.7 mV over 100 ms), while the 5.73 ns rising edge needs 4-8 mA of transient drive against 10-20 pF; those are mutually exclusive for a pin-level push-pull, so the clip is on the LED-cathode/R25 node (2.975 V / 1 kOhm = 2.98 mA, LED Vf 1.96 V, 30 ns RC tail), not on U1 pin 31. The weak-pull-up suspicion is withdrawn, but push-pull is still not proven and P0.x drive strength stays unverified. B2 stays open: TMR3 tick accuracy says nothing about the HSCLK/PWM tree.
