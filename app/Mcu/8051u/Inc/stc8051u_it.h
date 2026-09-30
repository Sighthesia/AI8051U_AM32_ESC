/*
 * stc8051u_it.h —— 中断向量分配
 *
 * ⚠ 本工程**全部向量都落在 0..31**，因此不需要任何汇编跳板
 *   （没有 interrupt_vectors.asm，也没有借用 USER_VECTOR=13）。
 *   依据：手册 §13 的中断表 + 厂商头 stc8051u_32bit.h 的向量号，
 *   每个向量 n 落在 程序基址 + 8n + 3（uvproj 的 INTVECTOR(0x0000)）。
 *
 *   核对方法：编译后 `grep '?PR?IV?' app/Listings/AM32_AI8051U.map`，
 *   每个 ISR 的入口应等于 0xFF0000 + 8n + 3。
 *
 * 优先级与寄存器组（C251 只有 4 组寄存器组，5 个 ISR 必须有一对共用）：
 *
 *   级别 3（最高）TMR4  20kHz 主循环        bank 0（独占）
 *   级别 1        TMR0  换相定时 COM_TIMER  bank 1 ┐ 同级 → 互不抢占，
 *                 UART1 控制总线接收        bank 1 ┘ 共用 bank 1 是安全的
 *                 CMP   零交叉               bank 2
 *                 ADC   电流/电压            bank 3
 *
 *   为什么 20kHz 循环必须最高：它的周期是固定的 50µs，AC-05 要求
 *   周期误差 < 5%。若被换相链抢走一个 COM_TIMER 中断（约 2µs），
 *   就是 4% 的相位误差，再多一次就超标。
 *   换相链内部（CMP → COM_TIMER）同级，互不抢占，延迟有界。
 *   ADC 优先级 PADC 只有 1 位（级别 2），可被级别 3 抢占 —— 正确。
 *
 * 归属：代理 A（硬件层）。
 */
#ifndef INC_8051U_STC8051U_IT_H_
#define INC_8051U_STC8051U_IT_H_

#include "main.h"
#include "targets.h"

/* 中断源 -> 定时器/外设的映射（见 peripherals.h 的分工说明） */
#define COM_TIMER_VECTOR        TMR0_VECTOR        /* 1  */
#define INTERVAL_TIMER_VECTOR   TMR1_VECTOR        /* 3  */
#define CONTROL_UART_VECTOR     UART1_VECTOR       /* 4  */
#define ADC_SAMPLE_VECTOR       ADC_VECTOR         /* 5  */
#define TWENTY_KHZ_VECTOR       TMR4_VECTOR        /* 20 */
#define BEMF_COMP_VECTOR        CMP_VECTOR         /* 21 */

/* ISR 名（与 Icey 一致，便于对照） */
extern void COM_TIMER_IRQHandler(void);
extern void CONTROL_UART_IRQHandler(void);
extern void ADC_IRQHandler(void);
extern void TWENTY_KHZ_IRQHandler(void);
extern void CMP_IRQHandler(void);

#endif /* INC_8051U_STC8051U_IT_H_ */
