---
name: stc-ai8051u-uart-bringup
description: Diagnose and bring up the AI8051U dual-ESC UART1 service console on P1.6/P1.7, including BAT54 diode-OR polarity, oscilloscope waveform interpretation, service-vs-production image selection, TMR0/TMR1 1T timing, UART ISR/polling isolation, and @1 ping verification. Use when P1.6 receives bytes but P1.7 stays idle, P4.1 appears stuck or has the wrong period, service console is silent, or an AI8051U UART image needs hardware validation.
---

# AI8051U UART1 Bring-up

## Fixed hardware facts

- UART1 is remapped by `P_SW1.S1_S=0b10` to `P1.6=RX`, `P1.7=TX`.
- The TX diode direction is **BAT54 cathode at P1.7/MCU side; anode at `CTRL_TX`/CN3 side**. This is low-side diode-OR isolation for standard, non-inverted UART. Do not reverse the diode and do not invert UART data in firmware.
- P1.7 must remain high-speed, enhanced-drive push-pull in the flight image:
  `P1_MODE_OUT_PP`, `P1_SPEED_HIGH`, `P1_DRIVE_HIGH`.
- P1.6 must be high-impedance input with internal pull-up and pull-down disabled.
- Measure P1.7 at `U1.4/R2.2`, before the BAT54. `CTRL_TX` is the diode-OR bus node and can be affected by the other node or the bus pull-up.
- P4.1 is a comparator output in production, not a heartbeat. Only the service image gives it a software heartbeat.

## Image discipline

- `tools/build-app.sh` creates **production** and intentionally has no console. `@1 ping` must be silent there.
- Build and flash service explicitly:

  ```bash
  tools/build-profile.sh service
  APP_HEX=app/Objects/service/AM32_AI8051U_service.hex tools/flash-app.sh
  ```

- Use `AM32_AI8051U_b_service.hex` for node 2/U5. Node 1 uses `AM32_AI8051U_service.hex`.
- The service image is UART-only: PWM, ADC, comparator and TMR4 are disabled; UART1 remains active and P4.1 is a slow heartbeat. It cannot drive a motor.
- After profile builds, confirm `app/Inc/esc_image_profile.h` is restored to `ESC_IMAGE_PROFILE_PRODUCTION`.

## Deterministic bench procedure

1. Flash the correct service archive and power-cycle the MCU.
2. Scope directly at P1.6 and P1.7 with a common ground. Keep the ISP cable on P3.0/P3.1 separate from CN3.
3. Send exactly `@1 ping\r\n` for node 1, or `@2 ping\r\n` for node 2, at `115200 8N1`.
4. Expect:

   ```text
   PONG node=1 fw=2.21
   ```

5. On a healthy service image, P1.7 shows a UART start bit and reply bytes. P4.1 should toggle slowly; a fast or multi-second period means the wrong/old image or a wrong timer clock mode is being measured.

## Read the waveform in layers

- **P1.6 has no bytes**: investigate host TX wiring, common ground, UART mux, baud, and RX pin mode.
- **P1.6 has the complete command including CR/LF, P1.7 stays idle high**: do not inspect BAT54 first. Check image selection and whether service reaches the parser. The successful fix for this project was to make service call the same `RI/TI` UART service body from the main loop with `ES=0`, bypassing the UART interrupt-vector path. Production keeps the interrupt path.
- **P1.7 has a valid reply but `CTRL_TX` does not**: inspect the diode-OR bus, its pull-up, the other node, and the host RX connection. The diode cannot explain a missing waveform at P1.7 itself.
- **P1.7 has valid bytes but the host sees garbage**: inspect `CTRL_TX` voltage levels, BAT54 orientation, bus pull-up voltage, shared ground, and whether both nodes transmit simultaneously.
- **P4.1 is permanently bright in production**: this is comparator output state, not proof that the CPU is dead. Use service heartbeat or scope UART activity.

## Timing and UART traps

- On this AI8051U configuration, TMR0/TMR1 1T mode requires `AUXR.T0x12=1` and `AUXR.T1x12=1`. Clearing those bits selects 12T and makes the nominal 1 us timer tick roughly twelve times slower.
- TMR4 uses `T4T3M.T4x12=1` for 1T. TMR4 has no configurable interrupt-priority bit and is hardware-fixed at level 0.
- For 8051 UART transmit, always do `TI=0 -> SBUF=byte -> wait for TI`; never wait for TI before the first `SBUF` write.
- Keep the service diagnostic path isolated from the 20 kHz motor-control load. Do not “fix” a service console by changing production motor timing or by changing ISR register banks.

## Completion record

The project bring-up was closed when the latest service archive produced:

```text
[09:07:16.222] RX <- PONG node=1 fw=2.21
```

That result proves clock execution, UART1 RX, command termination, parser routing, TX initiation, and node-1 image selection together. Record the archive path, node, baud, and scope probe points with any future hardware result.
