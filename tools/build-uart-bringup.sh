#!/usr/bin/env bash
# Build the minimal hardware-UART bring-up image.
#
# What it changes vs. the default image:
#   ESC_UART_BRINGUP = 1  -> main() runs uartBringupRun() right after
#                             initAfterJump() and never returns
#   ESC_DEBUG_UART_ENABLE = 0 and ESC_BRINGUP_LED = 0 (mutually exclusive)
#
# UART1 is switched back to its native pins via S1_S = 0b00 (P3.0 RX /
# P3.1 TX). No PWM/ADC/comparator/commutation timer is initialised and no
# interrupt is enabled, so this image can only verify the serial path.
#
# The checked-in defaults are restored on exit.
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
TARGETS_H="$REPO/app/Inc/targets.h"
BACKUP="/tmp/am32-targets.h.uartbt.$$"

cd "$REPO"
cp "$TARGETS_H" "$BACKUP"
restore() {
    cp "$BACKUP" "$TARGETS_H"
    rm -f "$BACKUP"
}
trap restore EXIT

sed -i \
    -e 's/^#define ESC_DEBUG_UART_ENABLE  1$/#define ESC_DEBUG_UART_ENABLE  0/' \
    -e 's/^#define ESC_UART_BRINGUP  0$/#define ESC_UART_BRINGUP  1/' \
    "$TARGETS_H"

tools/build-app.sh

mkdir -p "$REPO/app/Objects/uartbt"
cp "$REPO/app/Objects/AM32_AI8051U.hex"   "$REPO/app/Objects/uartbt/AM32_AI8051U_uartbt.hex"
cp "$REPO/app/Objects/AM32_AI8051U_b.hex" "$REPO/app/Objects/uartbt/AM32_AI8051U_b_uartbt.hex"

echo
echo "uart bring-up 镜像（UART1 已在 P3.0/P3.1，不是飞控那组引脚）:"
echo "  $REPO/app/Objects/uartbt/AM32_AI8051U_uartbt.hex   (U1/A)"
echo "  $REPO/app/Objects/uartbt/AM32_AI8051U_b_uartbt.hex (U5/B)"
echo
echo "期望输出: 上电先来一行 uart=HW1 ...，之后每秒一行 AM32-AI8051U ...；"
echo "          主机发任意字符会看到 RX x。"