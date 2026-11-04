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
# 组 1 = 地址，组 2 = 段名，组 3 = 符号名。PUBLIC 前缀在段名之前，天然被跳过。
_SYMBOL_LINE = re.compile(
    r'^\s+([0-9A-Fa-f]+)H\s+(?:PUBLIC\s+)?(DATA|EDATA|HDATA|XDATA|CODE|BIT)\s+\S+\s+(\S+)\s*$'
)

# 段名 -> (READ_MEM 命令地址最高字节, 段内最大地址)
_SPACE = {
    'DATA': (0x00, 0x80),
    'EDATA': (0x01, 0x800),
    'HDATA': (0x01, 0x800),
    'XDATA': (0x02, 0x10000),
}


def load(path):
    """返回 {符号名: (段名, 地址整数)}。文件不存在抛 FileNotFoundError。"""
    if not os.path.isfile(path):
        raise FileNotFoundError(path)
    symbols = {}
    with open(path, 'r', encoding='utf-8', errors='replace') as f:
        for line in f:
            m = _SYMBOL_LINE.match(line)
            if not m:
                continue
            name = m.group(3)
            # 同名符号会出现两次（模块内一次、PUBLIC 段一次），保留首次出现的地址。
            if name in symbols:
                continue
            symbols[name] = (m.group(2), int(m.group(1), 16))
    return symbols


def find(path, name):
    """精确名匹配，返回 (段名, 地址) 或 None。"""
    return load(path).get(name)


def search(path, substring):
    """子串匹配，返回按名字排序的 [(名, 段, 地址), ...]。"""
    hits = [
        (name, segment, address)
        for name, (segment, address) in load(path).items()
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
