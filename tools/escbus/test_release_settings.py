#!/usr/bin/env python3
"""Exercise production release settings against a two-sector IAP stub."""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def main():
    eeprom = (ROOT / 'firmware/Mcu/8051u/Inc/eeprom.h').read_text()
    layout = eeprom[eeprom.index('enum inputType'):eeprom.index('extern uint32_t eeprom_address')]
    layout = re.sub(r'//[^\n]*', '', layout)
    board = (ROOT / 'firmware/Src/direct_app.c').read_text()
    settings = board[board.index('#define RELEASE_SLOT_A'):board.index('\n#endif\n\nvoid directAppInit')]
    pwm = settings.index('void directAppReleasePwm')
    settings = settings[:pwm] + settings[settings.index('static uint8_t releaseValidateParam', pwm):]
    stub = r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "escbus.h"
#define xdata
#define EEPROM_VERSION 2
#define VERSION_MAJOR 2
#define VERSION_MINOR 21
#define RELEASE_CELLS_OFFSET 184u
#define RELEASE_STARTUP_DUTY_OFFSET 185u
#define RELEASE_ADDRESS_OFFSET 186u
#define ESC_BUS_NODE_ADDRESS 3
'''
    stub += layout + r'''
static EEprom_t eepromBuffer;
static int32_t startup_max_duty_cycle;
static int armed, running, inputSet, fail_write, writes;
static uint8_t flash[2][192];
static void applyEEpromSettings(void) {}
static unsigned slot(uint32_t addr) {
    assert(addr==0xFFFA00UL || addr==0xFFFC00UL);
    return addr==0xFFFC00UL;
}
static void read_flash_bin(uint8_t *data, uint32_t addr, size_t len) {
    memcpy(data, flash[slot(addr)], len);
}
static int save_flash_nolib(uint8_t *data, size_t len, uint32_t addr) {
    uint8_t *out=flash[slot(addr)];
    writes++;
    memset(out, 0xff, len);
    memcpy(out, data, fail_write ? 48u : len);
    return !fail_write;
}
'''
    test = r'''
static void param(uint8_t op, uint8_t offset, uint16_t requested, uint8_t status, uint16_t expected) {
    uint8_t actual=directAppReleaseParam(op, offset, &requested);
    if (actual != status || requested != expected) {
        fprintf(stderr, "param op=%u off=%u got=%u/%u expected=%u/%u\\n",
                (unsigned)op, (unsigned)offset, (unsigned)actual,
                (unsigned)requested, (unsigned)status, (unsigned)expected);
        assert(actual==status && requested==expected);
    }
}
int main(void) {
    memset(flash, 0xff, sizeof(flash));
    directAppLoadReleaseSettings();
    assert(eepromBuffer.buffer[184]==6 && eepromBuffer.buffer[37]==80);
    assert(eepromBuffer.eeppack.stuck_rotor_protection && startup_max_duty_cycle==500);
    param(1, 27, 33, 4, 14);
    param(1, 46, 0, 2, SERIAL_IN);
    param(1, 192, 8, 1, 0);
    assert(eepromBuffer.buffer[44]==7);
    param(1, 44, 0x107, 4, 7);
    inputSet=1;
    param(1, 44, 8, 3, 7);
    param(2, 0, 0, 3, RELEASE_LAYOUT_SIGNATURE);
    inputSet=0;
    param(1, 44, 8, 0, 8);
    param(1, 186, 4, 0, 4);
    assert(eepromBuffer.buffer[44]==7 && eepromBuffer.buffer[186]==3);
    param(2, 0, 0, 0, RELEASE_LAYOUT_SIGNATURE);
    param(2, 0, 0, 0, RELEASE_LAYOUT_SIGNATURE);
    assert(writes==2);
    directAppLoadReleaseSettings();
    assert(eepromBuffer.buffer[44]==8 && eepromBuffer.buffer[186]==4);
    param(1, 186, 5, 0, 5);
    fail_write=1;
    param(2, 0, 0, 5, RELEASE_LAYOUT_SIGNATURE);
    directAppLoadReleaseSettings();
    assert(eepromBuffer.buffer[186]==4);
    fail_write=0;
    param(1, 186, 5, 0, 5);
    param(2, 0, 0, 0, RELEASE_LAYOUT_SIGNATURE);
    param(1, 44, 10, 0, 10);
    param(2, 0, 0, 0, RELEASE_LAYOUT_SIGNATURE);
    param(3, 0, 0, 0, RELEASE_LAYOUT_SIGNATURE);
    param(0, 44, 0, 0, 10);
    assert(eepromBuffer.buffer[44]==8 && eepromBuffer.buffer[186]==4);
    directAppLoadReleaseSettings();
    assert(eepromBuffer.buffer[44]==10 && eepromBuffer.buffer[186]==5);
    flash[1][44]^=1u;
    param(3, 0, 0, 5, RELEASE_LAYOUT_SIGNATURE);
    assert(eepromBuffer.buffer[44]==10);
    directAppLoadReleaseSettings();
    assert(eepromBuffer.buffer[44]==8);
    puts("Release settings: calibration lock, validation, arming gate, journal recovery passed");
    return 0;
}
'''
    with tempfile.TemporaryDirectory() as tmp:
        source = Path(tmp) / 'test.c'
        exe = Path(tmp) / 'test'
        source.write_text(stub + settings + test)
        subprocess.run(['cc', '-std=c90', '-Wall', '-Wextra', '-Werror', '-DESCBUS_HOST_TEST',
                        '-I', ROOT / 'firmware/Inc', source, ROOT / 'firmware/Src/escbus.c',
                        '-o', exe], check=True)
        subprocess.run([exe], check=True)


if __name__ == '__main__':
    main()
