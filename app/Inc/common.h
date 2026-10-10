#ifndef AM32_COMMON_H
#define AM32_COMMON_H
#include "nstdint.h"
#include "nstdbool.h"
#include "eeprom.h"
typedef struct fastPID { int32_t error; uint32_t Kp, Ki, Kd; int32_t integral, derivative, last_error, pid_output, integral_limit, output_limit; } fastPID;
extern EEprom_t eepromBuffer;
extern volatile uint16_t newinput;
extern volatile uint16_t input;
extern volatile uint16_t adjusted_input;
extern volatile uint16_t battery_voltage;
extern volatile uint16_t duty_cycle;
extern volatile uint16_t waitTime;
extern volatile uint16_t lastzctime;
extern volatile uint16_t thiszctime;
extern volatile uint32_t commutation_interval;
extern volatile uint32_t zero_crosses;
extern volatile uint8_t running;
extern volatile uint8_t armed;
extern volatile uint8_t cell_count;
extern volatile uint8_t step;
extern volatile uint8_t forward;
extern volatile uint8_t rising;
extern volatile uint8_t zcfound;
extern volatile uint8_t bemfcounter;
extern volatile uint8_t old_routine;
extern volatile uint16_t advance;
extern volatile uint16_t min_bemf_counts_up;
extern volatile uint16_t min_bemf_counts_down;
extern volatile uint16_t duty_cycle_setpoint;
extern volatile uint16_t last_duty_cycle;
extern volatile uint16_t adjusted_duty_cycle;
extern volatile uint16_t max_duty_cycle_change;
extern volatile uint16_t ramp_count;
extern volatile uint16_t one_khz_loop_counter;
extern volatile uint16_t armed_timeout_count;
extern volatile uint16_t zero_input_count;
extern volatile uint16_t brake_countdown;
extern volatile int16_t use_current_limit_adjust;
extern volatile int16_t actual_current;
extern volatile uint16_t signaltimeout;
extern volatile uint8_t input_tune_pending;
extern volatile uint8_t motor_start_pending;
extern volatile uint8_t motor_start_wait_ticks;
extern volatile uint8_t temp_comp_pwm;
extern uint16_t e_rpm;
extern volatile uint16_t esc_serial_frames_ok;
extern volatile uint16_t esc_serial_frames_bad;
#endif
