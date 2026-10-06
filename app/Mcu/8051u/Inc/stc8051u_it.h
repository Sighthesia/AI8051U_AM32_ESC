/*
 * stc8051u_it.h —— ISR 声明与共享状态（阶段 1 骨架）
 *
 * 阶段 1 没有中断入口：5 个运行期 ISR（TMR0 向量 1 / UART1 向量 4 /
 * ADC 向量 5 / TMR4 向量 20 / CMP 向量 21）与它们的 volatile 共享
 * 状态契约由 Task 3 一次性建立。
 */
#ifndef INC_8051U_STC8051U_IT_H_
#define INC_8051U_STC8051U_IT_H_

#include "main.h"

#endif /* INC_8051U_STC8051U_IT_H_ */
