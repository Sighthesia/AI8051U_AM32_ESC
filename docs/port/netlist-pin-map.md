# Netlist Pin Map

Hardware source: `docs/Netlist_五寸六旋翼_双路BLDC电调_2026-09-14.tel`. Package pins below are AI8051U-34K64-QFN48 physical pin numbers as listed in the netlist. Firmware ownership names the module responsible for setup/use; this table records design mapping, not a claim of bench validation.

| Pad | Pin | Net | Function | Firmware owner | Validation method |
|---|---:|---|---|---|---|
| 3 | U1.3/U5.3 | CTRL_RX (`$1N151`/`$1N149`) | CN3 shared control-bus RX, UART1 P1.6 | `board_gpio.c`, `uart.c`, `esc_serial.c` | Netlist continuity; scope RX idle/edges; addressed UART host test |
| 4 | U1.4/U5.4 | CTRL_TX (`$1N152`/`$1N150`) | CN3 diode-OR control-bus TX, UART1 P1.7; BAT54 cathode is P1.7 and anode is CTRL_TX | `board_gpio.c`, `uart.c`, `esc_serial.c` | Netlist continuity; scope both diode sides; single-node reply test |
| 6 | U1.6/U5.6 | RXD_1/RXD_2 | ISP UART RX, P3.0; retained for programming | `board_clock.c` deliberately leaves P3 mode untouched | Netlist continuity to U4/U8; ISP programming test |
| 8 | U1.8/U5.8 | TXD_1/TXD_2 | ISP UART TX, P3.1; retained for programming | `board_clock.c` deliberately leaves P3 mode untouched | Netlist continuity to U4/U8; ISP programming test |
| 10 | U1.10/U5.10 | nFAULT_1/nFAULT_2 | DRV8320 active-low open-drain fault input, P3.3; external R16 10k pull-up to 5V. Firmware: high-Z digital input, Schmitt on, internal pull-up AND pull-down off (P3M1/P3M0/P3NCS/P3IE/P3PU/P3PD, see `board_gpio.c`); pure read via `driverFaultPresent()`, no output path, no latch | `board_gpio.c`, `board_protection.c` | Netlist/pull-up check; pull P3.3 low and verify instantaneous shutdown + auto-recovery on release (no latch, no halt) |
| 12 | U1.12/U5.12 | ENABLE_1/ENABLE_2 | DRV8320 enable, P3.5; external 10k pulldown | `board_gpio.c`, `board_protection.c` | Netlist/pulldown check; scope reset and fault state low |
| 15/16 | U1.15/16, U5.15/16 | OSC_OUT_1/OSC_IN_1 and OSC_OUT_2/OSC_IN_2 | P5.6/P5.7 crystal footprint (default firmware uses IRC48M, crystal is compile-time opt-in) | `board_clock.c` | Netlist continuity; verify IRC frequency on hardware |
| 24 | U1.24/U5.24 | C_BMEF_1/C_BMEF_2 | Phase C back-EMF, P5.0; comparator positive input | `board_compare.c` | Netlist continuity; scope comparator response while phase floats |
| 25 | U1.25/U5.25 | B_BMEF_1/B_BMEF_2 | Phase B back-EMF, P5.1; comparator positive input | `board_compare.c` | Netlist continuity; scope comparator response while phase floats |
| 29/32 | U1.29/32, U5.29/32 | `$1N91`/`$1N89`, A_BMEF_1/A_BMEF_2 | Phase A BEMF return/routing; A_BMEF reaches P4.6 comparator positive input | `board_compare.c` | Trace netlist and MCU pin-mux; scope comparator response while phase floats |
| 30 | U1.30/U5.30 | V_NEUTRAL_1/V_NEUTRAL_2 | Resistor-summed virtual neutral at P4.5, comparator negative input via P4.4 shared-pad route | `board_compare.c` | Netlist and reference-board routing; measure midpoint vs phase-divider average |
| 31 | U1.31/U5.31 | CMP_O_1/CMP_O_2 | Comparator output P4.1; LED1/LED2 active-high (P4.1 -> LED -> R25/R26 -> GND) | `board_compare.c` | Scope comparator output and verify LED polarity |
| 34 | U1.34/U5.34 | ADC_I_1/ADC_I_2 | INA180 current sense, P0.6 / ADC14 | `adc.c` | Netlist continuity; inject known current and compare ADC scaling |
| 35-40 | U1.35-40/U5.35-40 | AIN_H/L, BIN_H/L, CIN_H/L | Six gate-drive PWM outputs P0.0-P0.5, PWMA complementary pairs | `board_pwm.c`, `phaseouts.c` | Verify netlist and six waveforms/dead time on scope; never infer from build alone |
| 41 | U1.41/U5.41 | VCC | 5V logic/ADC reference rail | Board power design, `adc.c` scaling | Measure rail under load; confirm ADC reference scaling |
| 43 | U1.43/U5.43 | ADC_VBUS_1/ADC_VBUS_2 | Battery voltage divider, P1.0 / ADC0 | `adc.c` | Netlist continuity; inject known bus voltage and compare ADC scaling |

The BEMF signals are not ADC inputs on this device: all three floating phases use the hardware comparator (CMP+) against the virtual neutral (CMP-). P3.0/P3.1 stay assigned to ISP and are not application console pins. Pin/function assignments are derived from the checked-in netlist and MCU pin mapping; all electrical measurements in the final column remain pending until performed on hardware.
