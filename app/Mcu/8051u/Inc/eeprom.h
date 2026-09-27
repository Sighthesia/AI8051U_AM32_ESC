/*
 * eeprom.h
 *
 * AM32 2.21 EEPROM v4 布局 + AI8051U flash 访问接口
 *
 * 布局蓝本：docs/ref/AM32/Inc/eeprom.h @ v2.21
 * 移植蓝本：docs/ref/Icey7122_AM32_AI8051U (AM32 2.18 port)
 *
 * 注意：C251（C90）不支持 union 里的匿名 struct 成员，因此 2.21 上游的
 * `eepromBuffer.<field>` 写法在本移植里等价写成 `eepromBuffer.eeppack.<field>`
 * （沿用 2.18 移植的命名），字段与 2.21 完全一致。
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
	AUTO_IN = 0,
	DSHOT_IN = 1,
	SERVO_IN = 2,
	SERIAL_IN = 3,
	EDTARM_IN = 4,
	DRONECAN_IN = 5,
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
        uint8_t max_ramp;    //5 0.1% per ms to 25% per ms
        uint8_t minimum_duty_cycle; //6  0.2% to 51 percent
        uint8_t disable_stick_calibration; //7
        uint8_t absolute_voltage_cutoff;  //8  voltage level 1 to 100 in 0.5v increments
        uint8_t current_P; //9  0-255
        uint8_t current_I; //10 0-255
        uint8_t current_D; //11 0-255
        uint8_t active_brake_power; //12  1-5 percent duty cycle
        uint8_t brake_on_zero_throttle; //13 brake behavior when throttle is 0 but motor is still rotating
        char reserved_eeprom_3[3]; //14-16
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
        uint8_t brake_on_stop; // 28  brake behavior after rotation has stopped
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
    } eeppack;
    uint8_t buffer[192];
} EEprom_t;

/* ---- AI8051U flash 访问（IAP 直写） ---- */
bool save_flash_nolib(uint8_t *dat, uint32_t length, uint32_t add);
void read_flash_bin(uint8_t *dat, uint32_t add, uint32_t out_buff_len);

#endif /* INC_EEPROM_H_ */
