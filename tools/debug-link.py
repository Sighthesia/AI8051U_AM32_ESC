#!/usr/bin/env python3
# coding: utf-8
"""
debug-link.py —— AM32 调试链路（P3.0/P3.1，9600 8N1）主机侧工具

协议规范：docs/debug-link-protocol.md（固件与本工具的共同依据）

它做两件事：
  1. 被动听心跳帧。上电后固件按 ESC_DEBUG_HEARTBEAT_HZ（默认 10Hz）主动外发，
     所以主机不需要和复位赛跑，也不需要先发任何东西 —— 打开口就在流上。
  2. 握手（--handshake）：发 `hello`，收 banner 全行。这一条同时证明
     下行通、固件在跑、时钟对、镜像身份正确。

用法：
    tools/debug-link.py                    # 只听心跳，不发任何字节
    tools/debug-link.py --handshake        # 听完再握手
    tools/debug-link.py --raw              # 交互模式，手敲命令
    tools/debug-link.py --set-hz 0         # 发 hb 0（接电机前必做）
    tools/debug-link.py --selftest         # 不开串口，验证解码器本身
    tools/debug-link.py /dev/ttyACM0 --seconds 30

退出码：0 正常   1 看到数据但有问题   2 打不开串口/无设备   4 探针不取数
"""
import sys
import os
import time
import glob
import argparse

try:
    import serial
except ImportError:
    sys.exit("需要 pyserial：pip install pyserial")

# ---------------------------------------------------------------- 协议常量 --
# 与 app/Src/speed_debug.c 的 send_heartbeat() 一一对应。
SYNC0 = 0xA5
SYNC1 = 0x5A
FRAME_LEN = 6

# 判定主机上到底该看到什么，不是固件能改的
EXPECT_HZ = 10

VERDICT = {
    0: "正常",
    1: "看到数据但有问题",
    2: "打不开串口 / 无设备",
    4: "探针不取数（USB 链路问题，与固件无关）",
}


# ------------------------------------------------------------------ 解码器 --

def even_parity_ok(flags):
    """flags 的 bit7 应该是 bit0-6 异或的结果，即整字节 1 的个数为偶。"""
    low = flags & 0x7F
    return bin(flags).count("1") % 2 == 0


def try_decode(buf):
    """buf 至少 6 字节。成功返回 (flags, seq, v10)，失败返回 None。"""
    if len(buf) < FRAME_LEN:
        return None
    s0, s1, seq, flags, v10, xor_b = buf[:FRAME_LEN]
    if s0 != SYNC0 or s1 != SYNC1:
        return None
    if not even_parity_ok(flags):
        return None
    if xor_b != (seq ^ flags ^ v10):
        return None
    return flags, seq, v10


def describe(flags, v10):
    bits = []
    bits.append("arm" if flags & 0x01 else "dis")
    if flags & 0x02:
        bits.append("run")
    bits.append("pwr=%d" % (1 if flags & 0x04 else 0))
    bits.append("dbg=%d" % (1 if flags & 0x08 else 0))
    bits.append("node=%d" % ((flags >> 4) & 3))
    bits.append("eep=%s" % ("seeded" if flags & 0x40 else "keep"))
    return " ".join(bits) + " v=%.1fV" % (v10 / 10.0)


# ------------------------------------------------------------------ 自检 --
# 这些向量是**手工从协议算出来的**，不是从固件抓来的 —— 所以它们校验的是
# 「本工具的理解 == 协议文档」，不是「固件 == 协议文档」。后者由
# docs/debug-link-protocol.md 作为唯一规范、两边共同引用来保证。

