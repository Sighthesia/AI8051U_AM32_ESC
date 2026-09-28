#!/usr/bin/env bash
#
# build-app.sh —— 构建 AM32 应用固件并生成 STC-ISP 直烧镜像
#
# 用法:
#     tools/build-app.sh              # 等价于 safe
#     tools/build-app.sh safe         # 安全构建（功率级编译期锁死）
#     tools/build-app.sh bench        # 台架构建（调试口开 + 放开功率级）
#
# 两个变体对应 app/AM32_AI8051U.uvproj 里的两个 target：
#     safe  ->  AM32          C251 Define 为空，OutputName = AM32_AI8051U
#     bench ->  AM32_BENCH    C251 Define = ESC_DEBUG_CONSOLE=1
#                                       ESC_POWER_STAGE_ENABLE=1
#                            OutputName = AM32_AI8051U_bench
# OutputName 不同，所以两个 hex 不会互相覆盖。
#
# 构建走 Wine + uVision.com（C251 控制台前端），详见 AGENTS.md 的 Build 一节。
# 之所以不能用 -b（增量）：只有 -r 全量重编才会重新跑一遍编译器，
# 报告出来的 Warning 数才是干净基线（AGENTS.md：120 是全量基线）。
#
set -euo pipefail

# ---------------------------------------------------------------- 参数 --
VARIANT="${1:-safe}"
case "$VARIANT" in
    safe)                TARGET="AM32";        OUT="AM32_AI8051U" ;;
    bench)               TARGET="AM32_BENCH";  OUT="AM32_AI8051U_bench" ;;
    -h|--help|help)
        sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//'
        exit 0 ;;
    *)
        echo "未知变体 '$VARIANT'（只接受 safe | bench）" >&2
        exit 2 ;;
esac

# ---------------------------------------------------------------- 路径 --
REPO="$(cd "$(dirname "$0")/.." && pwd)"
PROJ="$REPO/app/AM32_AI8051U.uvproj"
HEX="$REPO/app/Objects/$OUT.hex"
# 合并镜像（代码 + 出厂 EEPROM 参数）按变体区分，避免 safe / bench 互相覆盖
STCISP_HEX="$REPO/app/Objects/${OUT}_stcisp.hex"
LOG="${TMPDIR:-/tmp}/build-app-$VARIANT.log"

export WINEPREFIX="${WINEPREFIX:-$HOME/.local/share/c251-wine}"
UVISION="$WINEPREFIX/drive_c/users/$USER/AppData/Local/Keil_v5/UV4/uVision.com"

if [ ! -f "$PROJ" ]; then
    echo "找不到工程文件 $PROJ" >&2
    exit 1
fi
if [ ! -f "$UVISION" ]; then
    echo "找不到 uVision.com（$UVISION）" >&2
    echo "请先按 AGENTS.md 准备好 $WINEPREFIX 这个 Wine 前缀。" >&2
    exit 1
fi

echo "======================================================================"
echo " 构建变体 : $VARIANT   (uvproj target = $TARGET)"
echo " 工程     : $PROJ"
echo " 日志     : $LOG"
echo "======================================================================"

# ------------------------------------------------------------ 调用构建 --
# uVision 的 -o 只接受相对路径或 Windows 路径，绝对 POSIX 路径会失败，
# 所以先切到工程目录再给一个纯文件名。
( cd "$REPO/app" && wine "$UVISION" -r AM32_AI8051U.uvproj -t "$TARGET" -o "$LOG" ) \
    >/dev/null 2>&1 || true

if [ ! -f "$LOG" ]; then
    echo "构建没有产生日志文件，uVision 可能没跑起来。" >&2
    exit 1
fi

# ---------------------------------------------------------- 解析构建结果 --
# 摘要行形如：
#     ".\Objects\AM32_AI8051U_bench" - 0 Error(s), 109 Warning(s).
SUMMARY="$(grep -E 'Error\(s\), .*Warning\(s\)' "$LOG" | tail -1 || true)"
if [ -z "$SUMMARY" ]; then
    echo "日志里找不到 Error/Warning 摘要，构建很可能失败：" >&2
    tail -30 "$LOG" >&2
    exit 1
fi

ERRORS="$(printf '%s' "$SUMMARY" | sed -n 's/.*[^0-9]\([0-9]\+\) Error(s).*/\1/p')"
WARNINGS="$(printf '%s' "$SUMMARY" | sed -n 's/.*, \([0-9]\+\) Warning(s).*/\1/p')"
SIZE="$(grep -E '^Program Size:' "$LOG" | tail -1 || true)"
CODE="$(printf '%s' "$SIZE" | sed -n 's/.*code=\([0-9]\+\).*/\1/p')"

echo "----------------------------------------------------------------------"
printf '  Error(s)   : %s\n' "$ERRORS"
printf '  Warning(s) : %s\n' "$WARNINGS"
[ -n "$CODE" ] && printf '  code       : %s\n' "$CODE"
[ -n "$SIZE" ]  && printf '  %s\n' "$SIZE"
echo "----------------------------------------------------------------------"

# 有错就别往下走了，也别去生成镜像
case "$ERRORS" in
    ''|0) ;;
    *)  echo "编译有错误，跳过镜像生成。详见 $LOG" >&2
        grep -iE '^\*\* ERROR|error C' "$LOG" | head -30 >&2 || true
        exit 1 ;;
esac

# ---------------------------------------------------------- 合并出厂镜像 --
# make-app-image.py 负责把出厂 EEPROM 参数并进 APP 代码。
# 它自己会做一整轮自验证（Intel HEX 校验和、EEPROM 逐字段、
# 模拟 C 侧 loadEEpromSettings 的范围校验、PWM 频率回算），失败会非 0 退出。
#
# 必须用默认的「填空洞」模式，不要加 --sparse。APP 结束在 0x561A，
# EEPROM 在 0xF800，中间空 41445 字节。稀疏 hex 在 STC-ISP 的校验阶段
# 必然失败：它按最大地址跨度开缓冲，未被记录覆盖的字节是 0x00，而芯片
# 擦除态读回 0xFF，这 42KB 逐字节不匹配。填成 0xFF 后缓冲区与芯片一致，
# 往已擦除的 flash 写 0xFF 也不产生任何电气动作。
echo "  生成 STC-ISP 直烧镜像（含出厂 EEPROM 参数，连续 0x000000-0x00FBFF）..."
python3 "$REPO/tools/make-app-image.py" \
    --hex "$HEX" \
    --out "$STCISP_HEX" \
    --no-verify >/dev/null

echo
echo "  合并镜像   : $STCISP_HEX"
echo "  纯 APP hex : $HEX"
echo
echo "  L30（中断向量槽位 8 字节 / LJMP 3 字节）警告数 = $(grep -c 'L30' "$LOG" || true)"
echo "  L16（未被调用的段）警告数 = $(grep -c 'L16' "$LOG" || true)"
echo "  完成。"
