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
eeprom_h=(ROOT/'app/Inc/eeprom.h').read_text()
for field in ('eeprom_version','max_ramp','minimum_duty_cycle','advance_level','pwm_frequency','startup_power','current_P','current_I','current_D','motor_poles','brake_on_zero_throttle','low_cell_volt_cutoff','limits','auto_advance','tune','can'):
    if not re.search(r'\b'+field+r'\b',eeprom_h):
        print('FAIL: missing EEPROM field '+field); sys.exit(1)
if 'uint8_t buffer[192]' not in eeprom_h or 'EEpromFields_t fields' not in eeprom_h:
    print('FAIL: EEPROM union/layout contract missing'); sys.exit(1)
for index, expected in ((1, 0x03), (5, 0xa0), (20, 0x01), (31, 0x00), (36, 0x00), (37, 0x32), (47, 0x00)):
    if int(values[index], 16) != expected:
        print(f'FAIL: EEPROM default index {index} mismatch'); sys.exit(1)
print('OK: AM32 Task 4 function matrix symbols and excluded input paths')
