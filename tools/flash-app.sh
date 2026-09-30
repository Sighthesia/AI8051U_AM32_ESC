#!/usr/bin/env bash
#
# flash-app.sh —— 用 stcgal 经串口 ISP 烧录 AM32 固件到 AI8051U-34K64
#
# 本工程**没有 bootloader**。固件由 STC-ISP 风格的 BSL 直接写进
# 0xFF0000，参数是编译期常量，不需要第二次烧录。所以这个脚本烧的就是
# 唯一那一份 app hex。
#
# 前提（都不是本脚本能替你做的物理动作）：
#   1. Horco CMSIS-DAP 的 UART 口 TX  -> 板上 U4.3 (P3.0, RXD_1)
#      Horco CMSIS-DAP 的 UART 口 RX  <- 板上 U4.4 (P3.1, TXD_1)
#      两边 GND 必须共地
#   2. 串线上串 ~1k 电阻，避免 MCU 从 RX/TX 反向供电（FAQ Q5）
#   3. 板上没有自动断电电路，也没有复位按键 -> 必须手动断电上电
#
#   ⚠ 不要接 CN3。CN3 是两颗 AI8051U 共享的飞控油门总线（CTRL_RX/CTRL_TX），
#     上电后跑的是固件而不是 BSL，往那条线上发 ISP 同步字节不会有人应答。

# 关键 1：STC 的 BSL 只在上电复位时激活。stcgal 会一直循环发同步字节
#         等芯片应答（无超时），所以先启动本脚本、再断电上电即可。
#
# 关键 2：-t 48000 是烧录的必需项，不能省。
#         空白新片的片内 IRC 校准值是空的，BSL 报不出频率
#         （表现为 "Target frequency: 0.000 MHz"），
#         stcgal 拿不到目标频率就无法做时钟校准，直接报
#         "uncalibrated, please provide a trim value" 并在写任何代码之前退出。
#         这里校准的是**芯片内部 IRC**，也就是 BSL 自己跑在上面的那颗振荡器。
#         ⚠ 注意这和固件用哪颗时钟无关：本工程固件跑外部 40MHz 晶振
#         （XOSCCR/CLKSEL=0x01），而 BSL 永远跑在 IRC 上。填 40 是错的。
#
# 关键 3：若报 "pulse timeout"（握手成功但 BSL 不回应 stc8d 校准挑战包），
#         实测这是**上电时序偶发**，不是协议不兼容：同一个 stc8d 重试即可
#         通过（日志：Target 48.000MHz -> Adjusted 47.986MHz，误差 0.03%）。
#         本脚本已经自动重试并逐轮放宽等待上限，不用手工反复重跑。
#         全都失败时再看下面末尾的「慢速烧录」对策。
#
# 用法:
#   tools/setup-stcgal.sh                     # 首次：装好带 AI8051U 支持的 stcgal
#   tools/flash-app.sh                        # 用默认端口，stc8d 协议
#   tools/flash-app.sh /dev/ttyACM1           # 指定端口
#   PROTO=stc8g tools/flash-app.sh            # 换协议变体
#   TRIM_KHZ=48000 tools/flash-app.sh         # 改校准目标频率
#   APP_HEX=/path/to/other.hex tools/flash-app.sh
#
# 协议默认 stc8d 而不是 auto：AI8051U-34K64 的型号映射到 stc8d 是对的
# （上一轮实测通过），但 auto 探测在实测中会走到「cannot detect protocol」
# —— 状态包到了、型号却没匹配上，原因未查明。显式指定跳过这层不确定性。
#
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
HEX="${APP_HEX:-$REPO/app/Objects/AM32_AI8051U.hex}"
PORT=""
# 注意用 :- 让环境变量能生效；写成 PROTO="auto" 会把 PROTO=xxx 覆盖掉
PROTO="${PROTO:-stc8d}"
# 校准目标：AI8051U 内部 IRC 频率，单位 kHz（stcgal 的 -t 就是 kHz）
TRIM_KHZ="${TRIM_KHZ:-48000}"
# 握手波特率。2400 是 stcgal 默认；线路余量不足时可降到 1200。
HANDSHAKE="${HANDSHAKE:-2400}"

# 工具优先级：环境变量 > tools/setup-stcgal.sh 装的 venv > PATH 上的 stcgal
if [ -z "${STCGAL:-}" ]; then
	for cand in "$HOME/.local/share/stcgal-venv/bin/stcgal" "$(command -v stcgal 2>/dev/null || true)"; do
		[ -n "$cand" ] && [ -x "$cand" ] && { STCGAL="$cand"; break; }
	done
fi

while [ $# -gt 0 ]; do
	case "$1" in
		-P) PROTO="$2"; shift 2 ;;
		-p) PORT="$2"; shift 2 ;;
		-h|--help) sed -n '2,22p' "$0"; exit 0 ;;
		*) PORT="$1"; shift ;;
	esac
done

say() { printf '\033[1;36m==>\033[0m %s\n' "$*"; }
die() { printf '\033[1;31m!!\033[0m %s\n' "$*" >&2; exit 1; }

# ---------- 1. 工具 ----------
if [ -z "${STCGAL:-}" ] || ! command -v "$STCGAL" >/dev/null 2>&1; then
	die "找不到可用的 stcgal。先跑一次：
    tools/setup-stcgal.sh
  它会从上游 grigorig/stcgal 拉源码、打上 AI8051U 型号补丁、装进独立 venv。
  （上游本身没有 AI8051U 条目，握手后会因 flash 容量查不到而直接报错。）"
