/*
 * common.h
 *
 * AM32 2.21 跨模块共享符号。蓝本：docs/ref/AM32/Inc/common.h @ v2.21
 *
 * 已裁掉 STM32/AT32/WCH 专属的 current_GPIO_PORT / active_COMP 等，
 * 并把 2.21 全部全局量的 extern 声明集中在此（定义一律在 main.c）。
 * 类型与 2.21 main.c 的定义严格一致。
 */

#ifndef INC_COMMON_H_
#define INC_COMMON_H_

#include "mcu.h"
#include "eeprom.h"
#include "targets.h"

extern EEprom_t eepromBuffer;
extern uint32_t eeprom_address;
extern uint16_t TIMER1_MAX_ARR;
extern uint16_t tim1_arr;

/* ---- 输入 / 节流 ---- */
extern uint16_t adjusted_input;
extern uint8_t dshotcommand;
extern uint16_t armed_count_threshold;
extern uint8_t running;
extern uint16_t input;
extern volatile uint16_t newinput;
extern volatile char inputSet;
extern char dshot;
extern volatile char servoPwm;
extern volatile char armed;
extern char crawler_mode;
extern volatile char dshot_telemetry;
extern uint8_t last_dshot_command;
extern uint16_t zero_input_count;
extern uint16_t signaltimeout;
extern uint16_t battery_voltage;
extern int16_t actual_current;
extern int32_t consumed_current;
extern uint16_t ADC_raw_volts;
extern uint16_t ADC_raw_current;
extern int32_t input_override;
extern int32_t stall_protection_adjust;
extern uint16_t armed_timeout_count;
extern uint16_t low_voltage_count;
extern uint16_t e_rpm;
extern uint16_t k_erpm;
extern uint8_t drive_by_rpm;
extern char use_speed_control_loop;
extern int16_t use_current_limit_adjust;
extern char use_current_limit;
extern char low_rpm_throttle_limit;
extern char LOW_VOLTAGE_CUTOFF;
extern uint8_t PROCESS_ADC_FLAG;
extern volatile char send_telemetry;
extern char send_esc_info_flag;
extern char play_tone_flag;
extern char maximum_throttle_change_ramp;
extern int e_com_time;
extern uint16_t target_e_com_time;
extern uint16_t enter_sine_angle;
extern char startup_boost;
extern char reversing_dead_band;
extern char fast_accel;
extern int16_t Speed_pid_output;
extern volatile int16_t degrees_celsius;
extern volatile uint8_t temp_comp_pwm;
extern volatile uint32_t average_interval;
extern char EDT_ARM_ENABLE;
extern char EDT_ARMED;
extern uint8_t buffersize;
extern volatile uint8_t compute_dshot_flag;

/* ---- 占空比 / 刹车 ---- */
extern uint16_t prop_brake_duty_cycle;
extern volatile uint16_t duty_cycle;
extern uint16_t duty_cycle_setpoint;
extern uint16_t adjusted_duty_cycle;
extern uint16_t last_duty_cycle;
extern uint8_t max_duty_cycle_change;
extern char prop_brake_active;

/* ---- 换相 / BEMF ---- */
extern char forward;
extern volatile char rising;
extern char step;
extern char desync_check;
extern char old_routine;
extern char do_once_sinemode;
extern volatile uint8_t zcfound;
extern uint8_t desync_happened;
extern uint8_t filter_level;
extern uint8_t stuckcounter;
extern volatile uint8_t bemfcounter;
extern uint8_t bad_count;
extern uint8_t bad_count_threshold;
extern uint8_t min_bemf_counts_up;
extern uint8_t min_bemf_counts_down;
extern char bemf_timeout;
extern uint8_t bemf_timeout_happened;
extern uint8_t temp_advance;
extern uint8_t auto_advance_level;
extern char stepper_sine;
extern uint8_t changeover_step;
extern volatile uint32_t polling_mode_changeover;
extern volatile uint16_t lastzctime;
extern volatile uint16_t thiszctime;
extern volatile uint32_t zero_crosses;
extern uint16_t advance;
extern volatile uint16_t waitTime;
extern volatile uint32_t commutation_interval;
extern uint16_t commutation_intervals[6];
extern uint32_t last_average_interval;
extern int16_t phase_A_position;
extern int16_t phase_B_position;
extern int16_t phase_C_position;
extern uint16_t step_delay;
extern uint16_t gate_drive_offset;
extern int16_t pwmSin[];

/* ---- EEPROM 载入后的标定量 ---- */
extern uint8_t dead_time_override;
extern uint16_t motor_kv;
extern uint16_t low_cell_volt_cutoff;
extern uint16_t min_startup_duty;
extern uint16_t startup_max_duty_cycle;
extern uint16_t minimum_duty_cycle;
extern uint16_t stall_protect_minimum_duty;
extern uint16_t stall_protect_target_interval;
extern uint16_t throttle_max_at_low_rpm;
extern uint16_t throttle_max_at_high_rpm;
extern uint16_t low_rpm_level;
extern uint16_t high_rpm_level;
extern uint16_t reverse_speed_threshold;
extern uint16_t servo_low_threshold;
extern uint16_t servo_high_threshold;
extern uint16_t servo_neutral;
extern uint8_t servo_dead_band;

#endif /* INC_COMMON_H_ */
