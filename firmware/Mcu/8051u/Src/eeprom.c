/*
 * eeprom.c
 *
 *  Created on: 2024年12月2日
 *      Author: 17263
 */
#include "sounds.h"
#include "peripherals.h"
#include "eeprom.h"
#include "main.h"
#include "direct_app.h"
#include "input.h"
#include "string.h"
#include "functions.h"
#include "ushot.h"
#include "version.h"

#define page_size 512                   // 512 bytes for STC8051U

uint32_t eeprom_address = EEPROM_START_ADD;
EEprom_t eepromBuffer;
// Flags
bool LOW_VOLTAGE_CUTOFF = 0; // 低电压保护
bool USE_HALL_SENSOR; // 有感模式
bool use_current_limit = 0; // 电流限制
bool low_rpm_throttle_limit= 1;

// Counters and Levels
uint8_t dead_time_override = DEAD_TIME; // 死区时间
uint8_t eeprom_layout_version = EEPROM_VERSION;

// Timing and Duty Cycles
uint16_t PWM_MAX_ARR = PWM_AUTORELOAD;
uint16_t pwm_arr = PWM_AUTORELOAD;
uint16_t stall_protect_minimum_duty = DEAD_TIME;
uint16_t motor_kv = 2000;
uint16_t low_cell_volt_cutoff = 330; // 低电压保护电压
uint16_t throttle_max_at_low_rpm = 400;
uint16_t throttle_max_at_high_rpm = 2000;
uint16_t low_rpm_level = 20; // 低转速等级，单位千转每分钟
uint16_t high_rpm_level = 70; // 高转速等级
uint16_t reverse_speed_threshold;

int32_t min_startup_duty = 120;
int32_t startup_max_duty_cycle = 200;
int32_t minimum_duty_cycle = DEAD_TIME;
int32_t duty_cycle_maximum = 2000;

// Servo Settings
int16_t servo_low_threshold = 1012; // 舵机低阈值
int16_t servo_high_threshold = 2000; // 舵机高阈值
int16_t servo_neutral = 1500; // 舵机中性
uint8_t servo_dead_band = 100; // 舵机死区

/*
 * Wait for the IAP controller to finish a command.
 *
 * CMD_FAIL is a sticky, software cleared failure flag (manual: "EEPROM操作
 * 失败状态位，需要软件清零"), so the reference port's "while (CMD_FAIL);"
 * spins forever whenever the controller rejects a command, for example when the
 * target address is not inside the data flash (EEPROM) region selected by the
 * download tool.  Bound the wait and report the failure instead of hanging at
 * boot.
 */
static uint8_t iap_wait_command(void) {
	uint16_t timeout = 0;

	while (CMD_FAIL) {
		if (++timeout == 0) {
			return 0;
		}
	}
	return 1;
}

/*
 * Only the reserved EEPROM sector at the top of the code flash may ever be
 * written, everything else is application code (see targets.h and README).
 */
static uint8_t eeprom_range_ok(uint32_t add, uint32_t length) {
	if ((uint32_t)add < (uint32_t)EEPROM_START_ADD) {
		return 0;
	}
	if ((add + length) > ((uint32_t)EEPROM_END_ADD + 1)) {
		return 0;
	}
	return 1;
}

