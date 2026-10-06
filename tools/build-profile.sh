#!/usr/bin/env bash
#
# build-profile.sh —— 按 profile 构建固件镜像
#
# 用法:
#     tools/build-profile.sh <profile>
#     tools/build-profile.sh --list
#
# 唯一职责：把 app/Inc/esc_image_profile.h 的选择器临时改成 <profile>，
# 构建两个节点，把 hex 拷到 app/Objects/<profile>/，然后**无条件恢复
# production 并重建 production 镜像**。
#
# ------------------------------------------------------------------ *
# 为什么恢复比切换更重要
#
# tools/flash-app.sh 不带 APP_HEX= 时烧的是 app/Objects/AM32_AI8051U.hex ——
# 也就是**上一次构建留下的那个**。历史上出过两次事故：
#   1. build-bench.sh 构建完 bench 镜像就退出，默认路径上留着 bench 镜像；
#      有人不带 APP_HEX 直接烧，烧进去的是一台能转电机的台架固件。
#   2. restore() 挂在 EXIT trap 上，而 trap 在脚本**退出时**才跑，所以
#      「恢复开关 → 重建默认镜像」这两步写在一起时，重建用的还是被改坏的
#      开关。
# 本脚本用两条硬规则消掉这两个类别：
#   a. trap 在任何退出路径（含 Ctrl-C、构建失败）上恢复选择器；
#   b. 恢复**先于**重建默认镜像，且重建用的是已恢复的源码树。
#
# ⚠ 选 profile 只能改这一个文件的一行。不要用 C251 命令行 -D（.uvproj 的
#   Miscellaneous 里已经有 INTVECTOR(0x0000)，实测 -D 报 UNKNOWN CONTROL）。
# ------------------------------------------------------------------ *
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
PROFILE_H="$REPO/app/Inc/esc_image_profile.h"
cd "$REPO"

# ------------------------------------------------------------------ profile 表
# 左：命令行用的名字（tools/verify-image-profile.py 会核对这张表与头文件一致）
# 右：选择器里写的常量名后缀
profile_const() {
    case "$1" in
        production)        echo PRODUCTION ;;
        service)           echo SERVICE ;;
        bench)             echo BENCH ;;
        uart-bringup)      echo UART_BRINGUP ;;
        uart-bringup-p1)   echo UART_BRINGUP_P1 ;;
        uart-bringup-probe) echo UART_BRINGUP_PROBE ;;
        full-bringup)      echo FULL_BRINGUP ;;
        softtest-1)        echo SOFTTEST_1 ;;
        softtest-2)        echo SOFTTEST_2 ;;
        timing)            echo TIMING ;;
        *)                 return 1 ;;
    esac
}

ALL_PROFILES="production service bench uart-bringup uart-bringup-p1 \
 uart-bringup-probe full-bringup softtest-1 softtest-2 timing"

case "${1:-}" in
    --list|-l)
        for p in $ALL_PROFILES; do
            printf '  %-20s %s\n' "$p" \
                "ESC_IMAGE_PROFILE_$(profile_const "$p")"
        done
        echo
        echo "各 profile 的开关表见 app/Inc/esc_image_profile.h 的文件头注释。"
        echo "出厂固件 = production；台架/诊断镜像必须显式指定 APP_HEX 烧录。"
        exit 0 ;;
    -h|--help|help)
        sed -n '2,32p' "$0" | sed 's/^# \{0,1\}//'
        exit 0 ;;
esac

PROFILE="${1:-}"
if [ -z "$PROFILE" ]; then
    echo "用法: tools/build-profile.sh <profile>" >&2
    echo "可用 profile: $ALL_PROFILES" >&2
    echo "（tools/build-profile.sh --list 看开关表）" >&2
    exit 2
fi

CONST="$(profile_const "$PROFILE")" || {
    echo "未知 profile '$PROFILE'。可用：$ALL_PROFILES" >&2
    exit 2
}

SELECTOR_LINE="#define ESC_IMAGE_PROFILE  ESC_IMAGE_PROFILE_$CONST"

