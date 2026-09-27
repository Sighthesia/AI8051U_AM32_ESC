/*
 * signal.h
 *
 * 蓝本：docs/ref/AM32/Inc/signal.h @ v2.21
 *
 * 本移植为「纯串口控制」，无 DShot / PPM / PWM 输入捕获通道，
 * 以下接口全部退化为空实现，节流值由 app/Src/esc_control.c 注入 newinput。
 */

#ifndef INC_SIGNAL_H_
#define INC_SIGNAL_H_

#include "main.h"

/* servoPwm / dshot / send_telemetry / inputSet / crawler_mode 由 common.h 声明 */

extern uint16_t servo_low_threshold;
extern uint16_t servo_high_threshold;
extern uint16_t servo_neutral;
extern uint8_t servo_dead_band;

#endif /* INC_SIGNAL_H_ */