/* Address for the IAP registers: the offset **inside the EEPROM area**.
 *
 * Manual 21.4.1: when the part has an EEPROM area, IAP_ADDRE/ADDRH/ADDRL hold
 * the offset counted from the start of that area, not the absolute code-flash
 * address.  The area always ends at FF:FFFFh, so for an EEPROM of N bytes it
 * spans 0x1000000-N .. 0xFFFFFF and the offset of absolute address A is
 * A - (0x1000000 - N).
 *
 * This board has never had its option bytes rewritten -- every flash went
 * through stcgal with --skip-options -- so the factory value stands.  The
 * status packet reports program_eeprom_split = 64512, i.e. N = 1024 bytes at
 * 0xFFFC00-0xFFFFFF.  The settings page at 0xFFF800 is therefore **program
 * flash**, and passing it verbatim to the IAP registers is out of range: erase
 * and program do nothing, saveEEpromSettings() reports failure, bench_ready
 * stays 0 and the image sits silent after its start-up beep.
 *
 * The settings page is defined as the first sector of the EEPROM area, so its
 * offset is 0.  Expressing it as `absolute - EEPROM_START_ADD` documents that
 * intent and keeps working if the area is ever configured to start exactly at
 * EEPROM_START_ADD (a 2 KB area), where the offset would also be 0.
 *
 * read_flash_bin() is deliberately NOT changed to match: it reads through a
 * normal far MOV, which addresses physical flash, so it keeps using the
 * absolute address.  The two functions therefore describe the same page in two
 * different address spaces, and that asymmetry is correct.  What must not
 * happen is converting only one of them and leaving the pair inconsistent --
 * an earlier revision did exactly that and every provisioning looked like a
 * failure while the flash was being written to the other address.
 *
 * Verified on hardware: this is the configuration in which the bench image
 * spins (see bench-variants/README.md). */
static void iap_set_address(uint32_t absolute) {
	uint32_t offset = absolute - (uint32_t)EEPROM_START_ADD;

	IAP_ADDRE = (uint8_t) (offset >> 16);
	IAP_ADDRH = (uint8_t) (offset >> 8);
	IAP_ADDRL = (uint8_t) offset;
}

bool save_flash_nolib(uint8_t *dat, uint32_t length, uint32_t add) {
	static uint32_t i;

	if (!eeprom_range_ok(add, length)) {
		return 0;
	}

	IAP_ENABLE();
	// unlock flash
	// erase page if address even divisable by 512
	if ((add % page_size) == 0) {
		CMD_FAIL = 0;

		IAP_ERASE();

		iap_set_address(add);

		IAP_TRIG = 0x5A;
		IAP_TRIG = 0xA5;
		_nop_();
		_nop_();
		_nop_();
		_nop_();

		if (!iap_wait_command()) {
			IAP_DISABLE();
			return 0;
		}
	}

	IAP_WRITE();			//宏调用, 送字节写命令

	for (i = 0; i < length; i++) {
		CMD_FAIL = 0;

		iap_set_address(add + i);
		IAP_DATA = *(dat + i);

		IAP_TRIG = 0x5A;
		IAP_TRIG = 0xA5;
		_nop_();
		_nop_();
		_nop_();
		_nop_();

		if (!iap_wait_command()) {
			IAP_DISABLE();
			return 0;
		}
	}

	IAP_DISABLE();                      //关闭IAP

	return memcmp(dat, (uint8_t volatile far*)add, length) == 0;
}

void read_flash_bin(uint8_t *dat, uint32_t add, uint32_t out_buff_len) {
	memcpy(dat, (uint8_t volatile far*)add, out_buff_len);
}


