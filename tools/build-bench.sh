#!/usr/bin/env bash
# Build a dedicated bench image with explicit fixed-duty test capability.
# The checked-in default remains ESC_MOTOR_TEST_ENABLE=0.
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
TARGETS_H="$REPO/app/Inc/targets.h"
BACKUP="/tmp/am32-targets.h.$$"

cp "$TARGETS_H" "$BACKUP"
restore() {
    cp "$BACKUP" "$TARGETS_H"
    rm -f "$BACKUP"
}
trap restore EXIT

sed -i 's/^#define ESC_MOTOR_TEST_ENABLE  0$/#define ESC_MOTOR_TEST_ENABLE  1/' "$TARGETS_H"
"$REPO/tools/build-app.sh"

mkdir -p "$REPO/app/Objects/bench"
cp "$REPO/app/Objects/AM32_AI8051U.hex" "$REPO/app/Objects/bench/AM32_AI8051U_bench.hex"
cp "$REPO/app/Objects/AM32_AI8051U_b.hex" "$REPO/app/Objects/bench/AM32_AI8051U_b_bench.hex"
echo "bench 镜像："
echo "  $REPO/app/Objects/bench/AM32_AI8051U_bench.hex   (U1/A 路)"
echo "  $REPO/app/Objects/bench/AM32_AI8051U_b_bench.hex (U5/B 路)"
