#!/usr/bin/env bash
#
# setup-stcgal.sh —— 在 Linux 上准备一个支持 AI8051U-34K64 的 stcgal
#
# 背景：
#   STC 官方只提供 Windows 的 STC-ISP。上游 https://github.com/grigorig/stcgal
#   是协议作者本人维护的开源替代品，但它没有 AI8051U 的型号条目。
#
#   AI8051U 的 ISP 协议与 STC32 系列同属 stc8d，缺的只是「型号识别」这一条
#   查表数据：芯片在握手后回报 2 字节 magic（AI8051U-34K64 = 0x78B4），
#   stcgal 用它查 models.py 决定 flash 容量，再按型号名匹配协议。
#   所以补两行就够了，不需要改协议实现。
#
#   本脚本从上游拉取、打上 tools/patches/stcgal-ai8051u-34k64.patch、装进独立 venv。
#   不使用任何第三方 fork。
#
# 用法:
#   tools/setup-stcgal.sh                 # 装到 ~/.local/share/stcgal-venv
#   STCGAL_VENV=/path/to/venv tools/setup-stcgal.sh
#
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PATCH="$REPO/tools/patches/stcgal-ai8051u-34k64.patch"
PATCH2="$REPO/tools/patches/stcgal-ai8051u-skip-calibration.patch"
PATCH3="$REPO/tools/patches/stcgal-ai8051u-pulse-timeout.patch"
VENV="${STCGAL_VENV:-$HOME/.local/share/stcgal-venv}"
SRC="$HOME/.cache/stcgal-ai8051u"
STCGAL_REF="${STCGAL_REF:-fdf5fdd}"   # 补丁所基于的上游 commit

say() { printf '\033[1;36m==> %s\033[0m\n' "$*"; }
die() { printf '\033[1;31m!! %s\033[0m\n' "$*" >&2; exit 1; }

command -v git >/dev/null 2>&1 || die "需要 git"
[ -f "$PATCH" ] || die "找不到补丁 $PATCH"
[ -f "$PATCH2" ] || die "找不到补丁 $PATCH2"
[ -f "$PATCH3" ] || die "找不到补丁 $PATCH3"
python3 -m venv --help >/dev/null 2>&1 || die "需要 python3-venv（Debian/Ubuntu: apt install python3-venv）"

# ---------- 1. 取上游源码 ----------
if [ -d "$SRC/.git" ]; then
	say "更新已有源码 $SRC"
	git -C "$SRC" fetch --quiet origin
	git -C "$SRC" checkout --quiet "$STCGAL_REF"
else
	say "克隆上游 stcgal -> $SRC"
	command -v patch >/dev/null 2>&1 || die "需要 patch（Debian/Ubuntu: apt install patch）"
	mkdir -p "$(dirname "$SRC")"
	git clone --quiet https://github.com/grigorig/stcgal.git "$SRC"
	git -C "$SRC" checkout --quiet "$STCGAL_REF"
fi

# ---------- 2. 打补丁 ----------
#
# 正确识别「已应用过」，不能用 grep 某个标记来判断：补丁 1 同时改
# models.py 和 protocols.py，只看 models.py 里的标记，一旦 protocols.py
# 那半边丢了（比如中途有人 git stash 过），就会整包跳过，留下一个
# 半应用的源码树。
#
# 症状很有迷惑性：-P stc8d 能正常烧（显式指定协议，跳过型号查表），
# 而 -P auto 报 "cannot detect protocol"（型号映射缺失，查不到协议）。
# 本项目就踩过一次，验证脚本还因为抄了自己的映射表而一路报 OK。
#
# 正确做法是让 patch 自己判断：正向能干净应用就应用；
# 反向能干净应用说明已经打过；两者都不行说明上下文变了，必须报错。
apply_patch() {
	local label="$1" pfile="$2"
	if ( cd "$SRC" && patch -p1 --dry-run --forward --quiet <"$pfile" ) >/dev/null 2>&1; then
		say "应用$label"
		( cd "$SRC" && patch -p1 --quiet <"$pfile" ) \
			|| die "$label 应用失败"
	elif ( cd "$SRC" && patch -p1 --dry-run --reverse --quiet <"$pfile" ) >/dev/null 2>&1; then
		say "$label 已应用过，跳过"
	else
		die "$label 既不能干净应用、也不能反向应用 —— 上游源码结构可能已变，
       或者工作副本处于半应用状态。请手工检查：
       git -C $SRC status --short
       git -C $SRC checkout -- ."
	fi
}

# 补丁 1：AI8051U 型号查表（models.py 加型号条目 + protocols.py 加协议映射）。
# 必需，否则握手成功后因 flash 容量查不到而直接崩。
apply_patch "补丁 1：AI8051U-34K64 型号查表（models.py + protocols.py）" "$PATCH"