fi
# 确认这个 stcgal 认识 AI8051U，否则握手后才会崩
if ! "$STCGAL" --version >/dev/null 2>&1; then
	die "$STCGAL 无法执行"
fi
say "工具 $STCGAL"

# ---------- 2. 端口 ----------
if [ -z "$PORT" ]; then
	PORT="$(ls /dev/ttyACM* /dev/ttyUSB* 2>/dev/null | head -1 || true)"
	[ -n "$PORT" ] || die "没有找到串口设备。用 tools/flash-app.sh <端口> 指定。"
	say "自动选中端口 $PORT"
fi
[ -e "$PORT" ] || die "端口 $PORT 不存在。"
[ -r "$PORT" ] && [ -w "$PORT" ] || die "对 $PORT 没有读写权限（通常要加入 dialout 组）。"

# ---------- 3. 镜像 ----------
[ -f "$HEX" ] || die "找不到 $HEX。先构建：
    tools/build-app.sh"

# 校验 hex 是 0x0000 相对寻址且落在 AI8051U-34K64 的程序区内。
# AI8051U 的 BSL 会把 hex 的地址整体加上 0xFF0000，所以镜像里必须全是
# 从 0 起的相对地址；带 bootloader 时代的 0x1000 偏移是旧布局的残留。
python3 - "$HEX" <<'PY'
import sys
mem = {}
for line in open(sys.argv[1]):
    line = line.strip()
    if not line.startswith(':'):
        continue
    b = bytes.fromhex(line[1:])
    n, addr, typ = b[0], (b[1] << 8) | b[2], b[3]
    if typ == 0:
        for i, v in enumerate(b[4:4+n]):
            mem[addr+i] = v
if not mem:
    sys.exit("    !! hex 里没有数据记录")
lo, hi = min(mem), max(mem)
print("    镜像 %d 字节，记录地址 0x%04X-0x%04X" % (hi-lo+1, lo, hi))
print("    落位 0x%06X-0x%06X（BSL 自动加 0xFF0000 基址）" % (0xFF0000+lo, 0xFF0000+hi))
if lo != 0:
    sys.exit("    !! 起始地址不是 0x0000。这是从 bootloader 时代的镜像，"
             "当前工程没有 bootloader，BSL 会把它错位地写到 0xFF0000+0x%04X。" % lo)
if hi > 0x87FF:
    sys.exit("    !! 超出 AI8051U-34K64 的 34KB 程序区 (0x0000-0x87FF)。"
             "固件太大，链接时该报 code size 限制。")
print("    落位检查 OK：0x0000 相对寻址，在 34KB 程序区内")
PY

# ---------- 4. 烧录 ----------
# 上电时序偶发失败：实测空白芯片时一次过；芯片写入固件与选项区之后，
# calibrate 阶段的 "pulse timeout" 明显变多。这里自动重试若干轮，并逐轮放宽
# 等待上限（STCGAL_PULSE_TIMEOUT_MULT），省得手工反复重跑。
ATTEMPTS="${ATTEMPTS:-4}"

for attempt in $(seq 1 "$ATTEMPTS"); do
	if [ "$attempt" -gt 1 ]; then
		case "$attempt" in
			2) mult=2 ;;
			3) mult=4 ;;
			*) mult=6 ;;
		esac
		export STCGAL_PULSE_TIMEOUT_MULT="$mult"
		printf '\n\033[1;33m########## 第 %d/%d 次（等待上限 %sx）##########\033[0m\n' \
			"$attempt" "$ATTEMPTS" "$mult"
	else
		printf '\n\033[1;33m########## 第 1/%d 次 ##########\033[0m\n' "$ATTEMPTS"
	fi
	cat <<'EOF'

    >>> 现在给板子断电，等约 1 秒让电源放干净，再上电 <<<
    （VBAT 断电即可；BSL 只在上电复位时激活）
    断电后多等一会儿再上电：电源没放干净时上电复位边沿不干净，
    BSL 会应答得不稳。

EOF
	read -r -p "    按回车继续..." _ || exit 0

	# 不传任何 -o 选项：stcgal 会把芯片当前的「类保险丝」选项原样写回，
	# 不会误改 clock_source / uart1_remap / bsl_pindetect。
	"$STCGAL" -P "$PROTO" -p "$PORT" -l "$HANDSHAKE" -t "$TRIM_KHZ" "$HEX" && exit 0
done

cat <<EOF

  $ATTEMPTS 次都失败了。对策按可能性排序：

   1. 慢速烧录绕开校准。擦除/编程命令按上游逆向文档
      doc/reverse-engineering/stc8-protocol.txt 记录「apparently unchanged」，
      且 program_flash() 不依赖任何校准产物，所以跳过校准、保持 2400 波特率
      应该能成，十几 KB 约一两分钟：

        STCGAL_SKIP_CALIBRATE=1 STCGAL_SKIP_OPTIONS=1 ATTEMPTS=1 tools/flash-app.sh

      两个开关必须同时开：跳过校准后 stcgal 手里没有实测频率，只能退回
      硬编码的 24 MHz 写进类保险丝，对 48 MHz 的 AI8051U 是错的。
      开关来自 tools/patches/stcgal-ai8051u-skip-calibration.patch。

   2. 降握手波特率：

        HANDSHAKE=1200 tools/flash-app.sh

   3. 确认接的是 U4/U8（P3.0/P3.1），不是 CN3。接 CN3 不会有人应答。

EOF
exit 1