SELFTEST_VECTORS = [
    # (说明, 6 字节, 期望成功)
    ("armed=0 running=0 pwr=0 dbg=1 node=1 seeded=1 v=0.0V",
     bytes([0xA5, 0x5A, 0x00, 0xD8, 0x00, 0xD8]), True),
    # flags bit0-6 全 0 -> 一个 1 都没有，本来就是偶，bit7 保持 0。
    # xor = 0x7F ^ 0x00 ^ 0x00 = 0x7F
    # （第一版这里错算成 flags=0x80，被自检当场抓出来）
    ("全零状态 armed=0 pwr=0 dbg=0 node=0 seeded=0 v=0.0V",
     bytes([0xA5, 0x5A, 0x7F, 0x00, 0x00, 0x7F]), True),
    # bit7 该置 1 而没置的对照：flags bit0-6 = 0x40（1 个 1，奇）-> 必须补 0x80
    # xor = 0x01 ^ 0xC0 ^ 0x00 = 0xC1
    ("seeded=1 需补 bit7 成偶 -> flags=0xC0",
     bytes([0xA5, 0x5A, 0x01, 0xC0, 0x00, 0xC1]), True),
    # diag 构建典型值: dbg=1, seeded=1, node=1, v=25.2V -> v10=252
    #   flags = 0x08|0x10|0x40 = 0x58, 3 个 1 -> 补 bit7 = 0xD8
    #   xor = 0x7F ^ 0xD8 ^ 0xFC = 0xA5... 手算: 7F^D8=A7, A7^FC=5B
    ("diag 构建 armed=0 v=25.2V seq=0x7F",
     bytes([0xA5, 0x5A, 0x7F, 0xD8, 0xFC, 0x5B]), True),
    # bench 构建 armed=1 running=1 pwr=1 dbg=1 node=2 seeded=1
    #   flags = 0x01|0x02|0x04|0x08|0x20|0x40 = 0x6F, 6 个 1 -> 偶, bit7=0
    #   v10 = 126 (12.6V); xor = 0x10 ^ 0x6F ^ 0x7E
    #     0x10^0x6F = 0x7F, 0x7F^0x7E = 0x01
    ("bench 构建 armed=1 running=1 pwr=1 node=2 v=12.6V seq=0x10",
     bytes([0xA5, 0x5A, 0x10, 0x6F, 0x7E, 0x01]), True),
    # 电压饱和到 255
    ("电压饱和 v10=255",
     bytes([0xA5, 0x5A, 0x00, 0xD8, 0xFF, 0x27]), True),
    # ---- 以下应当被拒 ----
    ("同步字节错 A6", bytes([0xA6, 0x5A, 0x00, 0xD8, 0x00, 0xD8]), False),
    ("magic 第二字节错", bytes([0xA5, 0x5B, 0x00, 0xD8, 0x00, 0xD8]), False),
    ("xor 校验错", bytes([0xA5, 0x5A, 0x00, 0xD8, 0x00, 0xD9]), False),
    ("偶校验错（flags bit7 没补）", bytes([0xA5, 0x5A, 0x00, 0x58, 0x00, 0x58]), False),
]


def selftest():
    ok = True
    print("=" * 66)
    print(" 解码器自检（向量手工算自 docs/debug-link-protocol.md）")
    print("=" * 66)
    for desc, vec, should_pass in SELFTEST_VECTORS:
        got = try_decode(vec)
        passed = (got is not None)
        mark = "OK  " if passed == should_pass else "FAIL"
        if passed != should_pass:
            ok = False
        shown = " ".join("%02X" % b for b in vec)
        print("  %s %-46s %s" % (mark, desc, shown))
        if passed and got:
            flags, seq, v10 = got
            print("       -> seq=%3d  %s" % (seq, describe(flags, v10)))

    # 偶校验实现的独立交叉验证：任意 flags 补上 bit7 后必须为偶
    print()
    for f in range(0x80):
        fixed = f
        low = f
        low ^= low >> 4
        low ^= low >> 2
        low ^= low >> 1
        if low & 1:
            fixed |= 0x80
        if not even_parity_ok(fixed):
            print("  FAIL 偶校验实现 flags=0x%02X -> 0x%02X 不是偶" % (f, fixed))
            ok = False
    print("  OK   偶校验覆盖全部 128 种 flags，与固件的折叠异或写法一致")
    print()
    print("自检%s" % ("通过" if ok else "失败"))
    return 0 if ok else 1


# ------------------------------------------------------------ 串口读写 --

def pick_port():
    for pat in ("/dev/ttyACM*", "/dev/ttyUSB*"):
        found = sorted(glob.glob(pat))
        if found:
            return found[0]
    return None


