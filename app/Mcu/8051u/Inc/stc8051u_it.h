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

/*
  过零中断走 P4.1 端口边沿：peripherals.c 的 CMP_Init() 里
  `NIE = PIE = 0`（关专用比较器中断）、只 `P4INTE |= 0x02`，
  ISR 里也清的是 `P4INTF`。所以必须响应 P4 端口中断。

  为什么不直接写 INTERRUPT(P4INT_VECTOR)：C251 只接受 `interrupt 0..31`，
  P4INT_VECTOR = 41 会报 C168。这里把 ISR 实体挂到合法的 USER_VECTOR(13)
  -> 0x1000+8*13+3 = 0x106B，再由 Mcu/8051u/Src/interrupt_vectors.asm
  在硬件向量 0x1000+8*41+3 = 0x114B 处放一条 LJMP 指过来。
*/
#define CMP_IRQHandler(val)				CMP_ISR(val)  INTERRUPT(USER_VECTOR) USING(2)
#define TWENTY_KHZ_IRQHandler(val)		TMR4_ISR(val) INTERRUPT(TMR4_VECTOR)
#define COM_TIMER_IRQHandler(val)		TMR0_ISR(val) INTERRUPT(TMR0_VECTOR) USING(1)

#endif /* INC_STC8051U_IT_H_ */
