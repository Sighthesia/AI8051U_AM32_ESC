/*
 * adc.h —— ADC 采样接口契约（阶段 2：只定接口，实现在 Task 3）
 *
 * 电流 P0.6/ADC14、母线 P1.0/ADC0，通道与引脚见 targets.h。
 * Task 3 在 adc.c 里实现 ADC_Init（PWMA 更新事件触发 + 向量 5 中断
 * 轮换通道），并定义 `volatile uint16_t ADC_raw_volts` /
 * `volatile uint16_t ADC_raw_current` 两个 ISR 共享值。
 * 本阶段只声明 ADC_Init，以固定 board_init.c 的插入点。
 */
#ifndef INC_8051U_ADC_H_
#define INC_8051U_ADC_H_

#include "mcu.h"

extern void ADC_Init(void);

#endif /* INC_8051U_ADC_H_ */
