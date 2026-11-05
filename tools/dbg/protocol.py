"""RX 命令通道的主机端帧编码/解码与 CRC-8。

本模块是 `firmware/Src/bench_run.c` 里 RX 解析器的主机端对应实现：
同一套帧格式、同一套 CRC-8（与 `firmware/Src/functions.c` 的 `update_crc8`
一致：poly 0x07、seed 0、不反射）。

纯字节处理，不打开串口、不依赖任何第三方库。

请求（PC -> 固件），魔数 REQ_MAGIC = 3C C5:

  READ_MEM 请求（7 字节）:
    0   2  魔数 0x3C 0xC5
    2   1  命令 0x01
    3   1  长度 N (1..64)
    4   3  地址（大端 A23..A0；最高字节 = 空间选择）
    7   1  CRC-8 覆盖字节 0..6

  PING 请求（5 字节）:
    0   2  魔数 0x3C 0xC5
    2   1  命令 0x02
    3   1  保留 0
    4   1  CRC-8 覆盖字节 0..3

响应（固件 -> PC），魔数 RSP_MAGIC = 5C C5。**不能与 L1 诊断帧的 A5 C3 相同**：
解析器先按魔数同步、再把 byte[4] 当数据长度，所以一个 33 字节的 L1 帧若
byte[4] <= 64，解析器会等那么多字节、把紧跟其后的真实响应吃掉。
实测表现为偶发 "no response"，而链路本身是好的。

    0   2  魔数 0x5C 0xC5
    2   1  命令回显
    3   1  状态
    4   1  数据长度 N
    5   N  数据
  5+N  1  CRC-8 覆盖字节 0..4+N
"""

REQ_MAGIC = b"\x3C\xC5"
RSP_MAGIC = b"\x5C\xC5"

CMD_READ_MEM = 0x01
CMD_PING = 0x02

STATUS_OK = 0
STATUS_RANGE = 1
STATUS_UNKNOWN = 2
STATUS_BADARG = 3

# 单帧可搬运的最大数据字节数，与固件侧缓冲一致
MAX_DATA_LEN = 64
# 允许的地址空间选择字节：DATA / EDATA / XDATA
VALID_SPACES = (0x00, 0x01, 0x02)


def crc8(data, seed=0):
    """CRC-8：poly 0x07、不反射、不取反。与固件 update_crc8 逐位一致。"""
    crc = seed & 0xFF
    for byte in data:
        crc ^= byte & 0xFF
        for _ in range(8):
            if crc & 0x80:
                crc = ((crc << 1) ^ 0x07) & 0xFF
            else:
                crc = (crc << 1) & 0xFF
    return crc


def build_read_mem(space_high, addr, length):
    """构造 READ_MEM 请求。

    space_high: 0x00(DATA) / 0x01(EDATA) / 0x02(XDATA)
    addr:       0..0xFFFF
    length:     1..64

    参数越界抛 ValueError。返回 8 字节 bytes（魔数2+命令1+长度1+地址3+CRC1）。
    """
    if not isinstance(space_high, int) or space_high not in VALID_SPACES:
        raise ValueError("space_high must be 0x00/0x01/0x02, got %r" % (space_high,))
    if not isinstance(addr, int) or addr < 0 or addr > 0xFFFF:
        raise ValueError("addr must be 0..0xFFFF, got %r" % (addr,))
    if not isinstance(length, int) or length < 1 or length > MAX_DATA_LEN:
        raise ValueError("length must be 1..%d, got %r" % (MAX_DATA_LEN, length))

    # 地址大端组装：空间选择 + A15..A0
    addr_bytes = bytes([space_high, (addr >> 8) & 0xFF, addr & 0xFF])
    body = REQ_MAGIC + bytes([CMD_READ_MEM, length]) + addr_bytes
    return body + bytes([crc8(body)])


def build_ping():
    """构造 PING 请求，返回 5 字节 bytes。"""
    body = REQ_MAGIC + bytes([CMD_PING, 0x00])
    return body + bytes([crc8(body)])


class ResponseParser:
    """流式解析响应帧。

    feed(data) 返回本次新解出的帧列表，每个元素是
    ``{"cmd": int, "status": int, "data": bytes}``。

    内部缓冲，可处理任意切分的输入（含逐字节喂）。遇到乱码时搜索
    RSP_MAGIC 重同步；CRC 错或长度非法的候选帧丢弃并继续向后找。
    任何输入都不抛异常。
    """

    def __init__(self):
        self._buf = bytearray()

    def feed(self, data):
        frames = []
        try:
            self._buf.extend(bytes(data))
        except Exception:
            # 输入不是可转字节的对象：直接丢弃，不抛异常
            return frames

        while True:
            start = self._buf.find(RSP_MAGIC)
            if start < 0:
                # 没有魔数：只保留可能是半个魔数的最后一个字节
                if len(self._buf) > 1:
                    self._buf = self._buf[-1:]
                break
            if start > 0:
                # 丢弃魔数之前的乱码
                del self._buf[:start]
            # 至少要有 魔数2 + 命令1 + 状态1 + 长度1 + CRC1 = 6 字节
            if len(self._buf) < 6:
                break
            n = self._buf[4]
            if n > MAX_DATA_LEN:
                # 长度非法：跳过当前魔数的首字节，继续向后重同步
                del self._buf[:1]
                continue
            total = 6 + n
            if len(self._buf) < total:
                # 半截帧，等更多字节
                break
            body = bytes(self._buf[:total - 1])
            if crc8(body) != self._buf[total - 1]:
                # CRC 错：丢弃该候选帧的首字节后继续找下一个魔数
                del self._buf[:1]
                continue
            frames.append({
                "cmd": body[2],
                "status": body[3],
                "data": body[5:],
            })
            del self._buf[:total]

        return frames
