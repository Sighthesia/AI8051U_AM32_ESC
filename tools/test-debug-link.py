#!/usr/bin/env python3
# coding: utf-8
"""
test-debug-link.py —— 用伪终端模拟板子，端到端验证 tools/debug-link.py

为什么需要它：debug-link.py 的判读逻辑（帧同步、seq 连续性、频率测量、
握手）是纯逻辑，不该等到接了板子才发现写错了。这里在 pty 上放一个「假板子」，
按协议持续发心跳、回命令，然后跑真正的 debug-link.py，核对它的输出与退出码。

覆盖场景：
  A 正常 10Hz 心跳 + 握手成功
  B 心跳频率不对（2Hz）—— 应被报为频率偏离
  C 帧里有坏校验 —— 应被丢弃并计数
  D seq 回退（模拟固件复位）—— 应被报为复位
  E 母线 0V —— 应提示可能没上电
  F 烧的是 safe 镜像（dbg=0）—— 应提示换 diag 镜像
  G 无任何数据 —— 应给出可执行的排查清单
  H 探针不取数（写超时）—— 应报退出码 4 并明说与固件无关

用法：python3 tools/test-debug-link.py
"""
import os
import pty
import sys
import termios
import tty
import time
import select
import signal
import subprocess
import threading

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "debug-link.py")

SYNC0, SYNC1 = 0xA5, 0x5A
BAUD = 9600
BIT_S = 10.0 / BAUD          # 一字节 10 位
FRAME_S = 6 * BIT_S

BANNER = ("AM32 v2.21 dbg=1 pwr=0 node=1 hb=10 | eep seeded "
          "in=3 pwm=24 kv=1620 poles=14 tmax=255 imax=0\r\n")


def even_parity(flags):
    low = flags & 0x7F
    low ^= low >> 4
    low ^= low >> 2
    low ^= low >> 1
    if low & 1:
        flags |= 0x80
    return flags


def make_frame(seq, flags, v10):
    flags = even_parity(flags)
    return bytes([SYNC0, SYNC1, seq & 0xFF, flags, v10 & 0xFF,
                  (seq & 0xFF) ^ flags ^ (v10 & 0xFF)])


class FakeBoard(threading.Thread):
    """在 pty 主端上扮演板子。模式由构造参数决定。"""

    def __init__(self, master, hz=10.0, corrupt_every=0, reset_at=None,
                 v10=0, dbg=1, answer=True, stall_writes=False):
        threading.Thread.__init__(self)
        self.daemon = True
        self.master = master
        self.hz = hz
        self.corrupt_every = corrupt_every
        self.reset_at = reset_at
        self.v10 = v10
        self.dbg = dbg
        self.answer = answer
        self.stall_writes = stall_writes
        self.seq = 0
        self.stop_flag = False
        self.rx = b""

    def run(self):
        t0 = time.time()
        n = 0
        next_frame = 0.0
        while not self.stop_flag:
            now = time.time() - t0
            if self.hz > 0 and now >= next_frame:
                if self.reset_at is not None and n == self.reset_at:
                    self.seq = 0            # 模拟固件复位
                frame = make_frame(self.seq, 0x08 if self.dbg else 0x00,
                                   self.v10)
                if self.corrupt_every and n % self.corrupt_every == 0:
                    # 破坏 xor，主机应当丢帧并计数
                    frame = frame[:5] + bytes([frame[5] ^ 0xFF])
                try:
                    os.write(self.master, frame)
                except OSError:
                    return
                self.seq = (self.seq + 1) & 0xFF
                n += 1
                next_frame += 1.0 / self.hz
                continue
            # 服务下行
            r, _, _ = select.select([self.master], [], [], 0.005)
            if r:
                try:
                    data = os.read(self.master, 64)
                except OSError:
                    return
                if data:
                    self.rx += data
                    while b"\n" in self.rx or b"\r" in self.rx:
                        idx = min(i for i in (self.rx.find(b"\n"),
                                              self.rx.find(b"\r")) if i >= 0)
                        line = self.rx[:idx].decode("ascii", "replace").strip()
                        self.rx = self.rx[idx + 1:]
                        self.reply(line)

    def reply(self, line):
        if not line or not self.answer:
            return
        out = None
        if line == "hello":
            out = BANNER.replace("dbg=1", "dbg=%d" % self.dbg)
        elif line == "?":
            out = "arm=0 flt=0 run=0 rpm=0 v%.1f\r\n" % (self.v10 / 10.0)
        elif line == "hb":
            out = "hb=%d\r\n" % (int(self.hz) if self.hz else 0)
        elif line == "hb 0":
            out = "hb off\r\n"
        elif line == "help":
            out = "? hello hb stop spin param addr help\r\n"
        else:
            out = "? \r\n"
        if out:
            try:
                os.write(self.master, out.encode())
            except OSError:
                pass


