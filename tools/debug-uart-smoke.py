#!/usr/bin/env python3
"""One-shot debug-console smoke test (UART1 on P1.6/P1.7, 115200 8N1).

⚠⚠ 2026-10-04: the firmware is now **reply-only**.  It sends nothing at all
   until the host sends something.  Listening by itself is therefore
   *expected to be silent* — that is no longer a symptom of anything.
   The test below sends ``@1 ping`` and expects ``PONG ...``.

Why the change: CN3's TX is ORed through a BAT54 diode across two MCUs, so
any byte a board emits on its own collides with the other board's byte and
the host reads unresolvable garbage.  Addressing with ``@1`` makes the reply
come from exactly one MCU.

Two independent questions, answered by the two phases:

1. Is the device listening?  ``@1 ping`` -> ``PONG node=1 ...`` proves the
   RX path works and the board is alive.
2. Is the device talking?  the same ``PONG`` proves the TX path (P1.7) is
   actually driving the wire.

⚠ 2026-10-03: this is the **control bus**, shared with the flight
   controller's KISS frames.  Plug into CN3 (P1.6/P1.7), NOT into U4/U8 —
   those are the ISP pins P3.0/P3.1, which the firmware no longer drives.
   ⚠ Both MCUs answer on the same wire if you send a *bare* command with no
     ``@n`` prefix.  The default ``@1 ping`` below avoids that.

Usage:
    python3 tools/debug-uart-smoke.py /dev/ttyACM0
    python3 tools/debug-uart-smoke.py /dev/ttyACM0 --listen 5
"""

import argparse
import sys
import time


def open_port(path, baud):
    try:
        import serial
    except ImportError:
        print("需要 pyserial：python3 -m pip install pyserial", file=sys.stderr)
        raise SystemExit(2)
    try:
        return serial.Serial(path, baud, timeout=0.1, write_timeout=2.0)
    except Exception as exc:
        print("打不开 %s: %s" % (path, exc), file=sys.stderr)
        raise SystemExit(2)


def drain(port, seconds):
    end = time.time() + seconds
    buf = b""
    while time.time() < end:
        chunk = port.read(256)
        if chunk:
            buf += chunk
    return buf


def show_hex(buf, limit=96):
    """Raw bytes as hex.

    Needed because a wrong baud rate and two MCUs talking at once look the
    same in ASCII: both produce arbitrary bit patterns.  ``0xFF`` is all-mark
    (idle), so a byte of ``0xFF`` means the receiver never saw a valid start
    bit at all.  ``0x3F`` is '?' with the stop bit at 0, i.e. a framing error.
    Neither can be produced by a healthy 8N1 link.
    """
    clipped = buf[:limit]
    text = " ".join("%02X" % b for b in clipped)
    if len(buf) > limit:
        text += " …(共 %d 字节)" % len(buf)
    return text


def show_ascii(buf, limit=96):
    clipped = buf[:limit]
    text = "".join(chr(b) if 0x20 <= b <= 0x7E else "<%02X>" % b for b in clipped)
    if len(buf) > limit:
        text += " …(共 %d 字节)" % len(buf)
    return text


def kiss_crc8(buf):
    """Match app/Src/functions.c:get_crc8() (poly 0x07, init 0)."""
    crc = 0
    for value in buf:
        crc ^= value
        for _ in range(8):
            crc = (0x07 ^ ((crc << 1) & 0xFF)) if (crc & 0x80) else ((crc << 1) & 0xFF)
    return crc


def make_kiss_frame(counter):
    """Build the 9-byte FC->ESC frame consumed by esc_serial.c.

    A non-zero eRPM byte keeps the firmware from applying its all-zero-field
    stop fallback, while throttle zero keeps this diagnostic motor-safe.
    """
    frame = bytearray((0x0F, 0x01, 0x00, 0x00, 0x00, 0x00,
                       counter & 0xFF, counter & 0xFF))
    frame.append(kiss_crc8(frame))
    return bytes(frame)


