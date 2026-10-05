#!/usr/bin/env bash
# Build the complete AM32 image with the startup LED/P3.1 stage beacon enabled.
# This is a diagnostic image: it keeps the normal P1.6/P1.7 debug console and
# the complete AM32 startup sequence, while exposing the stage reached before
# the main loop.
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
TARGETS_H="$REPO/app/Inc/targets.h"
BACKUP="/tmp/am32-targets.h.fullbringup.$$"

cp "$TARGETS_H" "$BACKUP"
restore() {
    cp "$BACKUP" "$TARGETS_H"
    rm -f "$BACKUP"
}
trap restore EXIT

sed -i \
    -e 's/^#define ESC_BRINGUP_LED  0$/#define ESC_BRINGUP_LED  1/' \
    "$TARGETS_H"

mkdir -p "$REPO/app/Objects/fullbringup"
tools/build-app.sh
cp "$REPO/app/Objects/AM32_AI8051U.hex" \
   "$REPO/app/Objects/fullbringup/AM32_AI8051U_fullbringup.hex"
cp "$REPO/app/Objects/AM32_AI8051U_b.hex" \
   "$REPO/app/Objects/fullbringup/AM32_AI8051U_b_fullbringup.hex"

restore
trap - EXIT
tools/build-app.sh

echo
echo "full AM32 bring-up 镜像："
echo "  $REPO/app/Objects/fullbringup/AM32_AI8051U_fullbringup.hex   (U1/A)"
echo "  $REPO/app/Objects/fullbringup/AM32_AI8051U_b_fullbringup.hex (U5/B)"
echo "P1.6/P1.7 控制台仍启用；P3.1 输出启动阶段信标，P3.0 输出主循环心跳。"
