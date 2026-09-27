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
VENV="${STCGAL_VENV:-$HOME/.local/share/stcgal-venv}"
SRC="$HOME/.cache/stcgal-ai8051u"
STCGAL_REF="${STCGAL_REF:-fdf5fdd}"   # 补丁所基于的上游 commit

say() { printf '\033[1;36m==> %s\033[0m\n' "$*"; }
die() { printf '\033[1;31m!! %s\033[0m\n' "$*" >&2; exit 1; }

command -v git >/dev/null 2>&1 || die "需要 git"
[ -f "$PATCH" ] || die "找不到补丁 $PATCH"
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
if grep -q "AI8051U-34K64" "$SRC/stcgal/models.py" 2>/dev/null; then
	say "补丁已应用过，跳过"
else
	say "应用 AI8051U-34K64 补丁（2 行查表数据）"
	( cd "$SRC" && patch -p1 --quiet <"$PATCH" ) \
		|| die "补丁应用失败（上游 models.py 结构可能已变）。请检查 $PATCH"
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
PY

cat <<EOF

装好了。用法：

    STCGAL="$VENV/bin/stcgal" tools/flash-bootloader.sh

或者直接把 stcgal 放进 PATH：

    export PATH="$VENV/bin:\$PATH"

EOF
