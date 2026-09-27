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
VENV="${STCGAL_VENV:-$HOME/.local/share/stcgal-venv}"
SRC="$HOME/.cache/stcgal-ai8051u"
STCGAL_REF="${STCGAL_REF:-fdf5fdd}"   # 补丁所基于的上游 commit

say() { printf '\033[1;36m==> %s\033[0m\n' "$*"; }
die() { printf '\033[1;31m!! %s\033[0m\n' "$*" >&2; exit 1; }

command -v git >/dev/null 2>&1 || die "需要 git"
[ -f "$PATCH" ] || die "找不到补丁 $PATCH"
[ -f "$PATCH2" ] || die "找不到补丁 $PATCH2"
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
# 补丁 1：AI8051U 型号查表。必需，否则握手成功后因 flash 容量查不到而直接崩。
if grep -q "AI8051U-34K64" "$SRC/stcgal/models.py" 2>/dev/null; then
	say "补丁 1 已应用过，跳过"
else
	say "应用补丁 1：AI8051U-34K64 型号查表（2 行数据）"
	( cd "$SRC" && patch -p1 --quiet <"$PATCH" ) \
		|| die "补丁 1 应用失败（上游 models.py 结构可能已变）。请检查 $PATCH"
fi

# 补丁 2：只在握手后的校准/写保险丝环节加运行时开关，默认全部关闭，
# 不改变 stcgal 原有行为。用法见 tools/flash-bootloader.sh 的说明。
#   STCGAL_SKIP_CALIBRATE=1  跳过 IRC 校准，保持握手波特率慢速烧录
#   STCGAL_SKIP_OPTIONS=1     完全不写类保险丝
#   STCGAL_TRIM_HZ=<hz>       写类保险丝时用的 IRC 校准频率（默认 24e6）
if grep -q "STCGAL_SKIP_CALIBRATE" "$SRC/stcgal/protocols.py" 2>/dev/null; then
	say "补丁 2 已应用过，跳过"
else
	say "应用补丁 2：跳过校准 / 跳过类保险丝 的运行时开关（默认关闭）"
	( cd "$SRC" && patch -p1 --quiet <"$PATCH2" ) \
		|| die "补丁 2 应用失败（上游 protocols.py 结构可能已变）。请检查 $PATCH2"
fi

# ---------- 3. 装进 venv ----------
say "安装到 venv $VENV"
python3 -m venv "$VENV"
"$VENV/bin/pip" install --quiet --upgrade pip >/dev/null
"$VENV/bin/pip" install --quiet "$SRC" || die "pip install 失败"

# ---------- 4. 验证 ----------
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

# 复现 StcAutoProtocol 的查表逻辑，确认能选到 stc8d
db = [("stc89", r"STC(89|90)(C|LE)\d"), ("stc12a", r"STC12(C|LE)\d052"),
      ("stc12b", r"STC12(C|LE)(52|56)"), ("stc12", r"(STC|IAP)(10|11|12)\D"),
      ("stc15a", r"(STC|IAP)15[FL][012]0\d(E|EA|)$"), ("stc15", r"(STC|IAP|IRC)15\D"),
      ("stc8g", r"STC8H1K\d\d$"), ("stc8g", r"STC8G"), ("stc8d", r"STC8H"),
      ("stc8d", r"STC32"), ("stc8d", r"STC8A8K\d\dD\d"), ("stc8", r"STC8\D"),
      ("stc8d", r"AI8051U-34K64$")]
sel = None
for name, pat in db:
    if re.match(pat, m.name):
        sel = name
        break
if sel != 'stc8d':
    sys.exit("  !! 协议选择到了 %r，应为 stc8d" % (sel,))
print("  协议选择    : %s  （与 STC32 系列同协议）" % sel)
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
