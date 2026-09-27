/*
 * dshot.h
 *
 * 蓝本：docs/ref/AM32/Inc/dshot.h @ v2.21
 *
 * 本移植为「纯串口控制」，网表无 DShot/PWM 输入引脚，因此没有 DShot 物理层。
 * 2.21 的扩展遥测调度器保留，输出改为写入 esc_telemetry_* 变量，
 * 由 app/Src/esc_control.c 在状态应答里带回。
 */

#ifndef INC_DSHOT_H_
#define INC_DSHOT_H_

#include "main.h"

void make_dshot_package(uint16_t com_time);

extern void playInputTune(void);
extern void playInputTune2(void);
extern void playBeaconTune3(void);
extern void saveEEpromSettings(void);

/* dshot_telemetry / armed / commutation_interval 由 common.h 声明 */

/* 无 DShot 物理层：扩展遥测帧只落在内存里 */
extern uint16_t dshot_telem_frame;

#endif /* INC_DSHOT_H_ */
