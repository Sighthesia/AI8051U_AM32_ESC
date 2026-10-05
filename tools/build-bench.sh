#!/usr/bin/env bash
# Build the bench image: service plus the explicit fixed-duty test command.
#
# ⚠ This script used to sed `#define ESC_MOTOR_TEST_ENABLE  0` in
#   app/Inc/targets.h, which meant the "which image am I building?" question
#   could only be answered by running a build. Profile selection now lives in
#   app/Inc/esc_image_profile.h and this script just delegates.
#
# What the bench profile changes vs. production:
#   debug console      1   reply-only P1.6/P1.7 console
#   runtime config     1   `set node` persists to the last Flash page
#   motor test         1   `test arm` / `test run <duty> <ms>`
#
# What it does NOT change:
#   power stage        0   the ESC does not enable the gate drivers at boot.
#                        `test run` is the only path that calls
#                        escSetPowerStageEnable(1), and it refuses unless
#                        nFAULT is healthy and AM32 has finished arming.
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
"$REPO/tools/build-profile.sh" bench

echo
echo "台架流程："
echo "  @1 ping              双向都通？"
echo "  @1 report            上电自检行 + trace="
echo "  @1 status            实时状态 + trace= + rst="
echo "  @1 test arm          只授权，不启动"
echo "  @1 test run 10 2000  10% 占空比 2000ms（上限 20% / 2000ms）"
echo "  @1 test stop         立即全关断"
echo
echo "⚠ bench 镜像上电仍不使能功率级：电机只会在一条合法的 test run 命令之后转，"
echo "  且要求 nFAULT 正常 + AM32 已完成解锁。到期 / nFAULT / 信号失联 / test stop"
echo "  都会执行全关断。"
