#ifndef AM32_EEPROM_H
#define AM32_EEPROM_H
#include "nstdint.h"
typedef struct { uint8_t major; uint8_t minor; } EEVersion_t;
typedef struct { uint8_t low_threshold; uint8_t high_threshold; uint8_t neutral; uint8_t dead_band; } EEServo_t;
typedef struct { uint8_t temperature; uint8_t current; } EELimits_t;
typedef struct { uint8_t can_node; uint8_t esc_index; uint8_t require_arming; uint8_t telem_rate; uint8_t require_zero_throttle; uint8_t filter_hz; uint8_t debug_rate; uint8_t term_enable; uint8_t reserved[8]; } EECan_t;
typedef struct {
    uint8_t reserved_0; uint8_t eeprom_version; uint8_t reserved_1;
    EEVersion_t version;
    uint8_t max_ramp; uint8_t minimum_duty_cycle; uint8_t disable_stick_calibration;
    uint8_t absolute_voltage_cutoff; uint8_t current_P; uint8_t current_I; uint8_t current_D;
    uint8_t active_brake_power; uint8_t brake_on_zero_throttle; uint8_t reserved_eeprom_3[3];
    uint8_t dir_reversed; uint8_t bi_direction; uint8_t use_sine_start; uint8_t comp_pwm;
    uint8_t variable_pwm; uint8_t stuck_rotor_protection; uint8_t advance_level; uint8_t pwm_frequency;
    uint8_t startup_power; uint8_t motor_kv; uint8_t motor_poles; uint8_t brake_on_stop;
    uint8_t stall_protection; uint8_t beep_volume; uint8_t telemetry_on_interval;
    EEServo_t servo;
    uint8_t low_voltage_cut_off; uint8_t low_cell_volt_cutoff; uint8_t rc_car_reverse;
    uint8_t use_hall_sensors; uint8_t sine_mode_changeover_thottle_level; uint8_t drag_brake_strength;
    uint8_t driving_brake_strength; EELimits_t limits; uint8_t sine_mode_power; uint8_t input_type;
    uint8_t auto_advance; uint8_t tune[128]; EECan_t can;
} EEpromFields_t;
typedef union { EEpromFields_t fields; uint8_t buffer[192]; } EEprom_t;
extern EEprom_t eepromBuffer;
void loadEEpromSettings(void);
void saveEEpromSettings(void);
void read_flash_bin(void);
void save_flash_nolib(void);
#endif
