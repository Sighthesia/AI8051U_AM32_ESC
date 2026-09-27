#!/usr/bin/env bash
#
# flash-bootloader-sweep.sh —— 穷举 stcgal 的 stc8 家族协议变体烧录 bootloader
#
# 什么时候需要这个：
#   常规烧录用 tools/flash-bootloader.sh（PROTO=auto，实测自动识别为 stc8d）。
#   只有当握手成功（日志里有 "Protocol detected" 和完整的 Target model 段）
#   但随后报 "pulse timeout"（stc8d 校准挑战包收不到应答）时才需要跑本脚本。
#
#   实测记录：AI8051U-34K64 的 BSL 是 7.4.14U。一次 stc8d 尝试在握手后
#   pulse timeout，直接重试同一个 stc8d 就成功了
#   （Target 48.000MHz -> Adjusted 47.986MHz，误差 0.03%，正常完成擦写）。
#   所以这个失败是上电时序偶发，不是协议不兼容 —— 先重试常规流程。
#
#   本脚本存在的原因是：万一某次是稳定失败，需要确认 AI8051U 用的到底是
#   stc8 家族哪一种挑战包格式。上游 doc/reverse-engineering/stc8-protocol.txt
#   记录该家族有三种不同的校准挑战包：
#     stc8   23*N 递增挑战，无 epilogue
#     stc8d  00 08 + (00 00 FF 00)(00 10 FF 10)...，无 epilogue
#     stc8g  00 05 + (00 00 80 00)(00 80 80 80)(FF 00)，带 12 字节 epilogue
#   stcgal 至今实测过的最新芯片是 STC32G12K128（BSL 7.4.4U），
#   而本片是 7.4.14U，中间隔了十个版本。
#
#   注意：-t 只影响挑战包「之后」的计算，不改变挑战包本身，
#   所以调 -t 改变不了这一段行为，必须换协议实现。
#
# 用法:
#   tools/flash-bootloader-sweep.sh                     # 依次试 stc8d/stc8g/stc8
#   tools/flash-bootloader-sweep.sh /dev/ttyACM0
#
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
HEX="${BOOTLOADER_HEX:-$REPO/bootloader/Objects/AM32_Bootloader_AI8051U.hex}"
PORT="${1:-}"
TRIM_KHZ="${TRIM_KHZ:-48000}"
LOGDIR="${LOGDIR:-/tmp/isp-sweep-$(date +%H%M%S)}"

if [ -z "${STCGAL:-}" ]; then
	for cand in "$HOME/.local/share/stcgal-venv/bin/stcgal" "$(command -v stcgal 2>/dev/null || true)"; do
		[ -n "$cand" ] && [ -x "$cand" ] && { STCGAL="$cand"; break; }
	done
fi
[ -n "${STCGAL:-}" ] || { echo "找不到 stcgal，先跑 tools/setup-stcgal.sh" >&2; exit 1; }

if [ -z "$PORT" ]; then
	PORT="$(ls /dev/ttyACM* /dev/ttyUSB* 2>/dev/null | head -1 || true)"
	[ -n "$PORT" ] || { echo "没找到串口，请指定端口" >&2; exit 1; }
fi
[ -f "$HEX" ] || { echo "找不到 $HEX" >&2; exit 1; }

mkdir -p "$LOGDIR"
say() { printf '\033[1;36m==> %s\033[0m\n' "$*"; }

# stc8d 在最前：它是 STC32/STC8A8K64D4 用的，命中率最高，
# 放第一个可以让我们已有的失败日志保持可比。
for proto in stc8d stc8g stc8; do
	printf '\n\033[1;33m########## 尝试协议 %s ##########\033[0m\n' "$proto"
	cat <<EOF
  端口 $PORT   校准 -t $TRIM_KHZ
  日志 $LOGDIR/$proto.log

  流程：回车后程序会一直等芯片应答，请在此期间给板子断电再上电。
  STC 的 BSL 只在上电复位时激活，所以每次尝试都需要重新上电。
EOF
	read -r -p "  按回车开始 $proto 尝试（Ctrl-C 退出）..." _ || exit 0

	set +e
	"$STCGAL" -P "$proto" -p "$PORT" -t "$TRIM_KHZ" "$HEX" \
		2>&1 | tee "$LOGDIR/$proto.log"
	rc=${PIPESTATUS[0]}
	set -e

	if [ "$rc" -eq 0 ]; then
		printf '\n\033[1;32m########## %s 成功 ##########\033[0m\n' "$proto"
		printf '  完整日志：%s/%s.log\n' "$LOGDIR" "$proto"
		printf '  把这个协议固化到 tools/flash-bootloader.sh 里：\n'
		printf "    PROTO=%s tools/flash-bootloader.sh\n\n" "$proto"
		exit 0
	fi

	printf '\n  %s 失败（退出码 %s）：%s\n' \
		"\033[1;31m$proto\033[0m" "$rc" "$(tail -1 "$LOGDIR/$proto.log")"
	# 握手就失败就没必要继续问上电；只在握手成功后失败才值得再试下一种
	if ! grep -q "Protocol detected" "$LOGDIR/$proto.log"; then
		printf '  连握手都没成功，停止本次扫描。\n'
		exit 1
	fi
done

cat <<EOF

  三种协议都在校准环节失败。

  已知：
    - 握手正常，状态包解析正常，型号识别为 AI8051U-34K64（magic 78B4）
    - bsl_pindetect_enabled=False，uart1_remap=False，ISP 通路无阻碍
    - 擦除/编程命令按上游逆向文档「apparently unchanged」
    - program_flash() 不依赖任何校准产物

  也就是说：擦除和编程这两步大概率是好的，缺的只是切高速波特率所必需的校准。
  慢速方案（保持 2400 波特率烧录，约 4KB 数据需要几十秒）可以绕开它。
  日志留在 $LOGDIR/
EOF
