#!/usr/bin/env python3
"""Static Task 4 gate: required AM32 symbols and forbidden input paths."""
from pathlib import Path
import re, sys
ROOT=Path(__file__).resolve().parents[1]
files=[ROOT/'app/Src/main.c',ROOT/'app/Src/functions.c',ROOT/'app/Src/sounds.c',ROOT/'app/Src/eeprom.c']
required=['doPidCalculations','getSmoothedCurrent','commutate','PeriodElapsedCallback','interruptRoutine','startMotor','setInput','tenKhzRoutine','advanceincrement','zcfoundroutine','map','getAbsDif','get_crc8','update_crc8','default_settings']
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
print('OK: AM32 Task 4 function matrix symbols and excluded input paths')
