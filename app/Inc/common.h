#ifndef AM32_COMMON_H
#define AM32_COMMON_H
#include "nstdint.h"
#include "nstdbool.h"
#include "eeprom.h"
typedef struct fastPID { int32_t error; uint32_t Kp, Ki, Kd; int32_t integral, derivative, last_error, pid_output, integral_limit, output_limit; } fastPID;
extern EEprom_t eepromBuffer;
extern volatile uint16_t newinput;
extern uint16_t input, adjusted_input, battery_voltage;
extern volatile uint16_t duty_cycle, waitTime, lastzctime, thiszctime;
extern volatile uint32_t commutation_interval, zero_crosses;
extern uint8_t running, armed, cell_count, step, forward, rising, zcfound, bemfcounter;
extern volatile uint16_t signaltimeout;
extern volatile uint8_t temp_comp_pwm;
extern int16_t actual_current;
extern uint16_t e_rpm;
#endif
