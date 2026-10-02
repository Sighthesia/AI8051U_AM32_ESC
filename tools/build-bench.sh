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

# ⚠ 同 build-uart-bringup.sh：上面这次构建把 app/Objects/AM32_AI8051U.hex
#   **原地覆盖成了 bench 镜像**，而 tools/flash-app.sh 不带 APP_HEX= 时用的
#   就是那个默认路径。
#   ⚠ 恢复开关必须**先于**这次构建 —— restore() 在 EXIT trap 上，
#   脚本没退出前开关还是 1，再构建一次出来的仍然是 bench 镜像。
echo
echo "恢复默认开关并重建默认镜像..."
restore
trap - EXIT
"$REPO/tools/build-app.sh"

echo "bench 镜像："
echo "  $REPO/app/Objects/bench/AM32_AI8051U_bench.hex   (U1/A 路)"
echo "  $REPO/app/Objects/bench/AM32_AI8051U_b_bench.hex (U5/B 路)"
echo "烧 bench 镜像**必须**显式指定 APP_HEX。"
