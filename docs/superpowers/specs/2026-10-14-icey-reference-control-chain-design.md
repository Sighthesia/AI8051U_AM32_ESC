# Icey Reference Control-Chain Regression Design

- **Date**: 2026-10-14
- **Status**: Stage 1 approved in conversation; implementation in progress
- **Reference**: `docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18`
- **Contract**: `.specs/2026-10-14-icey-reference-control-chain-regression.md`

## 1. Goal and staged boundary

The current checkout accumulated several independent changes while bringing up the
motor: a split board HAL, a software-start ADC path, a 10 kHz fallback, startup
gates, power-bringup commands, and an ISR occupancy probe. The resulting image is
hard to attribute when a motor start fails. Stage 1 therefore returns the motor
control path to the Icey 2.18 structure and execution order, while keeping the
current UART transport and serial protocol as an explicit external boundary.

Stage 1 is a regression baseline, not the final hardware decision. It records but
does not resolve the following Stage 2 differences:

1. Low-side output encoding (`CCnNE` versus the original Icey register values).
2. ENABLE read-back settling and DRV8320 wake sequencing.
3. ADC trigger and sampling timing on the current board.

Each difference must remain isolated so that a later hardware change can be tested
against a known control baseline.

## 2. Architecture

### 2.1 Control core

Use the reference execution shape:

```text
main startup
  -> initAfterJump
  -> initCorePeripherals
  -> load compile-time settings
  -> startup tune / watchdog
  -> main loop

TMR4 20 kHz ISR -> tenKhzRoutine
TMR0 COM ISR   -> PeriodElapsedCallback -> commutate
CMP ISR        -> interruptRoutine -> zero-cross scheduling
TMR1           -> free-running interval measurement
UART1 ISR      -> RX/TX ring service only
```

`main.c`, `commutate.c`, `phaseouts.c` and the interrupt wrappers should match this
shape and naming closely. The current serial input adapter may call `setInput()`
from the main-loop path, but it must not add a second high-frequency motor-start
path or start the motor repeatedly on every TMR4 tick.

### 2.2 Hardware adaptation

Keep only adaptations required to compile and run the reference structure on this
board:

- AI8051U SFR and C251 declarations.
- Current board PWM pins P0.0..P0.5 and comparator pins.
- Current board ADC pins P0.6/ADC14 and P1.0/ADC0.
- UART1 on P1.6/P1.7.
- Dual target node headers and production image build.

Do not move board-specific behavior into the AM32 control callbacks. Hardware
differences stay in the 8051U source files and are listed in the Stage 2 matrix.

### 2.3 UART boundary

The following current implementation is retained as a subsystem rather than
reimplemented from the Icey polling `putchar` example:

- `app/Mcu/8051u/Src/uart.c` and `app/Mcu/8051u/Inc/uart.h`: UART1 remap,
  TMR2 baud generation, RX/TX rings, TI/SBUF ordering, REN loopback suppression.
- `app/Src/esc_serial.c` and `app/Inc/esc_serial.h`: 9-byte KISS throttle frame,
  CRC8 and XOR validation, counter monotonicity, node eRPM selection, ASCII
  command parser and addressed replies.
- `app/Mcu/8051u/Src/board_gpio.c`: P1.6 high-impedance RX and P1.7 fast,
  strong push-pull TX setup.

The UART ISR remains a thin transport service. Protocol parsing remains outside
the ISR so motor timing is not coupled to ASCII response formatting.

## 3. File strategy

### Replace or restore toward the reference control path

- `app/Src/main.c`: restore the reference startup/main-loop organization and remove
  temporary production-console, power-bringup, occupancy-probe and software-ADC
  control-path additions. Retain the serial input adapter at the boundary.
- `app/Mcu/8051u/Src/board_init.c` and related peripheral modules: align init
  order and timer ownership with Icey `peripherals.c`; keep only current-board
  pin and C251 adaptations.
- `app/Mcu/8051u/Src/stc8051u_it.c`: restore the reference callback routing for
  TMR0/TMR4/CMP, with the retained UART1 transport ISR and current ADC wrapper.
- `app/Mcu/8051u/Src/phaseouts.c`: make the Stage 1 six-step table explicit and
  compare every CCER byte and COM event with the chosen reference baseline.
- `app/Mcu/8051u/Src/adc.c`: reduce to the smallest P0.6/P1.0 adapter compatible
  with the reference sampling callback; do not use P1.6/P1.7.

### Retain with only interface adjustments

- `app/Src/esc_serial.c`
- `app/Inc/esc_serial.h`
- `app/Mcu/8051u/Src/uart.c`
- `app/Mcu/8051u/Inc/uart.h`
- node headers, profile selector and build scripts

### Isolate or remove from Stage 1 production path

- `ESC_TMP_PROD_CONSOLE`
- P3.1 ISR occupancy probe
- 10 kHz fallback
- power-bringup motor-test commands
- startup debug beacon and unsolicited diagnostic output
- old P3.0/P3.1 software UART paths

Existing files are not deleted merely because they are no longer in the Stage 1
path; deletion requires a separate cleanup decision after the baseline builds and
the UART tests pass.

## 4. Data flow

```text
UART1 RX ISR -> RX ring -> escSerialPoll -> escSerialOnRxByte
  -> valid 9-byte frame -> signalSetInput -> AM32 setInput
  -> TMR4 tenKhzRoutine -> duty/start state machine
  -> TMR0/CMP commutation chain -> phaseouts -> PWM/COM

UART command -> escSerialPoll -> addressed command result
  -> uartTxPush -> TI ISR -> SBUF
```

The serial parser must remain able to recover after binary KISS traffic and after
TX loopback suppression. A command addressed to another node is consumed without
an acknowledgement.

## 5. Verification gates

1. Static source comparison for the control symbols and timer callback path.
2. Both production targets build with zero C compiler errors and warnings.
3. UART protocol host tests pass unchanged or with only test-path updates.
4. Image profile and project source-registration checks pass.
5. `git diff --check` passes.
6. Stage 2 matrix records every remaining hardware deviation before any physical
   motor test is interpreted as a final result.

## 6. Risks and explicit non-goals

- The Icey reference has pin assumptions that conflict with the present UART pins;
  direct directory copying is therefore prohibited.
- The reference power output encodings may not match the current DRV8320 wiring;
  Stage 1 must expose this as a measured difference, not silently “correct” it.
- This stage does not promise successful closed-loop rotation. It produces a
  reproducible control baseline for that measurement.
