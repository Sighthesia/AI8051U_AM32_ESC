#ifndef MAIN_H
#define MAIN_H

#include "common.h"
#include "functions.h"
#include "mcu.h"

/* 本移植无 DShot/PWM/PPM 输入引脚（见网表），
   节流值由 esc_control.c 从控制串口注入 main.c 的 newinput。 */
extern uint8_t PROCESS_ADC_FLAG;
extern uint16_t ledcounter;
extern uint16_t one_khz_loop_counter;
extern uint16_t tenkhzcounter;
extern uint8_t eeprom_seeded;
extern uint16_t telem_ms_count;
extern uint8_t telemetry_interval_ms;
extern char cell_count;

extern fastPID speedPid;	// commutation speed loop time
extern fastPID currentPid;	// 1khz loop time
extern fastPID stallPid;	// 1khz loop time

extern void tenKhzRoutine(void);

#endif /* MAIN_H */