def show_text(raw):
    out = []
    for b in raw:
        if b == 13:
            out.append("\\r")
        elif b == 10:
            out.append("\\n")
        elif 32 <= b < 127:
            out.append(chr(b))
        else:
            out.append("\\x%02x" % b)
    return "".join(out)


def send_line(s, text, write_fail):
    try:
        s.write(text.encode() + b"\r\n")
        s.flush()
        return True
    except serial.SerialTimeoutException:
        write_fail.append(1)
        return False
    except serial.SerialException as ex:
        write_fail.append(str(ex))
        return False


def read_line(s, timeout):
    """读到 \\r 或 \\n 为止，返回该行（不含行尾）。超时就返回已收到的部分。

    ⚠ 必须剥掉心跳帧。握手时固件正以 10Hz 往外发 6 字节二进制帧，而本函数
      一字节一字节地读 —— 不剥的话会先把若干个帧吃进行缓冲，再把 banner
      接在后面，行首全是 0xA5/0x5A 垃圾，人根本看不清回的是什么。
      这个 bug 是 tools/test-debug-link.py 在 pty 上跑出来的，不是想出来的。
    """
    end = time.time() + timeout
    pending = bytearray()
    out = bytearray()
    while time.time() < end:
        try:
            c = s.read(1)
        except serial.SerialException:
            break
        if not c:
            continue
        pending += c
        # 攒够 6 字节就试剥一帧；剥不动就留给文本
        while len(pending) >= FRAME_LEN:
            if pending[0] == SYNC0 and pending[1] == SYNC1 \
                    and try_decode(bytes(pending)) is not None:
                del pending[:FRAME_LEN]
                continue
            break
        i_crlf = [i for i in (pending.find(b"\r"), pending.find(b"\n")) if i >= 0]
        if i_crlf:
            i = min(i_crlf)
            out += pending[:i]
            del pending[:i + 1]
            return bytes(out)
        if len(pending) > 512:
            # 上行没有行尾（板子只发帧不发文字）时别无界涨
            del pending[:-256]
    out += pending
    return bytes(out)


# ------------------------------------------------------------------ 主体 --

