#!/usr/bin/env python3
"""verify-app-project.py —— 静态核对 app/AM32_AI8051U.uvproj

Task 1 门禁。拒绝：
  - 缺 target（必须恰好 AM32 和 AM32_B 两个顶层 target）
  - 内存模型不对（MemoryModel != 3）
  - CLOCK 不是 40000000
  - Optim != 7
  - C251 MiscControls 不是 INTVECTOR(0x0000)
  - Lx51 ReserveString 不是 0xFF0003-0xFF1003
  - 两个 target 的 include path 首项不是 .\\target\\A / .\\target\\B
  - 两个 target 的 OutputName 相同或非预期名
  - 有源文件只登记在一个 target 的 Groups 里（必须两两一致）
  - Groups 里登记的 .c / .LIB 文件在磁盘上不存在
"""
import os
import sys
import xml.etree.ElementTree as ET

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROJ = os.path.join(REPO, 'app', 'AM32_AI8051U.uvproj')

errors = []


def fail(msg):
    errors.append(msg)


try:
    tree = ET.parse(PROJ)
except Exception as e:
    print(f'FAIL: 无法解析 {PROJ}: {e}')
    sys.exit(1)

root = tree.getroot()
targets = root.findall('./Targets/Target')
names = [t.findtext('TargetName') for t in targets]
if sorted(names) != ['AM32', 'AM32_B']:
    fail(f'顶层 target 应恰为 [AM32, AM32_B]，实际 {names}')

per_target_sources = {}
for t in targets:
    name = t.findtext('TargetName')

    cpu_text = t.findtext('./TargetOption/TargetCommonOption/Cpu') or ''
    if 'CLOCK(40000000)' not in cpu_text:
        fail(f'{name}: Cpu 时钟不是 CLOCK(40000000): {cpu_text!r}')
    for frag in ('IRAM(0-0x7FF)', 'XRAM(0x10000-0x17FFF)', 'IROM(0xFF0000-0xFFFFFF)'):
        if frag not in cpu_text:
            fail(f'{name}: Cpu 缺 {frag}')

    model = t.findtext('./TargetOption/Target251/Target251Misc/MemoryModel')
    if model != '3':
        fail(f'{name}: MemoryModel 应为 3，实际 {model!r}')

    optim = t.findtext('./TargetOption/Target251/C251/Optim')
    if optim != '7':
        fail(f'{name}: Optim 应为 7，实际 {optim!r}')

    c251_misc = t.findtext('./TargetOption/Target251/C251/VariousControls/MiscControls') or ''
    if 'INTVECTOR(0x0000)' not in c251_misc:
        fail(f'{name}: C251 MiscControls 缺 INTVECTOR(0x0000): {c251_misc!r}')

    rsv = t.findtext('./TargetOption/Target251/Lx51/ReserveString') or ''
    if rsv.strip() != '0xFF0003-0xFF1003':
        fail(f'{name}: Lx51 ReserveString 应为 0xFF0003-0xFF1003，实际 {rsv!r}')

    inc = t.findtext('./TargetOption/Target251/C251/VariousControls/IncludePath') or ''
    first = inc.split(';')[0].strip().lower().replace('/', '\\')
    expected_head = {'AM32': '.\\target\\a', 'AM32_B': '.\\target\\b'}.get(name)
    if expected_head is not None and first != expected_head:
        fail(f'{name}: C251 IncludePath 首项应为 {expected_head}，实际 {first!r}')

    out_name = t.findtext('./TargetOption/TargetCommonOption/OutputName')
    if out_name is None:
        fail(f'{name}: 缺 OutputName')
    per_target_sources.setdefault('OutputName', {})[name] = out_name

    sources = []
    for f in t.findall('./Groups/Group/Files/File'):
        ftype = f.findtext('FileType')
        path = f.findtext('FilePath') or ''
        disk = os.path.normpath(
            os.path.join(REPO, 'app', path.replace('\\', '/').lstrip('./').replace('..', '.', 0))
        )
        # 路径以 .\ 开头，直接基于 app/ 拼
        disk = os.path.normpath(os.path.join(REPO, 'app', path.replace('\\', '/').lstrip('./')))
        if ftype == '1' and path.lower().endswith('.c'):
            sources.append(path.replace('\\', '/').lstrip('./'))
            if not os.path.isfile(disk):
                fail(f'{name}: 登记的源文件不存在: {path}')
        if ftype == '4':
            if not os.path.isfile(disk):
                fail(f'{name}: 登记的库文件不存在: {path}')
    per_target_sources[name] = sorted(sources)

outs = per_target_sources.get('OutputName', {})
if outs.get('AM32') is not None and outs.get('AM32_B') is not None:
    if outs['AM32'] == outs['AM32_B']:
        fail(f'两个 target 的 OutputName 重复: {outs["AM32"]!r}')
    if outs.get('AM32') != 'AM32_AI8051U' or outs.get('AM32_B') != 'AM32_AI8051U_b':
        fail(f'OutputName 应为 AM32_AI8051U / AM32_AI8051U_b，实际 {outs}')

if 'AM32' in per_target_sources and 'AM32_B' in per_target_sources:
    a = per_target_sources['AM32']
    b = per_target_sources['AM32_B']
    if a != b:
        fail(f'两 target 登记的 C 源不一致:\n  仅 AM32: {sorted(set(a) - set(b))}\n  仅 AM32_B: {sorted(set(b) - set(a))}')
    if not a:
        fail('两个 target 都没有登记任何 C 源')

if errors:
    for e in errors:
        print(f'FAIL: {e}')
    sys.exit(1)
print('OK: verify-app-project 通过（2 targets / MemoryModel=3 / Optim=7 / '
      'INTVECTOR(0x0000) / CLOCK(40000000) / include heads / OutputNames / 源一致）')
