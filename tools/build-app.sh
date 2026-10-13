#!/usr/bin/env bash
#
# build-app.sh —— 构建 AM32 AI8051U 固件
#
# 用法:
#     tools/build-app.sh              # 六个 target 全量重建
#     tools/build-app.sh AM32          # 只建 A 路（节点 1）
#     tools/build-app.sh AM32_B        # 只建 B 路（节点 2）
#     tools/build-app.sh AM32_C        # 只建 C 路（节点 3）
#     tools/build-app.sh AM32_D        # 只建 D 路（节点 4）
#     tools/build-app.sh AM32_E        # 只建 E 路（节点 5）
#     tools/build-app.sh AM32_F        # 只建 F 路（节点 6）
#
# 工程: app/AM32_AI8051U.uvproj
#
# 一块板上有两颗 AI8051U（U1 / U5），各驱动一台电机，跑的是同一份固件，
# 靠 ESC_NODE_ADDRESS 区分自己取 KISS 帧里的哪个 eRPM 字节。取值走
# app/target/{A,B}/esc_node.h，由各 target 的 IncludePath 首项选中
# ——C251 命令行不接受 -D，所以不能用命令行宏。
#
#   target   节点   OutputName            烧到
#   -------  -----  --------------------  --------------------------
#   AM32     1      AM32_AI8051U.hex      U1（A 路电机）
#   AM32_B   2      AM32_AI8051U_b.hex    节点 2
#   AM32_C   3      AM32_AI8051U_c.hex    节点 3
#   AM32_D   4      AM32_AI8051U_d.hex    节点 4
#   AM32_E   5      AM32_AI8051U_e.hex    节点 5
#   AM32_F   6      AM32_AI8051U_f.hex    节点 6
#
# ⚠ 烧错片子的后果是**两台电机抢同一个油门**，不是编译错误。
#   烧之前确认 hex 文件名。
#
# 构建走 Wine + uVision.com（C251 控制台前端）。C251 工具链的注册状态和
# Wine prefix 见 AGENTS.md 的 Build 一节。
#
set -euo pipefail

# ---------------------------------------------------------------- 参数 --
TARGETS=()
case "${1:-all}" in
    all)   TARGETS=(AM32 AM32_B AM32_C AM32_D AM32_E AM32_F) ;;
    AM32|AM32_B|AM32_C|AM32_D|AM32_E|AM32_F) TARGETS=("$1") ;;
    -h|--help|help)
        sed -n '2,24p' "$0" | sed 's/^# \{0,1\}//'
        exit 0 ;;
    *)
        echo "未知参数 '$1'（只接受 all | AM32 | AM32_B | AM32_C | AM32_D | AM32_E | AM32_F）" >&2
        exit 2 ;;
esac

# ---------------------------------------------------------------- 路径 --
REPO="$(cd "$(dirname "$0")/.." && pwd)"
PROJ="$REPO/app/AM32_AI8051U.uvproj"
LOG="${AM32_BUILD_LOG:-/tmp/am32-build.log}"

# Default-path images are production-only. Profile builds are allowed only via
# build-profile.sh, which removes these HEX files before restoring production.
if [ "${AM32_PROFILE_BUILD:-0}" != 1 ]; then
    python3 "$REPO/tools/verify-image-profile.py" --quiet
fi

# ---------------------------------------------------------------- 工具 --
export WINEPREFIX="${WINEPREFIX:-$HOME/.local/share/c251-wine}"
UV4="$WINEPREFIX/drive_c/users/$USER/AppData/Local/Keil_v5/UV4/uVision.com"
if [ ! -f "$UV4" ]; then
    echo "找不到 uVision.com：$UV4" >&2
    echo "确认 WINEPREFIX 指向装了 Keil C251 的 Wine prefix（见 AGENTS.md）。" >&2
    exit 1
fi

# ---------------------------------------------------------------- 构建 --
# 用 -r 全量重编：只有全量才会重新跑一遍编译器，报出来的 warning 数才是
# 干净基线（-b 只重链，warning 数会少一大截）。
#
# 退出码不可信：uVision 的 GUI 启动与 Wine 拆卸都可能返回非零，即使构建
# 成功。以日志里的 "0 Error(s)" 为准。
rc=0
for T in "${TARGETS[@]}"; do
    rm -f "$LOG"
    (cd "$REPO/app" && wine "$UV4" -r "$PROJ" -t "$T" -o "$LOG" >/dev/null 2>&1) || true

    if [ ! -f "$LOG" ]; then
        echo "构建失败：没生成构建日志 $LOG" >&2
        rc=1
        continue
    fi
    echo "=== $T ==="
    grep -E "Program Size|Error\(s\)|FATAL-ERROR|Cannot read" "$LOG" || true

    if ! grep -q '0 Error(s)' "$LOG"; then
        echo "  !! 失败，完整日志 $LOG" >&2
        rc=1
    fi
done

[ "$rc" -eq 0 ] || exit "$rc"

echo
for T in "${TARGETS[@]}"; do
    case "$T" in
        AM32)   HEX="$REPO/app/Objects/AM32_AI8051U.hex";   NODE="1 (A 路)" ;;
        AM32_B) HEX="$REPO/app/Objects/AM32_AI8051U_b.hex"; NODE="2" ;;
        AM32_C) HEX="$REPO/app/Objects/AM32_AI8051U_c.hex"; NODE="3" ;;
        AM32_D) HEX="$REPO/app/Objects/AM32_AI8051U_d.hex"; NODE="4" ;;
        AM32_E) HEX="$REPO/app/Objects/AM32_AI8051U_e.hex"; NODE="5" ;;
        AM32_F) HEX="$REPO/app/Objects/AM32_AI8051U_f.hex"; NODE="6" ;;
    esac
    if [ ! -f "$HEX" ]; then
        echo "构建失败：没有生成 $HEX" >&2
        exit 1
    fi
    echo "OK  节点 $NODE   $HEX  ($(stat -c%s "$HEX") 字节)"
done
echo
echo "烧录: APP_HEX=<上面某个 hex> tools/flash-app.sh"