# ------------------------------------------------------------------ 前置核对
# 在**改源码之前**先确认源码树是干净的 production 状态。
# 如果上一次构建被打断了，这里会直接停下，而不是在别人的残留上再切一次。
python3 tools/verify-image-profile.py --quiet

# 定位选择器那一行。要求恰好命中一行：命中 0 行说明格式变了，
# 命中 2 行以上说明有人在头文件里留了第二份定义（那样「当前是哪个
# profile」又变成无法静态判断的事了 —— 那正是本任务要消灭的东西）。
matches="$(grep -c '^#define ESC_IMAGE_PROFILE  ESC_IMAGE_PROFILE_[A-Z0-9_]*$' \
    "$PROFILE_H" || true)"
if [ "$matches" != "1" ]; then
    echo "profile 头里选择器那一行匹配到 $matches 次（应为 1）。" >&2
    echo "格式必须是：^#define ESC_IMAGE_PROFILE  ESC_IMAGE_PROFILE_<名字>$" >&2
    exit 2
fi

ORIGINAL_SELECTOR="$(grep '^#define ESC_IMAGE_PROFILE  ESC_IMAGE_PROFILE_' \
    "$PROFILE_H")"

# ------------------------------------------------------------------ 备份/恢复
BACKUP="$(mktemp /tmp/am32-image-profile.XXXXXX)"
cp "$PROFILE_H" "$BACKUP"

DEFAULT_HEX_A="$REPO/app/Objects/AM32_AI8051U.hex"
DEFAULT_HEX_B="$REPO/app/Objects/AM32_AI8051U_b.hex"

# ⚠⚠ DEFAULT_HEX_DIRTY = 1 的含义是「默认路径上的 hex 是 profile 镜像，
#   不是出厂固件」。这个状态下任何中止路径都必须把它删掉。
#
#   为什么需要这个标记：flash-app.sh 不带 APP_HEX= 时烧的就是默认路径。
#   历史事故正是「构建完诊断镜像就退出，默认路径上留着诊断镜像」，有人不带
#   APP_HEX 直接烧，烧进去的是一台能转电机的台架固件。
#
#   为什么用「删掉」而不是「提醒」：flash-app.sh 第 103 行对不存在的 hex
#   直接 die()。所以「文件不存在」就是一条**可执行**的不变量 ——
#   裸烧会响亮地失败，不会静默烧进 profile 镜像。文档提醒做不到这一点：
#   它在被跳过的时候毫无作用，而这正是事故发生的方式。
DEFAULT_HEX_DIRTY=0
drop_dirty_default_hex() {
    if [ "$DEFAULT_HEX_DIRTY" = "1" ]; then
        rm -f "$DEFAULT_HEX_A" "$DEFAULT_HEX_B"
    fi
}

RESTORED=0
restore() {
    # 顺序有讲究：先把可能装着 profile 镜像的默认 hex 删掉，再还原选择器。
    # 反过来的话，还原与删除之间若被打断，默认路径上就留下了一个
    # 「源码是 production、镜像不是 production」的组合 —— 那是最难查的状态。
    drop_dirty_default_hex
    if [ "$RESTORED" = "1" ]; then
        return 0
    fi
    RESTORED=1
    cp "$BACKUP" "$PROFILE_H"
    rm -f "$BACKUP"
}
trap 'restore' EXIT INT TERM HUP

# ------------------------------------------------------------------ 切 profile
sed -i "s|^#define ESC_IMAGE_PROFILE  ESC_IMAGE_PROFILE_[A-Z0-9_]*\$|$SELECTOR_LINE|" \
    "$PROFILE_H"

if ! grep -q "^${SELECTOR_LINE}\$" "$PROFILE_H"; then
    echo "切换 profile 失败：选择器行没变成 $SELECTOR_LINE" >&2
    restore
    exit 1
fi

echo "==> 构建 profile: $PROFILE  ($SELECTOR_LINE)"

# 该 profile 下 ESC_POWER_STAGE_ENABLE 恒为 0（profile 头里有 #error 兜底），
# 所以任何 profile 都不会因为构建动作而改变功率级的上电状态。
tools/build-app.sh