def kiss_keepalive(port, node, seconds, baud):
    """Keep signaltimeout cleared while polling the reply-only console."""
    end = time.monotonic() + seconds
    next_kiss = time.monotonic()
    next_ping = time.monotonic()
    counter = 0
    received = bytearray()
    pings = 0

    print("[kiss] 持续发送合法 KISS 帧 %.1fs，油门=0，节点=@%d，波特率=%d …"
          % (seconds, node, baud), flush=True)
    while time.monotonic() < end:
        now = time.monotonic()
        if now >= next_kiss:
            port.write(make_kiss_frame(counter))
            counter = (counter + 1) & 0xFF
            next_kiss = now + 0.02
        if now >= next_ping:
            port.write(("@%d ping\r\n" % node).encode("ascii"))
            port.flush()
            pings += 1
            next_ping = now + 0.5
        chunk = port.read(256)
        if chunk:
            received += chunk

    port.flush()
    received += drain(port, 0.5)
    text = show_ascii(received, 512)
    print("[kiss] 已发 KISS=%d 帧、ping=%d 次，收到=%d 字节"
          % (counter, pings, len(received)), flush=True)
    if received:
        print("    ← %s" % text, flush=True)
    else:
        print("    ← 静默", flush=True)
    return received


def sweep(port, rates, seconds, label):
    """Send ``@1 ping`` at each rate and report the reply.

    ⚠ Since the firmware became reply-only, listening alone can no longer
    tell "wrong baud rate" from "two MCUs colliding" — a silent line is the
    correct behaviour at *every* rate.  So we must send something and look
    for printable ASCII in the reply.
    """
    print("[%s] 波特率扫描，每个发一行 @1 ping 再听 %.1fs …" % (label, seconds),
          flush=True)
    for rate in rates:
        port.baudrate = rate
        port.reset_input_buffer()
        try:
            port.write(b"@1 ping\r\n")
            port.flush()
        except Exception as exc:
            print("    %6d : 写入失败 %s" % (rate, exc), flush=True)
            continue
        buf = drain(port, seconds)
        if not buf:
            print("    %6d : (静默 — 没收到 PONG)" % rate, flush=True)
            continue
        printable = sum(1 for b in buf if 0x20 <= b <= 0x7E)
        ratio = 100.0 * printable / len(buf)
        print("    %6d : %4d 字节, 可打印 %5.1f%%  |  %s"
              % (rate, len(buf), ratio, show_ascii(buf, 64)), flush=True)