def run_case(name, argv, board_kw, seconds, expect_rc=None, must_contain=(),
             must_not_contain=(), close_master=False):
    master, slave = pty.openpty()
    slave_name = os.ttyname(slave)
    # ⚠ 必须先把 slave 置 raw。pty 的行规程默认开着 ECON/ECHO，不关的话
    #   板子写进主端的每个帧都会被行规程回显回主端 —— 板子于是收到自己发的
    #   帧，下行解析全乱。这个坑和固件无关，纯属 pty 默认行为。
    try:
        attrs = termios.tcgetattr(slave)
        tty.setraw(slave, termios.TCSANOW)
        _ = attrs
    except Exception:
        pass
    board = None
    if close_master:
        # 模拟探针挂死：主端关掉，工具往 slave 写会拿到 EIO
        try:
            os.close(master)
        except OSError:
            pass
        master = None
        board = None
    else:
        board = FakeBoard(master, **board_kw)
        board.start()
        time.sleep(0.25)      # 让板子先稳住

    cmd = [sys.executable, "-u", TOOL, slave_name] + argv
    try:
        proc = subprocess.run(cmd, capture_output=True, text=True,
                              timeout=seconds + 40)
        out = proc.stdout
        rc = proc.returncode
    except subprocess.TimeoutExpired:
        out = "  <超时>\n"
        rc = -1
    finally:
        if board is not None:
            board.stop_flag = True
        if master is not None:
            try:
                os.close(master)
            except OSError:
                pass
        try:
            os.close(slave)
        except OSError:
            pass
        if board is not None:
            board.join(timeout=2)

    print("=" * 68)
    print(" %s" % name)
    print("=" * 68)
    body = out.strip()
    print(body)
    print()

    fail = []
    if expect_rc is not None and rc != expect_rc:
        fail.append("退出码 %s，期望 %s" % (rc, expect_rc))
    for s in must_contain:
        if s not in out:
            fail.append("输出里找不到 %r" % s)
    for s in must_not_contain:
        if s in out:
            fail.append("输出里不该出现 %r" % s)
    if fail:
        print("  >>> FAIL: " + "; ".join(fail))
    else:
        print("  >>> PASS")
    print()
    return not fail


def case_h_write_timeout():
    """H 档：探针不取数 —— 只能做单元测试。

    为什么不做端到端：pty 主端一关，slave 设备节点立刻消失，串口根本打不开
    （那是退出码 2，不是我们想测的 4）。而「设备不取数」在 pty 上的表现是
    写阻塞 —— 6 字节填不满 pty 缓冲，永远阻塞不到。要复现只能让内核返回
    EIO，得写个 ctypes 钩子，不值得。直接替换 serial.Serial 测错误分支。
    """
    print("=" * 68)
    print(" H  探针不取数（写超时）—— 应报退出码 4 并说明与固件无关")
    print("=" * 68)
    sys.path.insert(0, HERE)
    import importlib.util
    spec = importlib.util.spec_from_file_location("debug_link", TOOL)
    debug_link = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(debug_link)
    import serial as _serial

    class DeadProbe(object):
        # main() 的 finally 里有 os.close(s.fd)，这里必须给一个真 fd。
        # 给 1 会把 stdout 关掉，测试自己先炸。
        fd = os.open(os.devnull, os.O_RDONLY)
        is_open = True
        def __init__(self, *a, **k):
            pass
        def write(self, b):
            raise _serial.SerialTimeoutException("device not taking data")
        def flush(self):
            pass
        def read(self, n=1):
            return b""
        def close(self):
            pass

    orig = debug_link.serial.Serial
    orig_argv = sys.argv
    debug_link.serial.Serial = DeadProbe
    sys.argv = ["debug-link.py", "/dev/ttyFAKE0", "--handshake", "--seconds", "1"]
    import io
    import contextlib
    buf = io.StringIO()
    try:
        with contextlib.redirect_stdout(buf):
            rc = debug_link.main()
    finally:
        debug_link.serial.Serial = orig
        sys.argv = orig_argv
    out = buf.getvalue()
    print(out.strip())
    print()

    fail = []
    if rc != 4:
        fail.append("退出码 %s，期望 4" % rc)
    if "与固件无关" not in out:
        fail.append("输出里找不到 '与固件无关'")
    if fail:
        print("  >>> FAIL: " + "; ".join(fail))
    else:
        print("  >>> PASS")
    print()
    return not fail


