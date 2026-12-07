/*
 * eeprom.h
 *
 *  Created on: 2024年12月2日
 *      Author: 17263
 */

#ifndef INC_EEPROM_H_
#define INC_EEPROM_H_

#include "mcu.h"
#include "targets.h"

#define		IAP_STANDBY()	IAP_CMD = 0
#define		IAP_READ()		IAP_CMD = 1
#define		IAP_WRITE()		IAP_CMD = 2
#define		IAP_ERASE()		IAP_CMD = 3

#define	IAP_ENABLE()		IAPEN = 1
#define	IAP_DISABLE()		IAP_CONTR = 0; IAP_CMD = 0; IAP_TRIG = 0; IAP_ADDRH = 0xFF; IAP_ADDRL = 0xFF

enum inputType {
	AUTO_IN, DSHOT_IN, SERVO_IN, SERIAL_IN,EDTARM_IN
};

typedef union EEprom_u {
    struct {
        uint8_t reserved_0; //0
        uint8_t eeprom_version; //1
        uint8_t reserved_1; //2
        struct {
            uint8_t major; //3
            uint8_t minor; //4
        } version;
        /* Bytes 5-16 changed meaning between AM32 2.18 and 2.21.
         *
         * AM32 2.18 (this port, EEPROM_VERSION 2) stored a 12 byte firmware
         * name string here.  AM32 2.21 (EEPROM_VERSION 4, see
         * firmware/AM32Core/upstream/Inc/eeprom.h) stores nine settings plus a
         * 3 byte reserved area instead:
         *
         *   5 max_ramp                 0.1%/ms .. 25%/ms
         *   6 minimum_duty_cycle       0.2% .. 51%
         *   7 disable_stick_calibration
         *   8 absolute_voltage_cutoff  0.5 V increments
         *   9 current_P  10 current_I  11 current_D
         *  12 active_brake_power
         *  13 brake_on_zero_throttle
         *  14-16 reserved_eeprom_3[3]
         *
         * Keeping both views is not cosmetic: firmware/Src/bench_run.c writes
         * the ASCII marker "BENCH" into bytes 5-9 so the bench image can tell
         * its own provisioned sector from a real configuration, and refuses to
         * touch anything else.  Dropping firmware_name would break that.
         *
         * C251 is C90: it rejects an anonymous union member inside a struct
         * (tested: "ERROR C25: syntax error near 'uint8_t'"), so the alias
         * needs a name.  Trade-off taken: bench_run.c reads the marker through
         * eepromBuffer.eeppack.name.firmware_name[...], while the AM32 2.21
         * field names live under eepromBuffer.eeppack.name.v4.  When AM32 2.21
         * main.c is adopted (stage B) its eepromBuffer.max_ramp references map
         * to eepromBuffer.eeppack.name.v4.max_ramp, i.e. one extra path
         * component the generator/adapter has to emit -- or this union gets
         * flattened then.  Either way the byte layout is already exact.
         *
         * Not covered by an automated layout check: eeprom.h is the local
         * hardware layer, so nothing compares these offsets against upstream.
         * The offsets above were transcribed by hand from
         * firmware/AM32Core/upstream/Inc/eeprom.h and are UNVERIFIED against a
         * real AM32 2.21 settings page. */
        union {
            struct {
                uint8_t max_ramp;                   // 5  0.1%/ms .. 25%/ms
                uint8_t minimum_duty_cycle;         // 6  0.2% .. 51%
                uint8_t disable_stick_calibration;   // 7
                uint8_t absolute_voltage_cutoff;    // 8  0.5 V increments
                uint8_t current_P;                  // 9
                uint8_t current_I;                  // 10
                uint8_t current_D;                  // 11
                uint8_t active_brake_power;         // 12 1-5 % duty cycle
                uint8_t brake_on_zero_throttle;     // 13
                char reserved_eeprom_3[3];          // 14-16
            } v4;                       /* AM32 2.21 / EEPROM_VERSION 4 */
            char firmware_name[12];     /* 2.18 legacy string, bench marker */
        } name; //5-16
        uint8_t dir_reversed; // 17
        uint8_t bi_direction; // 18
        uint8_t use_sine_start; // 19
        uint8_t comp_pwm; // 20
        uint8_t variable_pwm; // 21
        uint8_t stuck_rotor_protection; // 22
        uint8_t advance_level; // 23
        uint8_t pwm_frequency; // 24
        uint8_t startup_power; // 25
        uint8_t motor_kv; // 26
        uint8_t motor_poles; // 27
        uint8_t brake_on_stop; // 28
        uint8_t stall_protection; // 29
        uint8_t beep_volume; // 30
        uint8_t telemetry_on_interval; // 31
        struct {
            uint8_t low_threshold; // 32
            uint8_t high_threshold; // 33
            uint8_t neutral; // 34
            uint8_t dead_band; // 35
        } servo;
        uint8_t low_voltage_cut_off; // 36
        uint8_t low_cell_volt_cutoff; // 37
        uint8_t rc_car_reverse; // 38
        uint8_t use_hall_sensors; // 39
        uint8_t sine_mode_changeover_thottle_level; // 40
        uint8_t drag_brake_strength; // 41
        uint8_t driving_brake_strength; // 42
        struct {
            uint8_t temperature; // 43
            uint8_t current; // 44
        } limits;
        uint8_t sine_mode_power; // 45
        uint8_t input_type; // 46
        uint8_t auto_advance; // 47
        uint8_t tune[128]; // 48-175
        struct {
            uint8_t can_node; // 176
            uint8_t esc_index; // 177
            uint8_t require_arming; // 178
            uint8_t telem_rate; // 179
            uint8_t require_zero_throttle; // 180
            uint8_t filter_hz; // 181
            uint8_t debug_rate; // 182
            uint8_t term_enable; // 183
            uint8_t reserved[8]; // 184-191
        } can;
    }eeppack;
    uint8_t buffer[192];
} EEprom_t;

