#!/usr/bin/env bash
# Build the minimal hardware-UART bring-up images.
#
# ⚠ This script used to sed four separate switches in app/Inc/targets.h.
#   Profile selection now lives in app/Inc/esc_image_profile.h, so the
#   "which image am I building?" question is statically answerable and this
#   script just delegates.
#
# What the isolated UART profiles do:
#   UART1 is switched back to its native P3.0/P3.1 pins (S1_S = 0b00, 19200)
#   or, in the P1 variants, kept on P1.6/P1.7 (115200). No PWM, no ADC, no
#   comparator, no commutation timer, no interrupts are initialised, so
#   these images can only verify the serial path. They cannot arm, cannot
#   spin a motor, and cannot receive KISS throttle frames.
#
# Variants:
#   uart-bringup        P3.0/P3.1, fixed `RX\r\n` acknowledgement
#   uart-bringup-p1     P1.6/P1.7, fixed `RX\r\n` acknowledgement
#   uart-bringup-probe  P1.6/P1.7 + LED/P3.1 receive probe (stage beacon)
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"

# Kept for call-site compatibility: the old script accepted these two
# environment variables and silently ignored anything else. Map them onto
# profiles instead of sed-ing switch values.
PINS="${UART_BRINGUP_PINS:-P3}"
LED="${UART_BRINGUP_LED:-0}"

case "$PINS" in
    P3)
        if [ "$LED" = "1" ]; then
            echo "UART_BRINGUP_LED=1 需要 UART_BRINGUP_PINS=P1" >&2
            echo "（P3 引脚那档的 UART1 正占着 P3.0/P3.1，没有空闲脚可接探针）" >&2
            exit 2
        fi
        PROFILE="uart-bringup"
        ;;
    P1)
        if [ "$LED" = "1" ]; then
            PROFILE="uart-bringup-probe"
        else
            PROFILE="uart-bringup-p1"
        fi
        ;;
    *)
        echo "UART_BRINGUP_PINS must be P3 or P1 (got '$PINS')" >&2
        exit 2
        ;;
esac

case "$LED" in
    0|1) ;;
    *) echo "UART_BRINGUP_LED must be 0 or 1 (got '$LED')" >&2; exit 2 ;;
esac

"$REPO/tools/build-profile.sh" "$PROFILE"

echo
echo "串口自检镜像 profile: $PROFILE  (UART1 引脚组: $PINS，LED 探针: $LED)"
echo
echo "期望输出: 上电先来一行 AM32-AI8051U uart=HW1 ...，之后每秒一行；"
echo "          主机发任意字符会看到 RX\\r\\n（原始接收确认模式）。"
echo
echo "⚠ 这些镜像**不能飞、不能解锁、不能转电机**，也收不到 KISS 油门帧。"
echo "  验完换回出厂镜像：tools/build-profile.sh production"
