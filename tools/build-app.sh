#!/usr/bin/env bash
#
# build-app.sh —— 构建 AM32 AI8051U 固件
#
# 用法:
#     tools/build-app.sh              # 构建 AM32 target
#     tools/build-app.sh clean        # 先删掉 Objects/ 和 Listings/ 再全量重建
#
# 工程: app/AM32_AI8051U.uvproj, 单 target `AM32`
#
# 走 Wine + uVision.com（C251 控制台前端）。C251 工具链的注册状态和
# Wine prefix 见 AGENTS.md 的 Build 一节。
#
# 为什么默认不用 -r：`-b` 只重链不重编，报出来的 warning 数不是干净基线。
# 需要干净基线时用 `clean`（删掉产物后自然变成全量）。
#
set -euo pipefail

# ---------------------------------------------------------------- 参数 --
REBUILD="${1:-build}"
case "$REBUILD" in
    build) ;;
    clean) ;;
    -h|--help|help)
        sed -n '2,16p' "$0" | sed 's/^# \{0,1\}//'
        exit 0 ;;
    *)
        echo "未知参数 '$REBUILD'（只接受 build | clean）" >&2
        exit 2 ;;
esac

# ---------------------------------------------------------------- 路径 --
REPO="$(cd "$(dirname "$0")/.." && pwd)"
PROJ="$REPO/app/AM32_AI8051U.uvproj"
TARGET="AM32"
LOG="${AM32_BUILD_LOG:-/tmp/am32-build.log}"

if [ "$REBUILD" = clean ]; then
    rm -rf "$REPO/app/Objects" "$REPO/app/Listings"
fi

# ---------------------------------------------------------------- 工具 --
export WINEPREFIX="${WINEPREFIX:-$HOME/.local/share/c251-wine}"
UV4="$WINEPREFIX/drive_c/users/$USER/AppData/Local/Keil_v5/UV4/uVision.com"
if [ ! -x "$UV4" ] && [ ! -f "$UV4" ]; then
    echo "找不到 uVision.com：$UV4" >&2
    echo "确认 WINEPREFIX 指向装了 Keil C251 的 Wine prefix（见 AGENTS.md）。" >&2
    exit 1
fi

# ---------------------------------------------------------------- 构建 --
# 退出码不可信：uVision 的 GUI 启动与 Wine 拆卸都可能返回非零，
# 即使构建本身成功。以日志里的 "0 Error(s)" 为准。
rm -f "$LOG"
(cd "$REPO/app" && wine "$UV4" -b "$PROJ" -t "$TARGET" -o "$LOG" >/dev/null 2>&1) || true

if [ ! -f "$LOG" ]; then
    echo "构建失败：没生成构建日志 $LOG" >&2
    exit 1
fi

grep -v 'fixme\|winediag\|err:ole' "$LOG" || true

if ! grep -q '0 Error(s)' "$LOG"; then
    echo
    echo "构建失败：日志里没有 '0 Error(s)'。完整日志 $LOG" >&2
    exit 1
fi

HEX="$REPO/app/Objects/AM32_AI8051U.hex"
if [ ! -f "$HEX" ]; then
    echo
    echo "构建失败：没有生成 $HEX" >&2
    exit 1
fi

echo
echo "OK  $HEX  ($(stat -c%s "$HEX") 字节)"
echo "    烧录: tools/flash-app.sh"
