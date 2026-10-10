/*
 * main.h —— app 层对外的公共入口
 *
 * 阶段 1 的骨架：本文件把 MCU 类型/寄存器抽象（mcu.h）与板载硬件常量
 * （targets.h）缝在一起，给后续 Task 2 的 board HAL 和 Task 4 的 AM32
 * 核心提供稳定的包含契约。
 */
#ifndef INC_MAIN_H_
#define INC_MAIN_H_

#include "mcu.h"       /* INTERRUPT、__enable_irq、定时器读写、PWM 寄存器组 */
#include "targets.h"   /* CPU_FREQUENCY_MHZ 等板载常量 */

#if ESC_POWER_BRINGUP_ENABLE
extern bit powerBringupHandleCommand(char *command, char *response);
#endif

#endif /* INC_MAIN_H_ */
