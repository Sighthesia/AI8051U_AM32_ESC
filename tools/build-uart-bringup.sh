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
UART_BRINGUP_PINS="${UART_BRINGUP_PINS:-P3}"
UART_BRINGUP_LED="${UART_BRINGUP_LED:-0}"

case "$UART_BRINGUP_PINS" in
    P3|P1) ;;
    *) echo "UART_BRINGUP_PINS must be P3 or P1" >&2; exit 2 ;;
esac

case "$UART_BRINGUP_LED" in
    0|1) ;;
    *) echo "UART_BRINGUP_LED must be 0 or 1" >&2; exit 2 ;;
esac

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
    -e 's/^#define ESC_UART_RAW_RX_ACK  0$/#define ESC_UART_RAW_RX_ACK  1/' \
    "$TARGETS_H"

if [ "$UART_BRINGUP_PINS" = P1 ]; then
    sed -i 's/^#define ESC_UART_BRINGUP_P1  0$/#define ESC_UART_BRINGUP_P1  1/' "$TARGETS_H"
fi

if [ "$UART_BRINGUP_LED" = 1 ]; then
    [ "$UART_BRINGUP_PINS" = P1 ] || {
        echo "UART_BRINGUP_LED=1 requires UART_BRINGUP_PINS=P1" >&2
        exit 2
    }
    sed -i \
        -e 's/^#define ESC_BRINGUP_LED  0$/#define ESC_BRINGUP_LED  1/' \
        -e 's/^#define ESC_UART_RX_PROBE  0$/#define ESC_UART_RX_PROBE  1/' \
        "$TARGETS_H"
fi

tools/build-app.sh

mkdir -p "$REPO/app/Objects/uartbt"
cp "$REPO/app/Objects/AM32_AI8051U.hex"   "$REPO/app/Objects/uartbt/AM32_AI8051U_uartbt.hex"
cp "$REPO/app/Objects/AM32_AI8051U_b.hex" "$REPO/app/Objects/uartbt/AM32_AI8051U_b_uartbt.hex"

# ⚠ 上面这次构建把 app/Objects/AM32_AI8051U.hex **原地覆盖成了 uartbt 镜像**。
#   tools/flash-app.sh 不带 APP_HEX= 时用的就是那个默认路径，于是「不显式指定
#   就烧进了一个完全不初始化电机外设的镜像」—— 这个坑已经踩过一次。
#
#   ⚠ 恢复开关必须**先于**这次构建：restore() 挂在 EXIT trap 上，脚本没退出
#   前开关一直是 1，直接再构建一次出来的还是 uartbt 镜像（已经踩过一次）。
echo
echo "恢复默认开关并重建默认镜像..."
restore
trap - EXIT
tools/build-app.sh

echo
echo "uart bring-up 镜像（UART1 引脚组: $UART_BRINGUP_PINS，LED探针: $UART_BRINGUP_LED）:"
echo "  $REPO/app/Objects/uartbt/AM32_AI8051U_uartbt.hex   (U1/A)"
echo "  $REPO/app/Objects/uartbt/AM32_AI8051U_b_uartbt.hex (U5/B)"
echo
echo "烧 uartbt 镜像**必须**显式指定 APP_HEX，否则烧进去的是默认调试串口版。"
echo
echo "期望输出: 上电先来一行 uart=HW1 ...，之后每秒一行 AM32-AI8051U ...；"
echo "          主机发任意字符会看到 RX\\r\\n（原始接收确认模式）。"
