# P1.7 UART1 Diagnostic

This is an isolated hardware diagnostic image for the MCU-side `P1.7` node. It
does not initialize the AM32 startup chain, PWM, ADC, comparator, watchdog,
motor control, or service console. The power stage remains disabled.

## Build and Flash

```bash
tools/build-profile.sh p17-bringup
APP_HEX=app/Objects/p17-bringup/AM32_AI8051U_p17-bringup.hex \
  tools/flash-app.sh
```

Use the `_b_` archive for U5. The profile helper restores the checked-in
selector and rebuilds the production images when it finishes. Verify that
`app/Inc/esc_image_profile.h` remains on `ESC_IMAGE_PROFILE_PRODUCTION` before
using the default flash path.

## LED and P1.7 Meaning

`LED1` is wired `P4.1 -> LED -> R25 -> GND`, so it is **active high**:
P4.1 high lights it. In this diagnostic image it is temporarily used as a
marker, repeating forever:

| LED pattern | Meaning | P1.7 measurement |
| --- | --- | --- |
| One flash | Clock setup completed; P1.7 is GPIO push-pull/high before UART mux | Should be near VCC |
| Two flashes | `UART1_Init()` returned after selecting `P1.6/P1.7` | Should still be near VCC |
| No flash | Firmware did not reach the diagnostic main path, or the chip is held in ISP/reset | Check power, ISP pins, reset and flash image |

Measure directly at `U1.4` or `R2.2`, before `D1`. Do not use `CTRL_TX/CN3.1`
as the P1.7 verdict because that is the diode-OR bus node.

If the one-flash marker is visible but P1.7 remains low, disconnect `R2.2`
from the MCU side and repeat the measurement. A persistent low then points to
the MCU pin, package soldering, or a local short. If P1.7 is high after the
first flash and low only after the second, investigate UART1 pin mux or an
external load on the MCU-side trace.

After the test, restore the production image:

```bash
tools/build-app.sh
APP_HEX=app/Objects/AM32_AI8051U.hex tools/flash-app.sh
```