void loadEEpromSettings(void) {
	read_flash_bin(eepromBuffer.buffer, eeprom_address, sizeof(eepromBuffer.buffer));

	/* AM32 2.21 carries two format migrations here that this port does NOT apply.
	 * Both are recorded because the byte layout below was changed to 2.21's, so
	 * the question "why is there no migration?" has to be answerable.
	 *
	 * (1) bytes 5-16 (upstream/Src/main.c:605-617): when eeprom_version < 3,
	 *     2.21 overwrites the whole block (max_ramp, minimum_duty_cycle,
	 *     disable_stick_calibration, absolute_voltage_cutoff, current_P/I/D,
	 *     active_brake_power, brake_on_zero_throttle, reserved_eeprom_3) with
	 *     defaults, because those bytes used to hold the ASCII firmware name.
	 *     2.21 also sanitises brake_on_zero_throttle when it looks like a name
	 *     character (main.c:619-621).
	 *
	 *     Not applied, for two concrete reasons:
	 *     a) nothing in this firmware reads those fields yet -- every consumer in
	 *        2.21's main.c (max_ramp in the duty ramp, current_P/I/D in the
	 *        current PID, active_brake_power, brake_on_zero_throttle) has no
	 *        counterpart in this 2.18-derived main.c.  There is nothing to
	 *        migrate for, only bytes to overwrite.
	 *     b) it would corrupt the bench marker.  firmware/Src/bench_run.c writes
	 *        the ASCII string "BENCH" into bytes 5-9 of its provisioned sector
	 *        (with eeprom_version = BENCH_EEPROM_VERSION = 1), and
	 *        directAppBenchEnsureSettings() identifies its own sector by exactly
	 *        that string.  A 5-16 rewrite on the "eeprom_version < 3" condition
	 *        would replace it with max_ramp=160/... in RAM before the
	 *        identification runs, the bench image would decide the sector is
	 *        "not ours", and it would silently stop provisioning instead of
	 *        rewriting a stale block.  That is a real regression of a validated
	 *        image, not a hypothetical.
	 *     The migration belongs to the change that adopts 2.21's main.c, where
	 *     the consumers and the bench-marker collision both have to be solved
	 *     together.
	 *
	 * (2) advance_level (upstream/Src/main.c:622-634): 2.18 stores 0..3 (7.5 deg
	 *     per unit), 2.21 stores 10..42 (0.9375 deg per unit, temp_advance =
	 *     level - 10), and 2.21 converts `level < 4` as level = (level << 3) + 10.
	 *     Not applied because this port still runs the 2.18 advance formula
	 *     (commutate.c PeriodElapsedCallback: `advance = (commutation_interval
	 *     >> 3) * temp_advance`) and main.c still assigns
	 *     `temp_advance = eepromBuffer.eeppack.advance_level` directly.  Writing
	 *     the converted 10..42 value into the byte would multiply the advance
	 *     angle by ~5 with no formula change to match it.  Converting is only
	 *     correct together with the advance formula, i.e. in stage B.
	 *     The 2.18 clamp below therefore stays exactly as it was. */
	if (eepromBuffer.eeppack.advance_level > 3) {
        eepromBuffer.eeppack.advance_level = 2;
    }

	if (eepromBuffer.eeppack.pwm_frequency < 49 && eepromBuffer.eeppack.pwm_frequency > 7) {
		if (eepromBuffer.eeppack.pwm_frequency < 49 && eepromBuffer.eeppack.pwm_frequency > 23) {
			PWM_MAX_ARR = map(eepromBuffer.eeppack.pwm_frequency, 24, 48, PWM_AUTORELOAD,PWM_AUTORELOAD / 2);
		}
		if (eepromBuffer.eeppack.pwm_frequency < 24 && eepromBuffer.eeppack.pwm_frequency > 11) {
			PWM_MAX_ARR = map(eepromBuffer.eeppack.pwm_frequency, 12, 24, PWM_AUTORELOAD * 2,PWM_AUTORELOAD);
		}
		if (eepromBuffer.eeppack.pwm_frequency < 12 && eepromBuffer.eeppack.pwm_frequency > 7) {
			PWM_MAX_ARR = map(eepromBuffer.eeppack.pwm_frequency, 7, 16, PWM_AUTORELOAD * 3,PWM_AUTORELOAD / 2 * 3);
		}
		SET_AUTO_RELOAD_PWM(PWM_MAX_ARR);
	} else {
		pwm_arr = PWM_AUTORELOAD;
		SET_AUTO_RELOAD_PWM(pwm_arr);
	}

	if (eepromBuffer.eeppack.startup_power < 151 && eepromBuffer.eeppack.startup_power > 49) {
		if(!eepromBuffer.eeppack.comp_pwm){
			min_startup_duty = (eepromBuffer.eeppack.startup_power) * 2;
			minimum_duty_cycle = (eepromBuffer.eeppack.startup_power / 2);
			stall_protect_minimum_duty = minimum_duty_cycle + 10;
		}else{
			min_startup_duty = (eepromBuffer.eeppack.startup_power) *2 ;
            minimum_duty_cycle = (eepromBuffer.eeppack.startup_power / 2);
            stall_protect_minimum_duty = minimum_duty_cycle + 10;
		}

	} else {
		min_startup_duty = 150;
		minimum_duty_cycle = (min_startup_duty / 2) + 10;
	}

	motor_kv = (eepromBuffer.eeppack.motor_kv * 40) + 20;
#ifdef THREE_CELL_MAX
		motor_kv =  motor_kv / 2;
#endif
	setVolume(2);

    if (eepromBuffer.eeppack.eeprom_version > 0) { // these commands weren't introduced until eeprom version 1.
#ifdef CUSTOM_RAMP

#else
        if (eepromBuffer.eeppack.beep_volume > 11) {
            setVolume(5);
        } else {
            setVolume(eepromBuffer.eeppack.beep_volume);
        }
#endif
        servo_low_threshold = (eepromBuffer.eeppack.servo.low_threshold * 2) + 750; // anything below this point considered 0
        servo_high_threshold = (eepromBuffer.eeppack.servo.high_threshold * 2) + 1750;
        ; // anything above this point considered 2000 (max)
        servo_neutral = (eepromBuffer.eeppack.servo.neutral) + 1374;
        servo_dead_band = eepromBuffer.eeppack.servo.dead_band;

        if (eepromBuffer.eeppack.low_voltage_cut_off == 0x01) {
            LOW_VOLTAGE_CUTOFF = 1;
        } else {
            LOW_VOLTAGE_CUTOFF = 0;
        }

        low_cell_volt_cutoff = eepromBuffer.eeppack.low_cell_volt_cutoff + 250; // 2.5 to 3.5 volts per cell range

#ifndef HAS_HALL_SENSORS
        eepromBuffer.eeppack.use_hall_sensors = 0;
#endif

        if (eepromBuffer.eeppack.sine_mode_changeover_thottle_level < 5 || eepromBuffer.eeppack.sine_mode_changeover_thottle_level > 25) { // sine mode changeover 5-25 percent throttle
            eepromBuffer.eeppack.sine_mode_changeover_thottle_level = 5;
        }
        if (eepromBuffer.eeppack.drag_brake_strength == 0 || eepromBuffer.eeppack.drag_brake_strength > 10) { // drag brake 1-10
            eepromBuffer.eeppack.drag_brake_strength = 10;
        }

        if (eepromBuffer.eeppack.driving_brake_strength == 0 || eepromBuffer.eeppack.driving_brake_strength > 9) { // motor brake 1-9
            eepromBuffer.eeppack.driving_brake_strength = 10;
        }

        if(eepromBuffer.eeppack.driving_brake_strength < 10){
            dead_time_override = DEAD_TIME + (150 - (eepromBuffer.eeppack.driving_brake_strength * 10));
            if (dead_time_override > 200) {
                dead_time_override = 200;
            }
			min_startup_duty = min_startup_duty + dead_time_override;
			minimum_duty_cycle = minimum_duty_cycle + dead_time_override;
			throttle_max_at_low_rpm = throttle_max_at_low_rpm + dead_time_override;
			startup_max_duty_cycle = startup_max_duty_cycle + dead_time_override;
#ifdef STMICRO
	TIM1->BDTR |= dead_time_override;
#endif
#ifdef ARTERY
	TMR1->brk |= dead_time_override;
#endif
#ifdef GIGADEVICES
	TIMER_CCHP(TIMER0) |= dead_time_override;
#endif
#ifdef WCH
            TIM1->BDTR |= dead_time_override;
#endif
#ifdef STC
			PWMA_DTR |= dead_time_override;
#endif
        }
        if (eepromBuffer.eeppack.limits.temperature < 70 || eepromBuffer.eeppack.limits.temperature > 140) {
            eepromBuffer.eeppack.limits.temperature = 255;
        }

        if (eepromBuffer.eeppack.limits.current > 0 && eepromBuffer.eeppack.limits.current < 100) {
            use_current_limit = 1;
        }

        if (eepromBuffer.eeppack.sine_mode_power == 0 || eepromBuffer.eeppack.sine_mode_power > 10) {
            eepromBuffer.eeppack.sine_mode_power = 5;
        }

        // unsinged int cant be less than 0
        /* Blank EEPROM (all 0xFF) or any out-of-range input type is not a valid
     * configuration: force the disarmed state and never arm. */
    {
        uint16_t _i;
        uint8_t _blank = 1;
        for (_i = 0; _i < sizeof(eepromBuffer.buffer); _i++) {
            if (eepromBuffer.buffer[_i] != 0xFF) {
                _blank = 0;
                break;
            }
        }
        if (_blank) {
            eepromBuffer.eeppack.input_type = 255; /* invalid => disarmed */
        }
    }

    if (eepromBuffer.eeppack.input_type < 10) {
            switch (eepromBuffer.eeppack.input_type) {
            case AUTO_IN:
                ushot = 0;
                servoPwm = 0;
#if DIRECT_APP_B3_INPUT_CLOSED
                EDT_ARMED = 1;
#else
                EDT_ARMED = 0;
#endif
                break;
            case DSHOT_IN:
                ushot = 1;
#if DIRECT_APP_B3_INPUT_CLOSED
                EDT_ARMED = 1;
#else
                EDT_ARMED = 0;
#endif
                break;
            case SERVO_IN:
                servoPwm = 1;
                break;
            case SERIAL_IN:
                break;
            case EDTARM_IN:
#if DIRECT_APP_B3_INPUT_CLOSED
                EDT_ARM_ENABLE = 1;
                EDT_ARMED = 0;
                ushot = 1;
#else
                EDT_ARM_ENABLE = 0;
                EDT_ARMED = 0;
                ushot = 0;
#endif
                break;
            };
        } else {
            /* Invalid/blank EEPROM: no input type, disarmed. */
            ushot = 0;
            servoPwm = 0;
            EDT_ARMED = 0;
            EDT_ARM_ENABLE = 0;
            armed = 0;
            inputSet = 0;
            newinput = 0;
            adjusted_input = 0;
        }
        if (motor_kv < 300) {
            low_rpm_throttle_limit = 0;
        }
        low_rpm_level = motor_kv / 100 / (32 / eepromBuffer.eeppack.motor_poles);

        high_rpm_level = motor_kv / 12 / (32 / eepromBuffer.eeppack.motor_poles);
    }
	reverse_speed_threshold = map(motor_kv, 300, 3000, 1000, 500);

	/* AM32 2.21 does this at the end of loadEEpromSettings()
	 * (upstream/Src/main.c:812).  phaseouts.c reads temp_comp_pwm instead of the
	 * setting now, so it has to be seeded here or every phase output would see
	 * the BSS zero.  Same value, same point in time as the old direct read. */
	temp_comp_pwm = eepromBuffer.eeppack.comp_pwm;
}