extern uint32_t eeprom_address;
extern EEprom_t eepromBuffer;


extern bool LOW_VOLTAGE_CUTOFF; // 低电压保护
extern bool USE_HALL_SENSOR; // 有感模式
extern bool use_current_limit; // 电流限制
extern bool low_rpm_throttle_limit;

extern uint8_t dead_time_override; // 死区时间
extern uint8_t eeprom_layout_version;

extern uint16_t PWM_MAX_ARR;
extern uint16_t pwm_arr;
extern uint16_t stall_protect_minimum_duty;
extern uint16_t motor_kv;
extern uint16_t low_cell_volt_cutoff; // 低电压保护电压
extern uint16_t throttle_max_at_low_rpm;
extern uint16_t throttle_max_at_high_rpm;
extern uint16_t low_rpm_level; // 低转速等级，单位千转每分钟
extern uint16_t high_rpm_level; // 高转速等级
extern uint16_t reverse_speed_threshold;

extern int32_t min_startup_duty;
extern int32_t startup_max_duty_cycle;
extern int32_t minimum_duty_cycle;
extern int32_t duty_cycle_maximum;

extern int16_t servo_low_threshold; // 舵机低阈值
extern int16_t servo_high_threshold; // 舵机高阈值
extern int16_t servo_neutral; // 舵机中性
extern uint8_t servo_dead_band; // 舵机死区

bool save_flash_nolib(uint8_t *dat, uint32_t length, uint32_t add);
/* Same write, but reports which step failed: 0 ok, 1 range, 2 erase, 3 write,
 * 4 read-back mismatch. The bus SAVE path needs that split to be diagnosable
 * at all: one status code per failure turned a hardware fault into a guess. */
uint8_t save_flash_detailed(uint8_t *dat, uint32_t length, uint32_t add,
                            uint8_t *fail_step);
void read_flash_bin(uint8_t *dat, uint32_t add, uint32_t out_buff_len);
#if DIRECT_APP_RELEASE_DEFAULTS
/* EEPROM-area-relative IAP transport (offsets 0x0000 / 0x0200 inside the
 * factory 1 KB EEPROM split program_eeprom_split=64512).  All three ops
 * (read/write/erase) go through IAP_CMD so they always address the exact same
 * physical sectors regardless of split size, matching SEEKFREE's AI8051U driver. */
void release_iap_read(uint8_t *dat, uint32_t offset, uint16_t length);
uint8_t release_iap_save(uint8_t *dat, uint16_t length, uint32_t offset,
                         uint8_t *fail_step);
#endif
void loadEEpromSettings(void);
void applyEEpromSettings(void);
void saveEEpromSettings(void);

#endif /* INC_EEPROM_H_ */
