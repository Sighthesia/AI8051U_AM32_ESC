/*
 * eeprom.c
 *
 *  Created on: 2024年12月2日
 *      Author: 17263
 */
#include "sounds.h"
#include "peripherals.h"
#include "commutate.h"  /* temp_advance */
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
	uint32_t last = EEPROM_END_ADD;
#if DIRECT_APP_RELEASE_DEFAULTS
	/* Two additional settings pages in the existing Keil linker reserve. */
	last = EEPROM_START_ADD + 3UL * EEPROM_RESERVED_SIZE - 1UL;
#endif
	if (add < EEPROM_START_ADD || add > last || length == 0 ||
	    length > last - add + 1UL || length > EEPROM_RESERVED_SIZE - (add % EEPROM_RESERVED_SIZE)) {
		return 0;
	}
	return 1;
}

uint8_t save_flash_detailed(uint8_t *dat, uint32_t length, uint32_t add,
                            uint8_t *fail_step) {
	static uint32_t i;
	uint8_t saved_ea;

	*fail_step = 0u;
	if (!eeprom_range_ok(add, length)) {
		*fail_step = 1u;
		return 0;
	}

	/* Match SEEKFREE AI8051U IAP driver: keep EA masked around every 0x5A/0xA5
	 * trigger sequence so 20 kHz / UART interrupts cannot abort erase or write,
	 * refresh IAP_TPS with +1 margin, and feed the watchdog before stalling. */
	saved_ea = EA;
	EA = 0;
	RELOAD_WATCHDOG_COUNTER();
	IAP_TPS = CPU_FREQUENCY_MHZ + 1;
	IAP_ENABLE();
	// unlock flash
	// erase page if address even divisable by 512
	if ((add % page_size) == 0) {
		CMD_FAIL = 0;

		IAP_ERASE();

		IAP_ADDRE = (uint8_t) (add >> 16);
		IAP_ADDRH = (uint8_t) (add >> 8);
		IAP_ADDRL = (uint8_t) add;

		IAP_TRIG = 0x5A;
		IAP_TRIG = 0xA5;
		_nop_();
		_nop_();
		_nop_();
		_nop_();

		if (!iap_wait_command()) {
			IAP_DISABLE();
			EA = saved_ea ? 1 : 0;
			*fail_step = 2u;
			return 0;
		}
	}

	IAP_WRITE();			//宏调用, 送字节写命令

	for (i = 0; i < length; i++) {
		RELOAD_WATCHDOG_COUNTER();
		CMD_FAIL = 0;

		IAP_ADDRE = (uint8_t) ((add + i) >> 16);
		IAP_ADDRH = (uint8_t) ((add + i) >> 8);
		IAP_ADDRL = (uint8_t) (add + i);
		IAP_DATA = *(dat + i);

		IAP_TRIG = 0x5A;
		IAP_TRIG = 0xA5;
		_nop_();
		_nop_();
		_nop_();
		_nop_();

		if (!iap_wait_command()) {
			IAP_DISABLE();
			EA = saved_ea ? 1 : 0;
			*fail_step = 3u;
			return 0;
		}
	}

	IAP_DISABLE();                      //关闭IAP
	RELOAD_WATCHDOG_COUNTER();
	EA = saved_ea ? 1 : 0;

	if (memcmp(dat, (uint8_t volatile far*)add, length) != 0) {
		*fail_step = 4u;
		return 0;
	}
	return 1;
}

bool save_flash_nolib(uint8_t *dat, uint32_t length, uint32_t add) {
	uint8_t step;
	return save_flash_detailed(dat, length, add, &step) != 0u;
}

void read_flash_bin(uint8_t *dat, uint32_t add, uint32_t out_buff_len) {
	memcpy(dat, (uint8_t volatile far*)add, out_buff_len);
}

#if DIRECT_APP_RELEASE_DEFAULTS
static uint8_t release_iap_range_ok(uint32_t offset, uint16_t length) {
	/* Verified on hardware: sector 0 (offset 0x0000, 512 B) is erasable and
	 * writable on the factory chip, whereas offset 0x0200 asserts CMD_FAIL=1. */
	if (length == 0u || length > page_size) {
		return 0u;
	}
	if (offset != 0x0000UL) {
		return 0u;
	}
	return 1u;
}