def main():
    parser = argparse.ArgumentParser(description="AM32 debug UART smoke test")
    parser.add_argument("port")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--listen", type=float, default=3.0,
                        help="只听不发，等待秒数")
    parser.add_argument("--send", default="@1 ping",
                        help="要发的一行，默认 `@1 ping`（应答式固件只对"
                             "命令回话；带 @1 才不会被另一颗 MCU 叠加污染）")
    parser.add_argument("--baud-probe", action="store_true",
                        help="额外在 9600/19200 上各听 1.5s，排除波特率写错")
    parser.add_argument("--sweep", action="store_true",
                        help="只听不发，在一串波特率上各听 --sweep-seconds 秒，"
                             "按「可打印字节占比」判断波特率对不对")
    parser.add_argument("--sweep-seconds", type=float, default=2.0,
                        help="扫描时每个速率听多久，默认 2s")
    parser.add_argument("--hex", action="store_true",
                        help="按十六进制打印收到的原始字节（波特率不对或两颗 MCU "
                             "撞车时，ASCII 打印分不出来，必须看原始字节）")
    parser.add_argument("--send-hex", default=None,
                        help="跳过 ASCII 握手，直接发这串十六进制字节并回显收到什么。"
                             "调试被二极管或撞成乱码时，用它验证**接收**方向"
                             "是否还通 —— 例如 4031('@1') 0A")
    parser.add_argument("--kiss-keepalive", action="store_true",
                        help="持续发送合法的 FC KISS 帧（油门=0），同时周期性发送 @n ping；"
                             "用于排除 1.5s 软件复位干扰")
    parser.add_argument("--kiss-seconds", type=float, default=8.0,
                        help="--kiss-keepalive 持续时间，默认 8 秒")
    parser.add_argument("--node", type=int, choices=(1, 2), default=1,
                        help="--kiss-keepalive 的目标节点，默认 1")
    args = parser.parse_args()

    port = open_port(args.port, args.baud)
    try:
        if args.sweep:
            sweep(port, (2400, 4800, 9600, 19200, 38400, 57600, 115200, 230400),
                  args.sweep_seconds, "sweep")
            return 0

        if args.kiss_keepalive:
            kiss_keepalive(port, args.node, args.kiss_seconds, args.baud)
            return 0

        if args.send_hex is not None:
            # A hex injection bypasses the ASCII line parser entirely, so it
            # answers "is the RX path alive at all" even when every reply is
            # garbled by two MCUs talking over each other.
            payload = bytes.fromhex(args.send_hex.replace(" ", ""))
            print("[1] 只听 %0.1fs …" % args.listen, flush=True)
            buf = drain(port, args.listen)
            print("    ← %s" % (show_hex(buf) if args.hex else show_ascii(buf)),
                  flush=True)
            print("[2] 发 %s …" % args.send_hex, flush=True)
            port.write(payload)
            port.flush()
            buf = drain(port, 3.0)
            print("    ← %s" % (show_hex(buf) if args.hex else show_ascii(buf)),
                  flush=True)
            print("", flush=True)
            print("判读:", flush=True)
            print("  收到 OK console=N saved → 接收方向通，独占已生效，"
                  "之后信标只会有一份", flush=True)
            print("  完全没回音              → 接收方向不通，查 P1.6 接线 / "
                  "RX-TX 是否接反 / GND 是否共地", flush=True)
            return 0

        print("[1] 只听 %0.1fs …" % args.listen, flush=True)
        first = drain(port, args.listen)
        if first:
            for line in first.split(b"\r\n"):
                if line.strip():
                    print("    <- %s" % line.decode("ascii", "replace"), flush=True)
        else:
            print("    (静默 — **这是正常的**。应答式固件在没收到请求时不"
                  "发一个字节；请看第 2 步)", flush=True)
        if args.hex and first:
            print("    hex: %s" % show_hex(first), flush=True)

        print("[2] 发一行 %r，等回握手 …" % args.send, flush=True)
        try:
            port.write((args.send + "\r\n").encode("ascii"))
            port.flush()
        except Exception as exc:
            print("    写入失败: %s" % exc, flush=True)
        reply = drain(port, 3.0)
        for line in reply.split(b"\r\n"):
            if line.strip():
                print("    <- %s" % line.decode("ascii", "replace"), flush=True)

        if args.baud_probe:
            for rate in (9600, 19200):
                print("[3] 换 %d 听 1.5s …" % rate, flush=True)
                port.baudrate = rate
                port.reset_input_buffer()
                other = drain(port, 1.5)
                if other:
                    for line in other.split(b"\r\n"):
                        if line.strip():
                            print("    <- %s" % line.decode("ascii", "replace"), flush=True)
                else:
                    print("    (静默)", flush=True)
    finally:
        try:
            port.close()
        except Exception:
            pass

    print("", flush=True)
    print("判读（2026-10-04 起固件是**应答式**：没收到请求就不发一个字节）:",
          flush=True)
    print("  第 1 步静默                → 正常，不是故障。用第 2 步判断。",
          flush=True)
    print("  PONG node=… fw=… clk=…     → 双向都通：RX 收到并解析了命令，"
          "TX 在驱动 P1.7。", flush=True)
    print("  HS … echo=ping            → 握手也回来了，说明回显一致。",
          flush=True)
    print("  只有 HS、没有 PONG        → 收到了命令但没走到 ping 分支，"
          "查命令拼写（不区分大小写，必须是 4 个字符 ping）。", flush=True)
    print("  完全没回音                → 接收方向不通：查 P1.6 接线"
          "（RX 经 R1 100Ω 到 CN3.2）/ RX-TX 接反 / GND 没共地；", flush=True)
    print("                            也可能是固件没跑、波特率错、"
          "或探针 VCOM 没接到 P1.7。", flush=True)
    print("                            还可能是晶振没起振"
          "（configSystemClock 会停住不进主循环）。", flush=True)
    print("  trace=2345678             → 启动轨迹走完了（@1 status）。", flush=True)
    print("  trace=2345.. / ........   → 卡在那一步（@1 status）。", flush=True)
    print("  rst=1 armed-timeout …     → 上一次软复位的记录（@1 status）。", flush=True)
    print("  rst=0                     → 本次上电还没软复位过；"
          "若板子明明在周期性重启，说明 XRAM 没跨软复位保留。", flush=True)
    print("  跑的是 uart=HW1 带 P3.0/P3.1 的镜像 → build-uart-bringup.sh 产物"
          "（那个镜像**故意**主动开口）。", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