# ------------------------------------------------------------------ 拷出 hex
OUT_DIR="$REPO/app/Objects/$PROFILE"
mkdir -p "$OUT_DIR"
cp "$DEFAULT_HEX_A" "$OUT_DIR/AM32_AI8051U_$PROFILE.hex"
cp "$DEFAULT_HEX_B" "$OUT_DIR/AM32_AI8051U_b_$PROFILE.hex"

# ⚠⚠ 拷完**立刻**删掉默认路径上的两个 hex，然后再重建出厂镜像。
#
#   从这一行到下面重建成功为止，默认路径上不存在任何 hex，所以
#   `tools/flash-app.sh`（不带 APP_HEX=）会直接 die()。
#   这一步必须紧跟 cp：任何「拷完了但默认路径还留着 profile 镜像」的
#   时间窗口，都是一个可能被裸烧命中的窗口。
DEFAULT_HEX_DIRTY=1
drop_dirty_default_hex
echo "==> 默认路径上的 hex 已删除（裸烧会报错而不是烧进 $PROFILE 镜像）"

echo
echo "==> 恢复 production 选择器"

# ⚠ 顺序是硬性的：restore() 必须在下面那次 build 之前完成。
#   EXIT trap 这时候还没跑（脚本还没退出），开关仍然是 $CONST。
restore

# ------------------------------------------------------------------ 重建出厂镜像
echo "==> 重建 production 出厂镜像"
if ! tools/build-app.sh; then
    cat >&2 <<EOF

  !! production 出厂镜像重建失败。

     好消息：profile '$PROFILE' 的镜像已经完整拷到
       $OUT_DIR/
     并且 app/Objects/AM32_AI8051U.hex **不存在** ——
     所以 tools/flash-app.sh 不带 APP_HEX= 会直接报错退出，
     绝不会静默把 '$PROFILE' 镜像当成出厂固件烧进去。

     源码树已经恢复成 production（python3 tools/verify-image-profile.py 可验证）。
     修好构建之后跑一次 tools/build-app.sh 就能补回出厂镜像。
EOF
    exit 1
fi

# 出厂镜像必须真的存在。build-app.sh 自己也会检查并报错，但这里再断一次：
# 「源码是 production」与「默认 hex 是 production 镜像」必须同时成立，
# 缺一个都不能算收工。
for hex in "$DEFAULT_HEX_A" "$DEFAULT_HEX_B"; do
    if [ ! -f "$hex" ]; then
        echo "!! 重建声称成功但缺少 $hex —— 默认烧录路径不可用。" >&2
        exit 1
    fi
done
DEFAULT_HEX_DIRTY=0

# 静态核对：源码树必须已经回到 production。
python3 tools/verify-image-profile.py --quiet

# ------------------------------------------------------------------ 收尾
trap - EXIT INT TERM HUP

echo
echo "profile '$PROFILE' 镜像："
echo "  $OUT_DIR/AM32_AI8051U_$PROFILE.hex    (U1/A 路)"
echo "  $OUT_DIR/AM32_AI8051U_b_$PROFILE.hex  (U5/B 路)"
echo
echo "app/Objects/AM32_AI8051U.hex 已被**重建为 production 出厂镜像**（已确认存在）。"
if [ "$PROFILE" != "production" ]; then
    echo "烧 '$PROFILE' 镜像**必须**显式指定 APP_HEX，例如："
    echo "  APP_HEX=$OUT_DIR/AM32_AI8051U_$PROFILE.hex tools/flash-app.sh"
fi

# timing 与 full-bringup 把 P3.0/P3.1 配成推挽输出。P3.0 是 ISP 的 RX 脚，
# U4/U8 上 USB 转串口芯片的 TX 也在驱动它 —— 两个输出顶在一起会打架。
# 这条提醒放在构建脚本里是因为它是**这个脚本产出的镜像**的特有前置条件，
# 而拿到 hex 的人未必读过 profile 头文件。
case "$PROFILE" in
    timing|full-bringup)
        echo
        echo "⚠⚠ 烧 '$PROFILE' 镜像前**必须拔掉 U4/U8 上的 USB 转串口线再上电**："
        echo "   P3.0 是 ISP 的 RX 脚，该镜像把它配成推挽输出，"
        echo "   而转串口芯片的 TX 同时在驱动它。" ;;
esac