void release_iap_read(uint8_t *dat, uint32_t offset, uint16_t length) {
	uint16_t i;
	uint8_t saved_ea;

	saved_ea = EA;
	EA = 0;
	RELOAD_WATCHDOG_COUNTER();
	IAP_TPS = CPU_FREQUENCY_MHZ + 1;
	IAP_ENABLE();
	IAP_READ();

	for (i = 0; i < length; i++) {
		uint32_t addr = offset + (uint32_t)i;
		CMD_FAIL = 0;
		IAP_ADDRE = (uint8_t)(addr >> 16);
		IAP_ADDRH = (uint8_t)(addr >> 8);
		IAP_ADDRL = (uint8_t)addr;
		IAP_TRIG = 0x5A;
		IAP_TRIG = 0xA5;
		_nop_();
		_nop_();
		_nop_();
		_nop_();
		dat[i] = IAP_DATA;
	}

	IAP_DISABLE();
	RELOAD_WATCHDOG_COUNTER();
	EA = saved_ea ? 1 : 0;
}

uint8_t release_iap_save(uint8_t *dat, uint16_t length, uint32_t offset,
                         uint8_t *fail_step) {
	uint16_t i;
	uint8_t saved_ea;

	*fail_step = 0u;
	if (!release_iap_range_ok(offset, length)) {
		*fail_step = 1u;
		return 0u;
	}

	saved_ea = EA;
	EA = 0;
	RELOAD_WATCHDOG_COUNTER();
	IAP_TPS = CPU_FREQUENCY_MHZ + 1;
	IAP_ENABLE();

	CMD_FAIL = 0;
	IAP_ERASE();
	IAP_ADDRE = (uint8_t)(offset >> 16);
	IAP_ADDRH = (uint8_t)(offset >> 8);
	IAP_ADDRL = (uint8_t)offset;
	IAP_TRIG = 0x5A;
	IAP_TRIG = 0xA5;
	_nop_();
	_nop_();
	_nop_();
	_nop_();

	if (!iap_wait_command()) {
		IAP_DISABLE();
		EA = saved_ea ? 1 : 0;
		*fail_step = 2u;
		return 0u;
	}

	IAP_WRITE();
	for (i = 0; i < length; i++) {
		uint32_t addr = offset + (uint32_t)i;
		RELOAD_WATCHDOG_COUNTER();
		CMD_FAIL = 0;
		IAP_ADDRE = (uint8_t)(addr >> 16);
		IAP_ADDRH = (uint8_t)(addr >> 8);
		IAP_ADDRL = (uint8_t)addr;
		IAP_DATA = dat[i];
		IAP_TRIG = 0x5A;
		IAP_TRIG = 0xA5;
		_nop_();
		_nop_();
		_nop_();
		_nop_();
		if (!iap_wait_command()) {
			IAP_DISABLE();
			EA = saved_ea ? 1 : 0;
			*fail_step = 3u;
			return 0u;
		}
	}

	/* Verify through IAP_READ on the exact same relative offset. */
	IAP_READ();
	for (i = 0; i < length; i++) {
		uint32_t addr = offset + (uint32_t)i;
		CMD_FAIL = 0;
		IAP_ADDRE = (uint8_t)(addr >> 16);
		IAP_ADDRH = (uint8_t)(addr >> 8);
		IAP_ADDRL = (uint8_t)addr;
		IAP_TRIG = 0x5A;
		IAP_TRIG = 0xA5;
		_nop_();
		_nop_();
		_nop_();
		_nop_();
		if (IAP_DATA != dat[i]) {
			IAP_DISABLE();
			EA = saved_ea ? 1 : 0;
			*fail_step = 4u;
			return 0u;
		}
	}

	IAP_DISABLE();
	RELOAD_WATCHDOG_COUNTER();
	EA = saved_ea ? 1 : 0;
	return 1u;
}
#endif


void loadEEpromSettings(void) {
	read_flash_bin(eepromBuffer.buffer, eeprom_address, sizeof(eepromBuffer.buffer));
	applyEEpromSettings();
}

