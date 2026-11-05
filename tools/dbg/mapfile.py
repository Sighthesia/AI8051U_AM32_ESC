"""Keil C251 .map 符号表解析，供 tools/dbg/read_mem.py 查地址用。

read_mem.py 要按符号名读写内存，而符号名 -> 地址的对应关系只有编译器知道。
符号表放在 PC 端而不是固件里：固件侧零成本（不占 ROM/RAM、不改固件行为），
符号随每次编译由 .map 自动更新，不需要手工维护一张地址表。
"""

import os
import re

# 符号行形如：
#       000001E5H   EDATA    WORD      zero_crosses
#       000001E5H   PUBLIC    EDATA    WORD      zero_crosses
# 组 1 = 地址，组 2 = 段名，组 3 = 类型（BYTE/WORD/DWORD/BIT），组 4 = 符号名。
# PUBLIC 前缀在段名之前，天然被跳过。
_SYMBOL_LINE = re.compile(
    r'^\s+([0-9A-Fa-f]+)H\s+(?:PUBLIC\s+)?(DATA|EDATA|HDATA|XDATA|CODE|BIT)\s+(\S+)\s+(\S+)\s*$'
)

# 类型 -> 字节数。map 里写的是 BYTE/WORD/DWORD/BIT；未知类型按 1 处理，
# 让调用方至少不会因为宽度猜错而读到相邻变量。
_TYPE_SIZE = {'BYTE': 1, 'WORD': 2, 'DWORD': 4, 'BIT': 0, 'FLOAT': 4}

# 段名 -> (READ_MEM 命令地址最高字节, 段内最大地址)
_SPACE = {
    'DATA': (0x00, 0x80),
    'EDATA': (0x01, 0x800),
    'HDATA': (0x01, 0x800),
    'XDATA': (0x02, 0x10000),
}


def load(path):
    """返回 {符号名: (段名, 地址整数, 字节数)}。

    The size comes from the map's type column.  Without it the reader had to
    assume a width, and a global --width of 2 silently decoded every 1-byte
    symbol as a 16-bit big-endian value: `running` (1) read as 256, and
    `filter_level` (1) read as 1029 -- i.e. the byte plus whatever followed it.
    Those numbers look plausible enough to be believed, which is worse than an
    obvious failure.
    """
    if not os.path.isfile(path):
        raise FileNotFoundError(path)
    symbols = {}
    with open(path, 'r', encoding='utf-8', errors='replace') as f:
        for line in f:
            m = _SYMBOL_LINE.match(line)
            if not m:
                continue
            name = m.group(4)
            # 同名符号会出现两次（模块内一次、PUBLIC 段一次），保留首次出现的地址。
            if name in symbols:
                continue
            symbols[name] = (m.group(2), int(m.group(1), 16),
                             _TYPE_SIZE.get(m.group(3).upper(), 1))
    return symbols


def find(path, name):
    """精确名匹配，返回 (段名, 地址, 字节数) 或 None。"""
    return load(path).get(name)


def search(path, substring):
    """子串匹配，返回按名字排序的 [(名, 段, 地址), ...]。"""
    hits = [
        (name, segment, address, size)
        for name, (segment, address, size) in load(path).items()
        if substring in name
    ]
    hits.sort(key=lambda item: item[0])
    return hits


def space_base(segment):
    """把段名映射成 READ_MEM 命令用的 3 字节地址的最高字节。

    DATA -> 0x00, EDATA/HDATA -> 0x01, XDATA -> 0x02, 其他 -> None。
    返回 (high_byte, max_address) 或 (None, None)。
    """
    return _SPACE.get(segment, (None, None))
