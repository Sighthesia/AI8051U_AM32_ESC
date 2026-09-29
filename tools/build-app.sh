#!/usr/bin/env bash
#
# build-app.sh —— 构建 AM32 应用固件并生成 STC-ISP 直烧镜像
#
# 用法:
#     tools/build-app.sh              # 等价于 safe
#     tools/build-app.sh safe         # 安全构建（功率级编译期锁死，无任何诊断口）
#     tools/build-app.sh diag         # 诊断构建（调试口开，功率级仍锁死）
#     tools/build-app.sh ledblink     # 定位构建（调试口 + P4.1 阶段 LED）
#     tools/build-app.sh liveness     # 活性探针：P3.0/P3.1 反相方波，不返回
#     tools/build-app.sh bench        # 台架构建（调试口开 + 放开功率级）
#
# 三个变体对应 app/AM32_AI8051U.uvproj 里的三个 target：
#
#   变体   target        Define                              OutputName
#   ----   ----------    ---------------------------------   --------------------------
#   safe   AM32          （空）                               AM32_AI8051U
#   diag   AM32_DIAG     ESC_DEBUG_CONSOLE=1                 AM32_AI8051U_diag
#   bench  AM32_BENCH    ESC_DEBUG_CONSOLE=1                 AM32_AI8051U_bench
#                                         ESC_POWER_STAGE_ENABLE=1
#
#   safe  : 上电即上锁，电机绝不可能转；但 P3.0/P3.1 是哑的，
#           固件一旦不回包就无法区分「没在跑」和「UART 没工作」——
#           板子上没有 LED，ESC_POWER_STAGE_ENABLE=0 时电机也不会动，
#           拿不到任何可观测信号。
#   diag  : 打开 P3.0/P3.1 的调试台，拿到开机 banner 就能判定固件死活，
#           而功率级仍然锁死，电机绝不可能动。bring-up 阶段用这个。
#   bench : 调试台 + 功率级都开，只有在 diag 确认固件正常、且确实要接
#           电机时才用。
#
# OutputName 不同，所以三个 hex 不会互相覆盖。
#
# 构建走 Wine + uVision.com（C251 控制台前端），详见 AGENTS.md 的 Build 一节。
# 之所以不能用 -b（增量）：只有 -r 全量重编才会重新跑一遍编译器，
# 报告出来的 Warning 数才是干净基线（AGENTS.md：120 是全量基线）。
#
set -euo pipefail

# ---------------------------------------------------------------- 参数 --
VARIANT="${1:-safe}"
case "$VARIANT" in
    safe)                TARGET="AM32";         OUT="AM32_AI8051U" ;;
    diag)                TARGET="AM32_DIAG";    OUT="AM32_AI8051U_diag" ;;
    ledblink)            TARGET="AM32_LEDBLINK"; OUT="AM32_AI8051U_ledblink" ;;
    liveness)            TARGET="AM32_LIVENESS"; OUT="AM32_AI8051U_liveness" ;;
    vendormain)          TARGET="AM32_VENDORMAIN"; OUT="AM32_AI8051U_vendormain" ;;
    bench)               TARGET="AM32_BENCH";  OUT="AM32_AI8051U_bench" ;;
    -h|--help|help)
        sed -n '2,30p' "$0" | sed 's/^# \{0,1\}//'
        exit 0 ;;
    *)
        echo "未知变体 '$VARIANT'（只接受 safe | diag | ledblink | liveness | vendormain | bench）" >&2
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

# 调试台是否真的编进去了，用 L16 未调用段名单判定。
# 字符串常量不能当证据：C251 会把整个翻译单元的字符串池都放进镜像，
# 即使那些代码是死代码，所以 safe 镜像里也能搜到 banner 格式串。
L16="$(grep -c 'L16' "$LOG" || true)"
DBG_DEAD="$(grep -A1 'L16' "$LOG" | grep -cE 'speed_debug_init|speed_debug_poll|DEBUG_UART_ISR' || true)"
echo "  L16（未被调用的段）警告数 = $L16"
if [ "$TARGET" = "AM32" ]; then
    if [ "$DBG_DEAD" -ge 3 ]; then
        echo "  调试台：已编译但无调用者 —— P3.0/P3.1 是哑的（本变体预期如此）"
    else
        echo "  调试台：意外地链接进去了，AM32 的 ESC_DEBUG_CONSOLE 应为 0" >&2
    fi
else
    if [ "$DBG_DEAD" -eq 0 ]; then
        echo "  调试台：已链接 —— P3.0/P3.1 开机应有 banner（9600 8N1）"
    else
        echo "  调试台：仍有 $DBG_DEAD 个入口未被调用，与 ESC_DEBUG_CONSOLE=1 矛盾" >&2
    fi
fi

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

# 阶段 LED 的三个 bug（极性反、没关 CMPOE、抢引脚顺序反）都是编译零告警、
# 硬件毫无反应的类型，所以必须在构建时静态拦住。详见 check-led-blink.py。
if [ "$TARGET" = "AM32_LEDBLINK" ] || [ "$TARGET" = "AM32_LIVENESS" ]; then
    # 按退出码判，不去 grep 输出文本 —— 上一版 grep "12/12" 匹配失败，
    # 明明检查通过却报了「未过」。检查器的输出格式变了就会误报。
    if ! python3 "$REPO/tools/check-led-blink.py" >/tmp/ledcheck.log 2>&1; then
        echo "  阶段 LED 静态检查未过 —— 烧之前必须先看 tools/check-led-blink.py：" >&2
        cat /tmp/ledcheck.log >&2
        exit 1
    fi
    echo "  LED / 内部时钟 / 活性探针静态检查通过（27 项）"
    if ! python3 "$REPO/tools/verify-image.py" --variant ledblink >/tmp/imgcheck.log 2>&1; then
        echo "  镜像特征检查未过：" >&2
        cat /tmp/imgcheck.log >&2
        exit 1
    fi
    echo "  镜像特征检查通过（12 项）"
fi
echo "  完成。"
