# AM32 2.21 Function Matrix

Source baseline: `docs/ref/AM32/Src/main.c`, `functions.c`, `sounds.c`, and
`DroneCAN.c` default settings. The control decisions below remain AM32-shaped;
differences are limited to the listed port adaptations.

| AM32 function/data | AI8051U destination | Adaptation | Reason |
|---|---|---|---|
| `doPidCalculations` (`AM32 main.c:579-612`) | `app/Src/main.c:68-80` | C251 `int32_t` fields | C251 `int` is 16-bit; preserve fixed-point arithmetic width |
| `getSmoothedCurrent` (`AM32 main.c:820-831`) | `app/Src/main.c:82-95` | `ADC_raw_current` HAL source | ADC14 is the board current input |
| `commutate` (`AM32 main.c:871-917`) | `app/Src/main.c:110-128` | `comStep`, `changeCompInput` | AI8051U PWMA/CMP HAL replaces STM32 EXTI/PWM |
| `PeriodElapsedCallback` (`AM32 main.c:919-941`) | `app/Src/main.c:130-142` | TMR0 macros | TMR0 is the 1 us commutation timer |
| `interruptRoutine` (`AM32 main.c:943-973`) | `app/Src/main.c:144-156` | comparator level and timer macros | BEMF is comparator-only on this board |
| `startMotor` (`AM32 main.c:975-984`) | `app/Src/main.c:158-185` | `driverEnable` remains gated | nFAULT must be live-high before power-stage enable |
| `setInput` (AM32 main.c:986-1349) | `app/Src/main.c:187-251` | serial seam supplies `newinput` | Direction, deadband, RC reverse/brake, zero-throttle and start/stop decisions retained; only DShot/servo source is absent |
| `tenKhzRoutine` (AM32 main.c:1353-1590) | `app/Src/main.c:279-385` | TMR4 at 20 kHz, explicit 32-bit scaling | Startup/unlock, BEMF polling, 1 kHz PID, ramp, stall, brake, low-voltage and timeout actions retained |
| Low-voltage ADC validity | `app/Mcu/8051u/Src/adc.c`, `app/Src/main.c:1515-1554` | `0xFFFF` means no completed 12-bit voltage conversion; below 2500mV fails closed when cutoff is enabled | Cell count is retried before running once a sample exists; a real critically-low bus cannot masquerade as an uninitialized reading |
| Low-voltage shutdown ordering | `app/Src/main.c:309-331` | stop, force zero PWM, return from this control tick | Prevents the regular duty update later in the tick from restoring PWM after low-voltage shutdown |
| `advanceincrement` (AM32 main.c:1592-1632) | `app/Src/main.c:252-262` | `AM32_SINE_SUPPORT=0` compile-time capability | Board has no sine table/gimbal output; disabled branch writes safe zero compares and is checker-guarded |
| `zcfoundroutine` (AM32 main.c:1635-1669) | `app/Src/main.c:264-277` | TMR1/TMR0 macros | AI8051U timer names replace STM32 registers |
| `map` (AM32 functions.c:26-39), `getAbsDif` (42-72) | `app/Src/functions.c:5-19` | C251-width arithmetic | No algorithmic change; avoid 16-bit intermediate overflow |
| `get_crc8`, `update_crc8` (AM32 functions.c:109-141) | `app/Src/functions.c:22-23` | none | Byte algorithm copied unchanged |
| startup tune functions | `app/Src/sounds.c` | PWMA HAL and watchdog feed | Board has no separate buzzer; tones use valid PWM path and never bypass nFAULT |
| `default_settings[192]` (AM32 DroneCAN.c:341-345) | `app/Src/eeprom.c:7-22` | explicit 192-byte compile-time table | Bytes 48-191 are explicitly zero-filled tune/CAN/reserved bytes; checker counts all 192 values |
| `temp_comp_pwm` | `app/Src/main.c` -> `phaseouts.c` | shared runtime value | Replaces Task 2 temporary `phase_comp_pwm=0` |
| ISR callbacks | `stc8051u_it.c` | direct callback entry | TMR0/TMR4/CMP are the AM32 real-time boundaries; CMP masks before flag clear |

Excluded from the final target: DShot receiver implementation, DroneCAN,
CRSF/PWM/PPM capture, bootloader checks, runtime parameter writes, and serial
command parsing. The only protocol seam in this task is `escSerialPoll()`.
