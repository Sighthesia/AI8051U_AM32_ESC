/*
 * dshot.h
 *
 * 蓝本：docs/ref/AM32/Inc/dshot.h @ v2.21
 *
 * 本移植为「纯串口控制」，网表无 DShot/PWM 输入引脚，因此没有 DShot 物理层。
 * 2.21 的扩展遥测调度器逻辑保留，但驱动它的输入通道（computeDshotDMA ->
 * DShot 命令 13/14 置 dshot_extended_telemetry）在本目标上不可达，
 * 所以整条 EDT 链路目前是死代码：dshot_telem_frame 只被写入、无人读取。
 * 启用真实 DShot 输入时再把它接进 esc_control.c 的状态应答。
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
