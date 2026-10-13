#!/usr/bin/env python3
"""verify-app-project.py —— 静态核对 app/AM32_AI8051U.uvproj

静态工程门禁。拒绝：
  - 缺 target（必须恰好 AM32、AM32_B、AM32_C、AM32_D、AM32_E、AM32_F）
  - 内存模型不对（MemoryModel != 3）
  - CLOCK 不是 48000000
  - Optim != 7
  - C251 MiscControls 不是 INTVECTOR(0x0000)
  - Lx51 ReserveString 不是 0xFF0003-0xFF1003
  - target 的 include path 首项不是对应的 .\\target\\A..F
  - target 的 OutputName 相同或非预期名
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
expected_targets = ['AM32', 'AM32_B', 'AM32_C', 'AM32_D', 'AM32_E', 'AM32_F']
if names != expected_targets:
    fail(f'顶层 target 应恰为 {expected_targets}，实际 {names}')

per_target_sources = {}
for t in targets:
    name = t.findtext('TargetName')

    cpu_text = t.findtext('./TargetOption/TargetCommonOption/Cpu') or ''
    if 'CLOCK(48000000)' not in cpu_text:
        fail(f'{name}: Cpu 时钟不是 CLOCK(48000000): {cpu_text!r}')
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
    expected_head = {
        'AM32': '.\\target\\a',
        'AM32_B': '.\\target\\b',
        'AM32_C': '.\\target\\c',
        'AM32_D': '.\\target\\d',
        'AM32_E': '.\\target\\e',
        'AM32_F': '.\\target\\f',
    }.get(name)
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
expected_outputs = {
    'AM32': 'AM32_AI8051U',
    'AM32_B': 'AM32_AI8051U_b',
    'AM32_C': 'AM32_AI8051U_c',
    'AM32_D': 'AM32_AI8051U_d',
    'AM32_E': 'AM32_AI8051U_e',
    'AM32_F': 'AM32_AI8051U_f',
}
if set(outs) != set(expected_outputs):
    fail(f'OutputName target 集合不完整，实际 {outs}')
for target, expected in expected_outputs.items():
    if outs.get(target) != expected:
        fail(f'{target}: OutputName 应为 {expected}，实际 {outs.get(target)!r}')
if len(set(outs.values())) != len(outs):
    fail(f'target 的 OutputName 重复: {outs}')

if set(per_target_sources) >= set(expected_targets):
    source_sets = {name: per_target_sources[name] for name in expected_targets}
    baseline = source_sets['AM32']
    for name, sources in source_sets.items():
        if sources != baseline:
            fail(f'target 源登记不一致: AM32 vs {name}')
    if not baseline:
        fail('六个 target 都没有登记任何 C 源')

if errors:
    for e in errors:
        print(f'FAIL: {e}')
    sys.exit(1)
print('OK: verify-app-project 通过（6 targets / MemoryModel=3 / Optim=7 / '
      'INTVECTOR(0x0000) / CLOCK(48000000) / include heads / OutputNames / 源一致）')
