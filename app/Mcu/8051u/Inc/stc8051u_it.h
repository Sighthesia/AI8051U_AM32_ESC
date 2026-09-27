/*
 * stc8051u_it.h
 *
 * 中断向量代理。蓝本：docs/ref/Icey7122_AM32_AI8051U (AM32 2.18 C251 移植)
 *
 * 优先级分级（using）：
 *   using(2) 比较器过零中断（CMP）—— 最高，紧跟换相
 *   using(1) 换相定时器中断（T0）
 *   默认      20kHz 主循环（T4）、调试串口（T11）
 */

#ifndef INC_STC8051U_IT_H_
#define INC_STC8051U_IT_H_

#include "mcu.h"
#include "targets.h"

#define CMP_IRQHandler(val)				CMP_ISR(val)  INTERRUPT(USER_VECTOR) USING(2)
#define TWENTY_KHZ_IRQHandler(val)		TMR4_ISR(val) INTERRUPT(TMR4_VECTOR)
#define COM_TIMER_IRQHandler(val)		TMR0_ISR(val) INTERRUPT(TMR0_VECTOR) USING(1)

#endif /* INC_STC8051U_IT_H_ */
