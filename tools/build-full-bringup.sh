#!/usr/bin/env bash
# Build the full-bring-up image: the service image plus the LED/P3.1 stage
# beacon and the P3.0 main-loop heartbeat.
#
# ⚠ This script used to sed `#define ESC_BRINGUP_LED  0` in
#   app/Inc/targets.h. Profile selection now lives in
#   app/Inc/esc_image_profile.h; this script just delegates.
#
# The stage beacon answers "how far did the firmware get" on hardware that
# has no bootloader and no status pin. Count the short flashes at power-on:
#
#   0 flashes  firmware never ran (not flashed / stuck in USB download mode
#              / wrong reset vector)
#   1          main() entry: reset vector + startup code + clock all correct
#   2          initCorePeripherals done: crystal oscillating, timers/PWM/ADC/UART up
#   3          parameters loaded + control-bus self-check report filled
#   4          entering the main loop; AM32 control logic starts running
#   then       P4.1 goes back to the comparator; P3.0 outputs an 8 Hz square
#              wave. A P3.0 square wave proves the 20 kHz interrupt is really
#              running; the period must be 125 ms.
#
# ⚠⚠ In this image you MUST unplug the USB-serial cable on U4/U8 before
#   power-up: P3.0 is the ISP RX pin and this image drives it push-pull, so
#   two outputs fight each other.
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
"$REPO/tools/build-profile.sh" full-bringup

echo
echo "阶段信标读法：数开机时的短闪次数（LED 或示波器看 P3.1 都行）。"
echo "⚠ 本模式下必须把 U4/U8 上的 USB 转串口线拔掉再上电：P3.0 是 ISP 的 RX 脚。"
echo "P1.6/P1.7 控制台仍启用（service 档），所以 @1 ping / @1 status / @1 report 可用。"
