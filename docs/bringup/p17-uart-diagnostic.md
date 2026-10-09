# P1.7 UART1 Diagnostic

This is an isolated hardware diagnostic image for the MCU-side `P1.7` node.
It runs the product `configSystemClock()`, then reports the outcome on
`LED1`/`P1.7`. It does not initialize PWM, ADC, comparator, watchdog,
motor control, or service console. The power stage remains disabled.

`LED1` is wired `P4.1 -> LED -> R25 -> GND`, so it is **active high**:
P4.1 high lights it. The image signals repeating forever:

| LED pattern | Meaning | P1.7 measurement |
| --- | --- | --- |
| Fast 2-flash groups + `0x55` bytes | Clock switch OK; byte baud = SYSCLK/416 (115200 means true 48MHz) | Idle high, ~5V |
| Slow 3-flash groups, no bytes | Clock source never stabilised; firmware stayed on reset clock | Idle high, baud wrong |
| Single blip then dark, or fully dark | CPU died after/before clock switch | Check power, flash, reset |

## Root cause found with this image (2026-10-09)

`WTST=0` at 48MHz starves Flash fetch and the CPU runs off within tens of
ms after the switch (single blip then dead). Bisected on hardware:
no-switch blinks, enable-only blinks, CLKDIV-only blinks and speeds up,
CLKSEL switch with `WTST=0` dies, with `WTST=1` survives at 115200.
Product `configSystemClock()` now sets `WTST=0x01` before stepping up
(minimum surviving value; re-measure the 20kHz loop budget against it),
follows the manual §8.6.4 four-step sequence with no extra register
writes, and never switches on a stability timeout.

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
marker, repeating forever (see table at the top of this file).

Measure directly at `U1.4` or `R2.2`, before `D1`. Do not use `CTRL_TX/CN3.1`
as the P1.7 verdict because that is the diode-OR bus node.

If the ok-pattern is visible but P1.7 remains low, disconnect `R2.2`
from the MCU side and repeat the measurement. A persistent low then points to
the MCU pin, package soldering, or a local short.

After the test, restore the production image:

```bash
tools/build-app.sh
APP_HEX=app/Objects/AM32_AI8051U.hex tools/flash-app.sh
```