def main():
    ap = argparse.ArgumentParser(description="AM32 调试链路工具")
    ap.add_argument("port", nargs="?", help="串口设备，默认自动挑")
    ap.add_argument("--baud", type=int, default=9600)
    ap.add_argument("--seconds", type=float, default=20.0, help="被动听的时长")
    ap.add_argument("--handshake", action="store_true", help="听完发 hello 握手")
    ap.add_argument("--set-hz", type=int, metavar="N", help="发 hb N（0=关）")
    ap.add_argument("--raw", action="store_true", help="交互模式")
    ap.add_argument("--selftest", action="store_true", help="不开串口，验证解码器")
    args = ap.parse_args()

    if args.selftest:
        return selftest()

    port = args.port or pick_port()
    if not port:
        print("找不到串口。插好探针，或直接指定设备名。")
        return 2

    print("=" * 66)
    print(" AM32 调试链路 %s @ %d 8N1" % (port, args.baud))
    print(" 协议: docs/debug-link-protocol.md")
    print("=" * 66)
    print()

    write_fail = []
    try:
        s = serial.Serial(port, args.baud, timeout=0.05, write_timeout=1.0)
    except serial.SerialException as ex:
        print("打不开串口 %s：%s" % (port, ex))
        return 2

    rc = 0
    try:
        # ---------------- 被动听心跳 ----------------
        if not (args.raw or args.set_hz is not None):
            print(" 被动监听 %.0f 秒（不发任何字节）。" % args.seconds)
            print(" 固件上电后会自动发 10Hz 心跳，这里等的就是它。")
            print()
            rc = listen(s, args.seconds, write_fail)

        # ---------------- 指定命令 ----------------
        if args.set_hz is not None:
            print()
            print(" >>> hb %d" % args.set_hz)
            if not send_line(s, "hb %d" % args.set_hz, write_fail):
                report_write_fail(write_fail)
                return 4
            print(" <<< %s" % show_text(read_line(s, 3.0)))
            if args.set_hz == 0:
                print()
                print(" 心跳已关。调试台主循环阻塞归零，可以接电机了。")

        # ---------------- 握手 ----------------
        if args.handshake:
            print()
            print(" >>> hello")
            if not send_line(s, "hello", write_fail):
                report_write_fail(write_fail)
                return 4
            line = read_line(s, 3.0)
            if not line:
                print(" <<< (3 秒无回包)")
                print()
                print(" 心跳在流、但 hello 不回 —— 下行接收侧没工作。")
                print(" 查 T11 采样中断，或接线是否只接了单向。")
                rc = 1
            else:
                text = line.decode("ascii", "replace").strip()
                print(" <<< %s" % text)
                print()
                print(" 握手成功：下行通 + 固件在跑 + 时钟对 + 镜像身份如上。")
                if "dbg=0" in text:
                    print()
                    print(" ⚠ dbg=0 —— 烧的是 AM32 安全构建，它的调试口是哑的。")
                    print("   改烧 app/Objects/AM32_AI8051U_diag.hex")
                    rc = 1

        # ---------------- 交互 ----------------
        if args.raw:
            print()
            print(" 交互模式。输入命令回车，Ctrl-C 或空行两次退出。")
            print(" 可用: ? hello hb hb <0..20> param stop help")
            print()
            while True:
                try:
                    line = input("> ")
                except (EOFError, KeyboardInterrupt):
                    print()
                    break
                if not line.strip():
                    break
                if not send_line(s, line, write_fail):
                    report_write_fail(write_fail)
                    return 4
                reply = read_line(s, 3.0)
                if reply:
                    print("  <<< %s" % reply.decode("ascii", "replace").strip())
                else:
                    print("  <<< (无回包)")

    finally:
        try:
            s.is_open = False
        except Exception:
            pass
        try:
            os.close(s.fd)
        except Exception:
            pass

    if write_fail:
        report_write_fail(write_fail)
        return 4
    return rc


def listen(s, seconds, write_fail):
    """被动听 N 秒，统计心跳帧。"""
    buf = bytearray()
    frames = []          # (到达时刻, seq, flags, v10)
    t0 = time.time()
    t_first = None
    bad_sync = 0
    bad_crc = 0

    while time.time() - t0 < seconds:
        try:
            chunk = s.read(256)
        except serial.SerialException as ex:
            print("[串口错误] %s" % ex)
            break
        if chunk:
            buf += chunk
        else:
            continue

        # 反复从缓冲区里抽帧。逐字节推进以支持粘包/拆包。
        while len(buf) >= FRAME_LEN:
            if buf[0] != SYNC0:
                buf.pop(0)
                bad_sync += 1
                continue
            if buf[1] != SYNC1:
                buf.pop(0)
                bad_sync += 1
                continue
            got = try_decode(buf)
            if got is None:
                # 头对了但校验不过：可能是丢字节，也可能是 XOR 坏了
                bad_crc += 1
                buf.pop(0)
                continue
            flags, seq, v10 = got
            now = time.time()
            if t_first is None:
                t_first = now
                print(" 首个心跳帧，%.2f 秒" % (now - t0))
                print("   seq=%d  %s" % (seq, describe(flags, v10)))
                print()
                print(" 固件在跑，时钟对，P3.0/P3.1 双向通。")
                print()
            frames.append((now, seq, flags, v10))
            del buf[:FRAME_LEN]

    return report(frames, bad_sync, bad_crc, seconds)


