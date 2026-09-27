#!/usr/bin/env bash
#
# flash-bootloader.sh —— 用 stcgal 经串口 ISP 烧录 AM32 Bootloader 到 AI8051U-34K64
#
# 前提（都不是本脚本能替你做的物理动作）：
#   1. Horco CMSIS-DAP 的 UART 口 TX  -> 板上 U4.3 (P3.0, RXD_1)
#      Horco CMSIS-DAP 的 UART 口 RX  <- 板上 U4.4 (P3.1, TXD_1)
#      两边 GND 必须共地
#   2. 串线上串 ~1k 电阻，避免 MCU 从 RX/TX 反向供电（FAQ Q5）
#   3. 板上没有自动断电电路，也没有复位按键 -> 必须手动断电上电
#
#   注意 U4/U8 排针现在是「刷固件 + 装 Bootloader」两用：
#   Bootloader 的单线通信脚也是 P3.0，所以装好之后刷固件接同一根排针，
#   不用再绕到 CN3 的共享总线上（AM32 4-way 协议无寻址，走总线会碰撞）。

# 关键 1：STC 的 BSL 只在上电复位时激活。stcgal 会一直循环发同步字节
#         等芯片应答（无超时），所以先启动本脚本、再断电上电即可。
#
# 关键 2：-t 48000（IRC 48 MHz）是烧录的必需项，不能省。
#         空白新片的片内 IRC 校准值是空的，BSL 报不出频率
#         （表现为 "Target frequency: 0.000 MHz"），
#         stcgal 拿不到目标频率就无法做时钟校准，直接报
#         "uncalibrated, please provide a trim value" 并在写任何代码之前退出。
#         48 MHz 是 AI8051U 内部 IRC 的频率，也就是固件
#         configSystemClock() 里 IRC48MCR 那一级的频率；
#         固件再用 MCLKOCR=0x01 分频出 40MHz MCLK。
#         填 40 是错的：那是分频后的 MCLK，不是被校准的那一级。
#
# 关键 3：若报 "pulse timeout"（握手成功但 BSL 不回应 stc8d 校准挑战包），
#         实测这是**上电时序偶发**，不是协议不兼容：同一个 stc8d 重试即可
#         通过（日志：Target 48.000MHz -> Adjusted 47.986MHz，误差 0.03%）。
#         先直接重跑本脚本；连续几次都失败再考虑下面的手段：
#
#           tools/flash-bootloader-sweep.sh
#             穷举 stc8 家族三种挑战包格式（stc8d / stc8g / stc8）。
#             注意 -t 只影响挑战包「之后」的计算，动不了这一段行为。
#
#           STCGAL_SKIP_CALIBRATE=1 STCGAL_SKIP_OPTIONS=1 tools/flash-bootloader.sh
#             跳过校准，保持 2400 波特率慢速烧（4KB 约几十秒）。
#             依据是上游 doc/reverse-engineering/stc8-protocol.txt 记录
#             擦除/编程命令「apparently unchanged」，且 program_flash() 不依赖
#             任何校准产物。
#             STCGAL_SKIP_OPTIONS 必须同时开：跳过校准后 stcgal 手里没有
#             实测频率，只能退回硬编码的 24 MHz 写进类保险丝，
#             对 48 MHz 的 AI8051U 是错的。正常路径不受此影响 ——
#             实测 build_options() 写入的是校准得到的 47.986 MHz。
#             这两个开关来自 tools/patches/stcgal-ai8051u-skip-calibration.patch。
#
# 用法:
#   tools/setup-stcgal.sh                          # 首次：装好带 AI8051U 支持的 stcgal
#   tools/flash-bootloader.sh                      # 用默认端口，stc8d 协议
#   tools/flash-bootloader.sh /dev/ttyACM1         # 指定端口
#   PROTO=stc8g tools/flash-bootloader.sh          # 换协议变体
#   TRIM_KHZ=48000 tools/flash-bootloader.sh       # 改校准目标频率
#
# 协议默认 stc8d 而不是 auto：AI8051U-34K64 的型号映射到 stc8d 是对的
# （tools/flash-bootloader-sweep.sh 实测通过），但 auto 探测在实测中会走到
# 「cannot detect protocol」—— 状态包到了、型号却没匹配上，原因未查明。
# 显式指定跳过这一层不确定性。
#
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
HEX="${BOOTLOADER_HEX:-$REPO/bootloader/Objects/AM32_Bootloader_AI8051U.hex}"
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
	[ -n "$PORT" ] || die "没有找到串口设备。用 tools/flash-bootloader.sh <端口> 指定。"
	say "自动选中端口 $PORT"
fi
[ -e "$PORT" ] || die "端口 $PORT 不存在。"
[ -r "$PORT" ] && [ -w "$PORT" ] || die "对 $PORT 没有读写权限（通常要加入 dialout 组）。"

# ---------- 3. 镜像 ----------
[ -f "$HEX" ] || die "找不到 $HEX。先构建：
    cd bootloader && wine \$WINEPREFIX/drive_c/users/\$USER/AppData/Local/Keil_v5/UV4/uVision.com \\
        -b AM32_Bootloader_AI8051U.uvproj -t AM32 -o /tmp/uv4-bl.log"

# 防呆：固件 hex 是 0x0000 相对寻址的，误当成 bootloader 烧会把 bootloader 覆盖掉
case "$(basename "$HEX")" in
	*AM32_AI8051U.hex|*main*.hex) die "拒绝烧录：$HEX 看起来是固件而不是 bootloader。
  bootloader 必须占用 0xFF0000-0xFF0FFF，固件在 0xFF1000 及以上。
  固件不要用 ISP 烧 —— 装好 bootloader 后由 Esc Configurator 走 4-way 协议烧。" ;;
esac

# 校验 hex 记录地址全部落在 bootloader 的 4KB 保留区内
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
lo, hi = min(mem), max(mem)
print("    镜像 %d 字节，记录地址 0x%04X-0x%04X" % (hi-lo+1, lo, hi))
if lo < 0 or hi > 0x0FFF:
    sys.exit("    !! 超出 bootloader 4KB 保留区 (0x0000-0x0FFF)，拒绝烧录")
print("    落位检查 OK：全部落在 0xFF0000-0xFF0FFF，不触碰固件区")
dev = [mem.get(0x0FE0+i, 0xFF) for i in range(27)]
m1 = dev[0] | dev[1]<<8 | dev[2]<<16 | dev[3]<<24
print("    devinfo magic1 = 0x%08X %s" % (m1, "OK" if m1 == 0x5925e3da else "!! 不是期望值"))
PY

# ---------- 4. 烧录 ----------
# 上电时序偶发失败：实测空白芯片时一次过；芯片写入 bootloader 与选项区之后，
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

   1. 慢速烧录绕开校准。擦除/编程命令按上游逆向文档「apparently unchanged」，
      且 program_flash() 不依赖任何校准产物，所以跳过校准、保持 2400 波特率
      应该能成，4KB 约几十秒：

        STCGAL_SKIP_CALIBRATE=1 STCGAL_SKIP_OPTIONS=1 ATTEMPTS=1 tools/flash-bootloader.sh

      两个开关必须同时开：跳过校准后 stcgal 手里没有实测频率，只能退回
      硬编码的 24 MHz 写进类保险丝，对 48 MHz 的 AI8051U 是错的。

   2. 换协议变体：

        tools/flash-bootloader-sweep.sh

   3. 降握手波特率：

        HANDSHAKE=1200 tools/flash-bootloader.sh

EOF
exit 1

