/*
 * adc.h —— ADC 采样接口契约（Task 3 落地）
 *
 * 电流 P0.6/ADC14、母线 P1.0/ADC0，通道与引脚见 targets.h。
 * ADC_Init（软件启动 + 向量 5 中断取结果）在 adc.c；
 * `volatile uint16_t ADC_raw_volts` / `volatile uint16_t ADC_raw_current`
 * 是 ADC ISR 与 AM32 20kHz 路径之间的共享状态。
 *
 * ⚠⚠ 跨执行上下文：写者是 ADC 中断（adc.c 的 ADC_IRQHandler_body），
 *   读者是 AM32 移植层的 1kHz 分支（battery_voltage / 限流）。
 *   没有 volatile 时 C251 可以把读数缓存进寄存器跨过整个分支。
 *   定义与每一处 extern 视图必须一致（Task 4 的 verify-isr-shared-state.py
 *   基线）。
 */
#ifndef INC_8051U_ADC_H_
#define INC_8051U_ADC_H_

#include "mcu.h"

extern volatile uint16_t ADC_raw_volts;
extern volatile uint16_t ADC_raw_current;

extern void ADC_Init(void);
/* 由 20kHz 循环每 tick 调用：软件启动一次转换（两通道交替）。
 * 原 PWM 触发（ADC_EPWMT）方案实测不产生任何转换，见 adc.c 头部。 */
extern void ADC_StartNextConversion(void);

/* ADC 中断服务体（真正的 `interrupt 5` 包装在 stc8051u_it.c）。
 * 拆成两半是因为 C251 的 interrupt 函数必须直接写在 ISR 名字上。 */
extern void ADC_IRQHandler_body(void);

#endif /* INC_8051U_ADC_H_ */
