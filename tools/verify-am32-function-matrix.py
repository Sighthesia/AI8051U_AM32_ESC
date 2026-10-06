#!/usr/bin/env python3
"""Static Task 4 gate: required AM32 symbols and forbidden input paths."""
from pathlib import Path
import re, sys
ROOT=Path(__file__).resolve().parents[1]
files=[ROOT/'app/Src/main.c',ROOT/'app/Src/functions.c',ROOT/'app/Src/sounds.c',ROOT/'app/Src/eeprom.c']
required=['doPidCalculations','getSmoothedCurrent','getBemfState','commutate','PeriodElapsedCallback','interruptRoutine','startMotor','setInput','tenKhzRoutine','advanceincrement','zcfoundroutine','map','getAbsDif','get_crc8','update_crc8','default_settings']
text='\n'.join(p.read_text() for p in files)
missing=[s for s in required if not re.search(r'\b'+re.escape(s)+r'\b',text)]
forbidden=[]
for p in (ROOT/'app/Src').glob('*.c'):
    t=p.read_text()
    for word in ('processDshot','DroneCAN','CRSF','HAL_DShot'):
        if word in t: forbidden.append(f'{p.relative_to(ROOT)} contains {word}')
if missing or forbidden:
    for x in missing+forbidden: print('FAIL:',x)
    sys.exit(1)
eeprom=(ROOT/'app/Src/eeprom.c').read_text()
body=eeprom.split('default_settings[192]',1)[-1].split('};',1)[0]
values=re.findall(r'0x[0-9A-Fa-f]+',body)
main=(ROOT/'app/Src/main.c').read_text()
if len(values)!=192 or 'AM32_SINE_SUPPORT 0' not in main or any(x not in main for x in ('armed_timeout_count','zcfoundroutine();','doPidCalculations(&currentPid','brake_on_zero_throttle','escSoftwareReset')):
    print('FAIL: explicit defaults/control-state guard incomplete')
    sys.exit(1)
adc=(ROOT/'app/Mcu/8051u/Src/adc.c').read_text()
low_start=main.find('if(snapshot_volts<=4095U && eepromBuffer.fields.low_voltage_cut_off)')
low_end=main.find('if(eepromBuffer.fields.auto_advance)', low_start)
if ('ADC_raw_volts   = 0xFFFFU' not in adc or low_start < 0 or low_end < 0 or
    'if(snapshot_volts<=4095U)' not in main or
    'if(cell_count==0U) cell_count=(uint8_t)(battery_voltage/370U)' not in main or
    'if(battery_voltage<2500U)' not in main or
    'stopMotor();\n                SET_DUTY_CYCLE_ALL(0);\n                return;' not in main[low_start:low_end] or
    main.find('SET_DUTY_CYCLE_ALL(adjusted_duty_cycle)', low_start) < low_end):
    print('FAIL: low-voltage validity/retry or shutdown-before-PWM contract incomplete')
    sys.exit(1)
eeprom_h=(ROOT/'app/Inc/eeprom.h').read_text()
for field in ('eeprom_version','max_ramp','minimum_duty_cycle','advance_level','pwm_frequency','startup_power','current_P','current_I','current_D','motor_poles','brake_on_zero_throttle','low_cell_volt_cutoff','limits','auto_advance','tune','can'):
    if not re.search(r'\b'+field+r'\b',eeprom_h):
        print('FAIL: missing EEPROM field '+field); sys.exit(1)
if 'uint8_t buffer[192]' not in eeprom_h or 'EEpromFields_t fields' not in eeprom_h:
    print('FAIL: EEPROM union/layout contract missing'); sys.exit(1)
# Parse each EEPROM struct's members and derive byte offsets/sizes. All member
# types in this wire layout are byte-sized or nested structs of byte members.
member_re = re.compile(r'\b(uint8_t|EEVersion_t|EEServo_t|EELimits_t|EECan_t)\s+(\w+)(?:\[(\d+)\])?\s*;')
def struct_body(name):
    match = re.search(r'typedef\s+struct\s*\{([^{}]*)\}\s*' + name + r'\s*;', eeprom_h, re.S)
    if not match:
        raise ValueError('missing struct ' + name)
    return match.group(1)

sizes = {}
for name in ('EEVersion_t', 'EEServo_t', 'EELimits_t', 'EECan_t'):
    body = struct_body(name)
    members = list(member_re.finditer(body))
    residue = member_re.sub('', body)
    if residue.strip():
        raise ValueError('unparsed member in ' + name + ': ' + residue.strip())
    size = 0
    for member in members:
        typ, _, count = member.groups()
        if typ != 'uint8_t':
            raise ValueError('unexpected nested type in ' + name)
        size += int(count or '1')
    sizes[name] = size

body = struct_body('EEpromFields_t')
members = list(member_re.finditer(body))
residue = member_re.sub('', body)
if residue.strip():
    raise ValueError('unparsed EEPROM field declaration: ' + residue.strip())
offsets = {}
offset = 0
for member in members:
    typ, field, count = member.groups()
    size = sizes[typ] if typ in sizes else 1
    size *= int(count or '1')
    offsets[field] = offset
    offset += size
expected_offsets = {
    'eeprom_version': 1, 'max_ramp': 5, 'minimum_duty_cycle': 6,
    'current_P': 9, 'current_I': 10, 'current_D': 11,
    'brake_on_zero_throttle': 13, 'advance_level': 23,
    'pwm_frequency': 24, 'startup_power': 25, 'motor_poles': 27,
    'servo': 32, 'low_voltage_cut_off': 36, 'low_cell_volt_cutoff': 37,
    'limits': 43, 'auto_advance': 47, 'tune': 48, 'can': 176,
}
if offset != 192:
    print(f'FAIL: EEPROM fields size is {offset}, expected 192'); sys.exit(1)
for field, expected in expected_offsets.items():
    if offsets.get(field) != expected:
        print(f'FAIL: EEPROM field {field} offset {offsets.get(field)} != {expected}'); sys.exit(1)
if sizes.get('EEVersion_t') != 2 or sizes.get('EEServo_t') != 4 or sizes.get('EELimits_t') != 2 or sizes.get('EECan_t') != 16:
    print('FAIL: nested EEPROM struct size mismatch'); sys.exit(1)
for index, expected in ((1, 0x03), (5, 0xa0), (20, 0x01), (31, 0x00), (36, 0x00), (37, 0x32), (47, 0x00)):
    if int(values[index], 16) != expected:
        print(f'FAIL: EEPROM default index {index} mismatch'); sys.exit(1)
print('OK: AM32 Task 4 function matrix symbols and excluded input paths')
