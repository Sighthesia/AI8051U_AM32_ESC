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
#define RELEASE_VOLTAGE_DIVIDER_OFFSET 181u
#define RELEASE_MV_PER_AMP_OFFSET 182u
#define RELEASE_CURRENT_OFFSET_OFFSET 183u
#define RELEASE_CELLS_OFFSET 184u
#define RELEASE_STARTUP_DUTY_OFFSET 185u
#define RELEASE_ADDRESS_OFFSET 186u
#define TARGET_VOLTAGE_DIVIDER 80
#define MILLIVOLT_PER_AMP 50
#define CURRENT_OFFSET 0
#define ESC_BUS_NODE_ADDRESS 3
'''
    stub += layout + r'''
static EEprom_t eepromBuffer;
static int32_t startup_max_duty_cycle;
static uint16_t VOLTAGE_DIVIDER;
static int armed, running, inputSet, fail_write, writes;
static uint8_t EA = 1;
static uint8_t executed_with_interrupts_off;
static uint8_t fail_step = 3;
static uint8_t flash[192];
static void applyEEpromSettings(void) {}
static void check_slot(uint32_t addr) {
    assert(addr == 0x0000UL);
}
static void release_iap_read(uint8_t *data, uint32_t addr, uint16_t len) {
    check_slot(addr);
    memcpy(data, flash, len);
}
static uint8_t release_iap_save(uint8_t *data, uint16_t len, uint32_t addr, uint8_t *step) {
    check_slot(addr);
    executed_with_interrupts_off = (EA == 0);
    *step = 0u;
    writes++;
    if (fail_write) {
        if (fail_step == 3 || fail_step == 4) {
            memset(flash, 0xff, len);
            memcpy(flash, data, 48u);
        }
        *step = fail_step;
        return 0u;
    }
    memset(flash, 0xff, len);
    memcpy(flash, data, len);
    return 1u;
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
    assert(eepromBuffer.eeppack.comp_pwm==0);
    assert(eepromBuffer.eeppack.stuck_rotor_protection && startup_max_duty_cycle==700);
    assert(eepromBuffer.eeppack.beep_volume==5 && eepromBuffer.buffer[44]==0);
    assert(VOLTAGE_DIVIDER==80 && release_mv_per_amp==50 && release_current_offset_mv==0);
    param(1, 26, 0, 4, 43);
    param(1, 26, 1, 0, 1);
    param(1, 26, 43, 0, 43);
    param(1, 185, 101, 4, 35);
    param(1, 185, 100, 0, 100);
    param(1, 185, 35, 0, 35);
    param(1, 27, 33, 4, 14);
    param(1, 46, 0, 2, SERIAL_IN);
    param(1, 192, 8, 1, 0);
    param(1, 181, 19, 4, 80);
    param(1, 182, 9, 4, 50);
    param(1, 44, 0x107, 4, 0);
    param(1, 44, 7, 0, 7);
    param(1, 44, 0, 0, 0);
    inputSet=1;
    param(1, 44, 8, 3, 0);
    param(2, 0, 0, 3, RELEASE_LAYOUT_SIGNATURE);
    inputSet=0;
    param(1, 44, 8, 0, 8);
    param(1, 181, 78, 0, 78);
    param(1, 182, 45, 0, 45);
    param(1, 183, 12, 0, 12);
    param(1, 21, 1, 0, 1);
    param(1, 29, 1, 0, 1);
    param(1, 36, 0, 0, 0);
    param(1, 47, 1, 0, 1);
    param(1, 186, 4, 0, 4);
    assert(eepromBuffer.buffer[44]==0 && eepromBuffer.buffer[186]==3);
    param(2, 0, 0, 0, RELEASE_LAYOUT_SIGNATURE);
    param(2, 0, 0, 0, RELEASE_LAYOUT_SIGNATURE);
    param(2, 0, 0, 0, RELEASE_LAYOUT_SIGNATURE);
    assert(executed_with_interrupts_off);
    assert(writes==2);
    directAppLoadReleaseSettings();
    assert(eepromBuffer.buffer[44]==8 && eepromBuffer.buffer[186]==4);
    assert(VOLTAGE_DIVIDER==78 && release_mv_per_amp==45 && release_current_offset_mv==12);
    assert(eepromBuffer.eeppack.variable_pwm==1 && eepromBuffer.eeppack.stall_protection==1);
    assert(eepromBuffer.eeppack.low_voltage_cut_off==0 && eepromBuffer.eeppack.auto_advance==1);
    param(1, 186, 5, 0, 5);
    fail_write=1;
    fail_step=2; param(2, 0, 0, 7, RELEASE_LAYOUT_SIGNATURE);   /* erase failed, flash intact */
    directAppLoadReleaseSettings();
    assert(eepromBuffer.buffer[186]==4);
    param(1, 186, 5, 0, 5);
    fail_step=3; param(2, 0, 0, 8, RELEASE_LAYOUT_SIGNATURE);   /* byte write failed */
    fail_step=4; param(2, 0, 0, 9, RELEASE_LAYOUT_SIGNATURE);   /* read-back mismatch */
    fail_write=0;
    /* Corrupted sector after partial write recovers cleanly to safe defaults on reboot. */
    directAppLoadReleaseSettings();
    assert(eepromBuffer.buffer[186]==3 && eepromBuffer.buffer[44]==0);
    param(1, 186, 5, 0, 5);
    param(2, 0, 0, 0, RELEASE_LAYOUT_SIGNATURE);
    param(1, 44, 10, 0, 10);
    param(2, 0, 0, 0, RELEASE_LAYOUT_SIGNATURE);
    param(3, 0, 0, 0, RELEASE_LAYOUT_SIGNATURE);
    param(0, 44, 0, 0, 10);
    assert(eepromBuffer.buffer[44]==0 && eepromBuffer.buffer[186]==3);
    directAppLoadReleaseSettings();
    assert(eepromBuffer.buffer[44]==10 && eepromBuffer.buffer[186]==5);
    flash[44]^=1u;
    param(3, 0, 0, 5, RELEASE_LAYOUT_SIGNATURE);
    assert(eepromBuffer.buffer[44]==10);
    directAppLoadReleaseSettings();
    assert(eepromBuffer.buffer[44]==0 && eepromBuffer.buffer[186]==3);
    puts("Release settings: calibration lock, validation, arming gate, single-sector recovery passed");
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