/* Last IAP write result: 1 = the block was written and read back identical,
 * 0 = the write was refused or failed.
 *
 * saveEEpromSettings() used to return void and drop save_flash_nolib()'s bool,
 * so an IAP refusal left no trace anywhere: the bench image then failed its own
 * read-back check and fell back to safe idle, which on the bench looks exactly
 * like "the firmware hangs after the beeps".  Three separate causes (EEPROM
 * version drift, an out-of-range IAP address, and this silent drop) all
 * presented that way.  Keep the result readable. */
uint8_t eeprom_last_write_ok = 0;

uint8_t saveEEpromSettings(void) {
    eepromBuffer.eeppack.eeprom_version = eeprom_layout_version;
    eeprom_last_write_ok = 0;
    /* Never write flash outside the reserved EEPROM sector: the reference port
     * relied on the bootloader's device info and this build must not be able to
     * erase application code. */
    if (sizeof(eepromBuffer.buffer) > EEPROM_RESERVED_SIZE) {
        return 0;
    }
    if (!eeprom_range_ok(eeprom_address, sizeof(eepromBuffer.buffer))) {
        return 0;
    }
    eeprom_last_write_ok =
        save_flash_nolib(eepromBuffer.buffer, sizeof(eepromBuffer.buffer),
                         eeprom_address) ? 1 : 0;
    return eeprom_last_write_ok;
}