# 补丁 2：只在握手后的校准/写保险丝环节加运行时开关，默认全部关闭，
# 不改变 stcgal 原有行为。用法见 tools/flash-bootloader.sh 的说明。
#   STCGAL_SKIP_CALIBRATE=1  跳过 IRC 校准，保持握手波特率慢速烧录
#   STCGAL_SKIP_OPTIONS=1     完全不写类保险丝
#   STCGAL_TRIM_HZ=<hz>       写类保险丝时用的 IRC 校准频率（默认 24e6）
apply_patch "补丁 2：跳过校准 / 跳过类保险丝 的运行时开关（默认关闭）" "$PATCH2"

# 补丁 3：放大 pulse() 的等待上限。实测 AI8051U 在 calibrate 阶段偶发
# "pulse timeout"，唯一成功那次是在空白芯片上，芯片写入 bootloader 和
# 选项区之后失败率变高，说明冷启动时 BSL 应答耗时不稳定。
#   STCGAL_PULSE_TIMEOUT_MULT=<倍数>  缺省 1 = 与上游完全一致
apply_patch "补丁 3：pulse() 等待上限可放大（默认 1x）" "$PATCH3"

# ---------- 3. 装进 venv ----------
# 必须先卸载再装：pip 对「版本号没变」的本地源码包会直接跳过重装，
# 于是源码改了、venv 里还是旧的，而且退出码是 0，die 根本不会触发。
# 本项目被这个坑过：补丁明明打上了，venv 里的 protocols.py 却没有映射，
# 症状是 -P stc8d 能烧而 -P auto 报 cannot detect protocol。
say "安装到 venv $VENV"
python3 -m venv "$VENV"
"$VENV/bin/pip" install --quiet --upgrade pip >/dev/null
"$VENV/bin/pip" uninstall -y --quiet stcgal >/dev/null 2>&1 || true
"$VENV/bin/pip" install --quiet "$SRC" || die "pip install 失败"

# ---------- 4. 验证（直接 import 已安装模块，不用手抄的表） ----------
say "验证"
"$VENV/bin/python" - "$VENV" <<'PY'
import sys
from stcgal.models import MCUModelDatabase
from stcgal.protocols import StcAutoProtocol
import re

hit = [m for m in MCUModelDatabase.models if m.name == 'AI8051U-34K64']
if not hit:
    sys.exit("  !! 模型库里没有 AI8051U-34K64")
m = hit[0]
assert m.magic == 0x78B4, m
assert m.code == 65536, m
print("  模型条目    : %s  magic=0x%04X  code=%d B  eeprom=%d  calibrate=%s"
      % (m.name, m.magic, m.code, m.eeprom, m.calibrate))

# 关键：要【调用真实的 initialize_model】，而不是解析它的源码，更不能抄一份映射表。
# 之前这个脚本在验证代码里手抄了映射表，源码树里 protocols.py 的映射丢了
# 它也照样报 OK；改成 inspect.getsource 后又因为 getsource 只返回 38 行、
# 正则只解出 4 条而误报。两条路都验证不了真实行为。
# 直接喂一个 magic=0x78B4 的合成状态包，走一遍真实的查表逻辑。
proto = StcAutoProtocol.__new__(StcAutoProtocol)
pkt = bytearray(64)
pkt[20], pkt[21] = 0x78, 0xB4          # 状态包里 magic 所在的位置
proto.status_packet = bytes(pkt)
try:
    proto.initialize_model()
except Exception as ex:
    sys.exit("  !! 真实 initialize_model 失败: %r" % (ex,))
if proto.model.name != 'AI8051U-34K64':
    sys.exit("  !! 真实查表把 magic 0x78B4 解析成 %r" % proto.model.name)
if proto.protocol_name != 'stc8d':
    sys.exit("  !! 真实查表选到协议 %r，应为 stc8d\n"
             "     症状：-P stc8d 能烧（显式指定、跳过查表），\n"
             "           -P auto 报 cannot detect protocol。" % (proto.protocol_name,))
print("  协议映射    : %s -> %s  （真实 initialize_model 端到端验证）"
      % (proto.model.name, proto.protocol_name))
print("  pyserial    : ok")

# 补丁 2 的三个开关必须真的在 MRO 里被 stc8d 命中，否则等于没打
import inspect, os
import stcgal.protocols as P
for meth, key in (("handshake", "STCGAL_SKIP_CALIBRATE"),
                  ("program_options", "STCGAL_SKIP_OPTIONS")):
    fn = getattr(P.Stc8dProtocol, meth)
    if key not in inspect.getsource(fn):
        sys.exit("  !! %s 未出现在 Stc8dProtocol.%s（实际定义在 %s）"
                 % (key, meth, fn.__qualname__))
    print("  开关        : %s -> %s 已就位" % (key, fn.__qualname__))
PY

cat <<EOF

装好了。用法：

    tools/flash-bootloader.sh          # 常规烧录
    tools/flash-bootloader-sweep.sh    # 校准失败时，穷举 stc8 家族协议变体

慢速烧录（跳过 IRC 校准，用于 BSL 不回应校准挑战包的情况）：

    STCGAL_SKIP_CALIBRATE=1 STCGAL_SKIP_OPTIONS=1 tools/flash-bootloader.sh

EOF