void applyEEpromSettings(void) {
	if (eepromBuffer.eeppack.advance_level > 3) {
        eepromBuffer.eeppack.advance_level = 2;
    }

	/* [2.21] temp_advance 的单位换算。
	 *
	 * EEPROM 里的 advance_level 是 2.18 语义：0..3，每单位 7.5°，配套
	 * `(ci >> 3) * temp_advance`。而 2.21 的 PeriodElapsedCallback 用
	 * `(ci * temp_advance) >> 6`，每单位 60/64 = 0.9375°。
	 *
	 * 不换算的话，level=2 在 2.21 公式下只有 1.875°，而 2.18 是 15°——
	 * 换相严重滞后，表现为转速低、电流剧增、力矩抖动。这一步不能省。
	 *
	 * 2.21 上游在主 main.c 的 loadEEpromSettings 里做同一件事：
	 *   advance_level < 4  ->  temp_advance = advance_level << 3
	 *                          advance_level = temp_advance + 10
	 * 这里只换算 temp_advance，不改写 EEPROM 里的 advance_level，
	 * 因为本工程沿用 2.18 的设置页格式（见 docs/AM32_CHANGELOG.md）。 */
	temp_advance = (uint8_t)(eepromBuffer.eeppack.advance_level << 3);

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

        /* This flag reports a latched trip. The EEPROM field enables monitoring. */
        LOW_VOLTAGE_CUTOFF = 0;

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

        use_current_limit = eepromBuffer.eeppack.limits.current > 0 &&
                            eepromBuffer.eeppack.limits.current < 100;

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
        if (eepromBuffer.eeppack.motor_poles < 2 || eepromBuffer.eeppack.motor_poles > 32) {
            eepromBuffer.eeppack.motor_poles = 14;
        }
        low_rpm_level = motor_kv / 100 / (32 / eepromBuffer.eeppack.motor_poles);
        high_rpm_level = motor_kv / 12 / (32 / eepromBuffer.eeppack.motor_poles);
    }
	reverse_speed_threshold = map(motor_kv, 300, 3000, 1000, 500);

	/* [2.21] polling_mode_changeover：轮询模式切到中断模式的 commutation_interval
	 * 阈值。2.21 的 zcfoundroutine() 用 `ci < polling_mode_changeover` 判断，
	 * 而它的赋值原本在 2.21 的 loadEEpromSettings() 里——那个函数在本工程被
	 * 屏蔽，实际执行的是这里。
	 *
	 * 不补这一行，这个变量恒为 0（BSS），条件 `ci < 0` 永不成立，电机就
	 * 永远留在轮询模式，转速上不去。实测现象：低速、电流 1.5 A。
	 *
	 * 值取 2.21 上游的 500（bi_direction=0）/ 250（bi_direction=1）；
	 * 本工程原版在同样位置用的是 2000，见 commutate.c 的 zcfoundroutine。 */
	if (eepromBuffer.eeppack.bi_direction) {
		polling_mode_changeover = 500 / 2;
	} else {
		polling_mode_changeover = 500;
	}

	/* AM32 2.21 does this at the end of loadEEpromSettings()
	 * (upstream/Src/main.c:812).
	 *
	 * 相函数读的是 eepromBuffer.eeppack.comp_pwm（不是 temp_comp_pwm）——
	 * 实测相函数读那个独立变量会掉速，见 AGENTS.md。这里只维持 temp_comp_pwm
	 * 与设置同步，供 2.21 的运行时逻辑使用。 */
	temp_comp_pwm = eepromBuffer.eeppack.comp_pwm;
}

void saveEEpromSettings(void) {
    eepromBuffer.eeppack.eeprom_version = eeprom_layout_version;
    /* Never write flash outside the reserved EEPROM sector: the reference port
     * relied on the bootloader's device info and this build must not be able to
     * erase application code. */
    if (sizeof(eepromBuffer.buffer) > EEPROM_RESERVED_SIZE) {
        return;
    }
    if (!eeprom_range_ok(eeprom_address, sizeof(eepromBuffer.buffer))) {
        return;
    }
    save_flash_nolib(eepromBuffer.buffer, sizeof(eepromBuffer.buffer), eeprom_address);
}
