#!/usr/bin/env bash
# Build the software-UART bisection image.
#
# Same minimal environment as build-uart-bringup.sh (no motor peripherals, no
# 20 kHz loop), but the console runs on the SOFTWARE uart (TMR3 + INT4) from
# debug_uart.c instead of the hardware UART1.
#
# This bisects the failure: if the host sees output here, the TMR3 path is
# fine and something in the full firmware clashes with it; if not, the
# defect is inside debug_uart.c / TMR3 itself.
#
# ⚠⚠ 2026-10-03: the software UART no longer exists. The manual is explicit
#   about why: TMR3 has no priority bit (PS3/PS3H belong to UART3), so both
#   the start edge (INT4) and the bit sampling (TMR3) are hardware-fixed at
#   level 0, identical to TMR4 which owns the 20 kHz loop. No register bit
#   can fix it. The debug console moved to hardware UART1.
#   So these images now run uart_bringup.c's own fully-polled hardware UART1
#   receive/transmit. The name keeps "SOFT" only so historical logs still
#   line up -- see .skills/bisect-image-must-be-true-subset.md.
#
# ⚠ This script used to sed `#define ESC_UART_SOFT_TEST  0` in
#   app/Inc/targets.h; profile selection now lives in
#   app/Inc/esc_image_profile.h, so this delegates instead.
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"

case "${1:-1}" in
    1) PROFILE="softtest-1" ;;
    2) PROFILE="softtest-2" ;;
    *) echo "用法: $0 [1|2]  （级别 1 = 最小环境，级别 2 = 加完整外设初始化）" >&2
       exit 2 ;;
esac

"$REPO/tools/build-profile.sh" "$PROFILE"

echo
echo "软件 UART 二分镜像（级别 ${1:-1}，profile $PROFILE）。"
if [ "$PROFILE" = "softtest-2" ]; then
    echo "级别 2 含完整外设初始化（20kHz 循环 + 看门狗 + UART1 + ADC + PWM + 比较器），"
    echo "并且**逐行照抄 service 的启动序列**（含 loadEEpromSettings 与自检报告）。"
    echo "它与出厂镜像只差「AM32 电机主循环」—— 也就是那 2 秒重启那段逻辑。"
fi
echo
echo "期望: 上电立刻来一行 SOFT begin，之后每秒一行 SOFT AM32-AI8051U ...。"
echo "完全静默 => 缺陷在串口通路本身；有输出 => 与完整固件冲突。"
