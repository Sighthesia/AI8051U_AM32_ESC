/*
 * stc8051u_it.h
 *
 *  Created on: 2024年12月1日
 *      Author: 17263
 */

#ifndef INC_STC8051U_IT_H_
#define INC_STC8051U_IT_H_

#include "mcu.h"
#include "targets.h"
#include "direct_app.h"

#if defined(AI8051U_DIRECT_APP) && DIRECT_APP_B1_COMPARATOR_CLOSED
/* Direct App + B1 判定通过：比较器自身中断（向量 21 / 00ABH）。
 * Keil C251 的 INTERRUPT(n) 只接受 0..31，P4.1 口中断（向量 41）无法编码，
 * 所以这条路径不用 CMPOE 把比较器结果送到 P4.1，P4.1 继续作状态灯。 */
#define CMP_IRQHandler(val)				CMP_ISR(val)  INTERRUPT(CMP_VECTOR) USING(2)
#else
/* 参考移植：比较器结果经 CMPOE 输出到 P4.1，用 P4.1 口中断（向量 41）。 */
#define CMP_IRQHandler(val)				CMP_ISR(val)  INTERRUPT(P4INT_VECTOR) USING(2)
#endif
#define TWENTY_KHZ_IRQHandler(val)		TMR4_ISR(val) INTERRUPT(TMR4_VECTOR)
#define COM_TIMER_IRQHandler(val)		TMR0_ISR(val) INTERRUPT(TMR0_VECTOR) USING(1)
#define EXIT_IRQHandler(val)			EXIT3_ISR(val) INTERRUPT(INT3_VECTOR)

#endif /* INC_STC8051U_IT_H_ */
