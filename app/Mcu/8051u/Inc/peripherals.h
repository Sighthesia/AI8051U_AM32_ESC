/*
 * peripherals.h —— 板级外设初始化入口契约（阶段 1 最小集）
 *
 * 阶段 1 只保留启动编排的两个入口声明；Task 2 在这里补齐 PWM/定时器/
 * 比较器/GPIO 的宏契约（契约形状对齐 docs/ref/AM32 的 peripherals.h）。
 */
#ifndef INC_8051U_PERIPHERALS_H_
#define INC_8051U_PERIPHERALS_H_

#include "main.h"
#include "targets.h"

void initCorePeripherals(void);
void enableCorePeripherals(void);

#endif /* INC_8051U_PERIPHERALS_H_ */