def main():
    ok = True

    # 先跑解码器自检
    print("#" * 68)
    print("# A0  解码器自检")
    print("#" * 68)
    r = subprocess.run([sys.executable, TOOL, "--selftest"],
                       capture_output=True, text=True)
    print(r.stdout.strip())
    print()
    print("  >>> %s" % ("PASS" if r.returncode == 0 else "FAIL"))
    print()
    ok &= (r.returncode == 0)

    # A 正常 + 握手
    ok &= run_case(
        "A  正常 10Hz 心跳 + 握手成功",
        ["--seconds", "8", "--handshake"],
        dict(hz=10.0, v10=252, dbg=1),
        seconds=8, expect_rc=0,
        must_contain=["固件在跑", "实测频率", "握手成功", "25.2V",
                      "AM32 v2.21 dbg=1 pwr=0 node=1"],
        must_not_contain=["失败", "⚠", "seq 变小", "校验失败"])

    # B 频率不对
    ok &= run_case(
        "B  心跳只有 2Hz —— 应报频率偏离",
        ["--seconds", "8"],
        dict(hz=2.0, v10=126, dbg=1),
        seconds=8, expect_rc=1,
        must_contain=["实测频率 2", "频率偏离"])

    # C 坏校验
    ok &= run_case(
        "C  每 5 帧坏一次校验 —— 应丢帧、计数、并把频率偏低归因到丢包",
        ["--seconds", "8"],
        dict(hz=10.0, v10=126, dbg=1, corrupt_every=5),
        seconds=8, expect_rc=1,
        must_contain=["校验失败", "线路有丢数据", "不要去动 CPU_FREQUENCY_MHZ"],
        must_not_contain=["查 CPU_FREQUENCY_MHZ 设置"])

    # D 固件复位
    ok &= run_case(
        "D  第 30 帧后 seq 回退 —— 应报复位",
        ["--seconds", "10"],
        dict(hz=10.0, v10=126, dbg=1, reset_at=30),
        seconds=10, expect_rc=1,
        must_contain=["seq 变小", "复位"])

    # E 母线 0V
    ok &= run_case(
        "E  母线 0V —— 应提示可能没上电",
        ["--seconds", "8"],
        dict(hz=10.0, v10=0, dbg=1),
        seconds=8, expect_rc=1,
        must_contain=["0.0V", "没上电"])

    # F 烧的是 safe 镜像
    ok &= run_case(
        "F  dbg=0（烧的是 safe 镜像）—— 应提示换 diag",
        ["--seconds", "8", "--handshake"],
        dict(hz=10.0, v10=252, dbg=0),
        seconds=8, expect_rc=1,
        must_contain=["dbg=0", "AM32_AI8051U_diag.hex"])

    # G 无数据
    ok &= run_case(
        "G  板子完全不说话 —— 应给排查清单",
        ["--seconds", "5"],
        dict(hz=0.0, answer=False),
        seconds=5, expect_rc=1,
        must_contain=["没有心跳流", "V_NEUTRAL_2", "diag"],
        must_not_contain=["固件在跑"])

    # H 探针挂死：单元测试，直接把 serial.Serial 换成「写就抛超时」的假设备
    ok &= case_h_write_timeout()

    print("#" * 68)
    print("# 总结: %s" % ("全部通过" if ok else "有失败项"))
    print("#" * 68)
    return 0 if ok else 1


if __name__ == "__main__":
    # 探针挂死那一档需要写阻塞，pty 默认不阻塞，用非阻塞写 + 满缓冲模拟
    sys.exit(main())