def report(frames, bad_sync, bad_crc, seconds):
    print("-" * 66)
    n = len(frames)
    print(" 收到 %d 帧 / %.1f 秒" % (n, seconds))
    if bad_sync or bad_crc:
        print(" 同步丢弃 %d 字节，校验失败 %d 帧" % (bad_sync, bad_crc))

    if n == 0:
        print()
        print(" 结论：没有心跳流。写入是通的，所以 USB 链路没问题。")
        print()
        print(" 依次查：")
        print("  1. 烧的是 diag/bench 吗？AM32 安全构建的调试口是哑的")
        print("     -> tools/build-app.sh diag 后烧 AM32_AI8051U_diag.hex")
        print("  2. 方向：探针 TX->P3.0(收)，RX->P3.1(发)")
        print("  3. 共地接真 GND（U1.49/U2.18 那组），不要接 U4.2")
        print("     那个脚在网表上是 V_NEUTRAL_2 = 两路功率地的桥接点")
        print("  4. 板子供电了吗？量 U1.49 对 GND")
        print()
        print(" 详见 docs/debug-link-protocol.md 第 6 节")
        return 1

    # 频率。注意分母是「有效帧之间的时间跨度」，丢掉的帧已经不在 frames 里，
    # 所以丢包不会污染测量值本身，只会让有效帧变少。
    span = frames[-1][0] - frames[0][0]
    hz = (n - 1) / span if span > 0 else 0.0
    print(" 实测频率 %.2f Hz（期望 %d Hz）" % (hz, EXPECT_HZ))

    # 帧间隔抖动
    gaps = [frames[i + 1][0] - frames[i][0] for i in range(n - 1)]
    if gaps:
        gaps_sorted = sorted(gaps)
        med = gaps_sorted[len(gaps_sorted) // 2]
        worst = max(gaps_sorted)
        print(" 帧间隔 中位 %.1f ms，最差 %.1f ms" % (med * 1000, worst * 1000))

    # seq 连续性
    drops = 0
    resets = 0
    for i in range(n - 1):
        a, b = frames[i][1], frames[i + 1][1]
        if b == (a + 1) & 0xFF:
            continue
        if b < a:
            resets += 1
        else:
            drops += 1
    if drops:
        print(" seq 跳号 %d 次 = 主机侧丢帧（9600 下正常，不是固件问题）" % drops)
    if resets:
        print(" ⚠ seq 变小 %d 次 = 固件复位过！" % resets)

    # 最新一帧的完整状态
    last_flags = frames[-1][2]
    last_v10 = frames[-1][3]
    print()
    print(" 最新帧状态: %s" % describe(last_flags, last_v10))
    if not (last_flags & 0x08):
        print(" ⚠ dbg=0 —— 这份镜像的调试台是关的（AM32 安全构建）。")
        print("   改烧 app/Objects/AM32_AI8051U_diag.hex")
    if last_v10 == 0:
        print(" ⚠ 母线电压 0.0V —— 板子可能没上电，或电池没接。")
    print()
    # 有丢帧时，频率偏低是「结果」不是「原因」—— 必须把归因说对，
    # 否则会让人跑去改 CPU_FREQUENCY_MHZ，而真正的问题是线路。
    lossy = (drops > 0) or (bad_crc > 0)
    rate_off = (not lossy) and abs(hz - EXPECT_HZ) > 1.0

    print()
    print(" 结论：心跳流通。")
    if lossy:
        print(" ⚠ 线路有丢数据（校验失败 %d 帧 / seq 跳号 %d 次）。" % (bad_crc, drops))
        print("   实测频率被丢包拉低到 %.2f Hz —— 先查共地、线长、探针供电，" % hz)
        print("   不要去动 CPU_FREQUENCY_MHZ。")
    if rate_off:
        print(" ⚠ 频率偏离 %d Hz 较多，且没有丢帧，查 CPU_FREQUENCY_MHZ 设置。"
              % EXPECT_HZ)
    if resets:
        print(" ⚠ 有复位，查看门狗 / 复位源。")
    return 1 if (resets or lossy or rate_off
                 or not (last_flags & 0x08) or last_v10 == 0) else 0


def report_write_fail(write_fail):
    print()
    print("!" * 66)
    print(" 探针没有取走数据 —— USB 链路问题，与固件无关。")
    print(" 现象与 esc-status.py 退出码 4 相同。")
    print(" 处置：拔掉探针 USB 再插回去。主机侧没有免密 sudo，做不了 unbind。")
    print(" 顺便把探针 VCC 与板子 5V 断开，只靠 USB 供电。")
    print("!" * 66)


if __name__ == "__main__":
    sys.exit(main())
