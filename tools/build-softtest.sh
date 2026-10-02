#!/usr/bin/env bash
# Build the software-UART bisection image.
#
# Same minimal environment as build-uart-bringup.sh (no motor peripherals,
# no 20kHz loop), but the console runs on the SOFTWARE uart (TMR3 + INT4)
# from debug_uart.c instead of the hardware UART1.
#
# This bisects the failure: if the host sees output here, the TMR3 path is
# fine and something in the full firmware clashes with it; if not, the
# defect is inside debug_uart.c / TMR3 itself.
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
TARGETS_H="$REPO/app/Inc/targets.h"
BACKUP="/tmp/am32-targets.h.softtest.$$"

cd "$REPO"
cp "$TARGETS_H" "$BACKUP"
restore() {
    cp "$BACKUP" "$TARGETS_H"
    rm -f "$BACKUP"
}
trap restore EXIT

sed -i 's/^#define ESC_UART_SOFT_TEST  0$/#define ESC_UART_SOFT_TEST  1/' "$TARGETS_H"

tools/build-app.sh

mkdir -p "$REPO/app/Objects/softtest"
cp "$REPO/app/Objects/AM32_AI8051U.hex"   "$REPO/app/Objects/softtest/AM32_AI8051U_softtest.hex"
cp "$REPO/app/Objects/AM32_AI8051U_b.hex" "$REPO/app/Objects/softtest/AM32_AI8051U_b_softtest.hex"

# ⚠ 恢复开关必须**先于**这次构建 —— restore() 挂在 EXIT trap 上，
#   脚本没退出前开关还是 1，直接再构建一次出来的仍然是 softtest 镜像。
echo
echo "恢复默认开关并重建默认镜像..."
restore
trap - EXIT
tools/build-app.sh

echo
echo "软件 UART 二分镜像:"
echo "  $REPO/app/Objects/softtest/AM32_AI8051U_softtest.hex   (U1/A)"
echo "  $REPO/app/Objects/softtest/AM32_AI8051U_b_softtest.hex (U5/B)"
echo
echo "期望: 上电立刻来一行 SOFT begin，之后每秒一行 SOFT AM32-AI8051U ...，"
echo "      主机发任意字符会回 HS ... echo=..."
echo "完全静默 => 缺陷在 debug_uart.c/TMR3 本身；有输出 => 与完整固件冲突。"