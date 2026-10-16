/*
 * stc8051u_it.h —— 中断向量分配
 *
 * 本工程全部向量落在 0..31，**不需要任何汇编跳板**。
 * 依据：手册 §13 的中断表 + 厂商头 stc8051u_32bit.h 的向量号，
 * 每个向量 n 落在 程序基址 + 8n + 3（uvproj 的 INTVECTOR(0x0000)）。
 *
 * 优先级与寄存器组（C251 只有 4 级优先级）：
 *
 *   级别 3（最高）CMP   零交叉              bank 2
 *                 TMR0  换相定时 COM_TIMER  bank 0
 *   级别 2        ADC   电流/电压            bank 1 ┐ 同级 → 互不抢占
 *                 UART1 控制总线收发         bank 1 ┘
 *   级别 0（固定）TMR4  20kHz 主循环         bank 2 ⚠ 硬件没有优先级位
 *
 *   ⚠⚠ 手册 §13.3 查询次序表 + §13.4.3 优先级寄存器：**Timer2 / INT2 /
 *     INT3 / Timer3 / Timer4 都没有优先级位，硬件固定 0 级**。厂商头只给
 *     位地址不给归属，归属必须查手册：
 *       PX4/PX4H → INT4（不是 Timer4）
 *       PS3/PS3H → UART3（不是 Timer3）
 *       PS4/PS4H → UART4（不是 Timer4）
 *     软件 UART（INT4 起始边沿 + TMR3 逐位）因此两个中断都固定 0 级，
 *     与同样固定 0 级的 TMR4 彼此无法抢占 —— 起始边沿最多被压掉一整个
 *     ISR 时长，而起始位只有 52µs。**没有任何寄存器位能修**。向量 16/19
 *     因此不再定义任何处理器。
 */
#ifndef INC_8051U_STC8051U_IT_H_
#define INC_8051U_STC8051U_IT_H_

#include "main.h"

/* 中断源 -> 向量号的映射（厂商头的 _VECTOR 常量就是向量号本身） */
#define COM_TIMER_VECTOR        TMR0_VECTOR        /* 1  */
#define CONTROL_UART_VECTOR     UART1_VECTOR       /* 4  */
#define ADC_SAMPLE_VECTOR       ADC_VECTOR         /* 5  */
#define TWENTY_KHZ_VECTOR       TMR4_VECTOR        /* 20 */
#define BEMF_COMP_VECTOR        CMP_VECTOR         /* 21 */

/* ISR 名（与参考工程一致，便于对照） */
extern void COM_TIMER_IRQHandler(void);
#if !ESC_MINIMAL_ENGINE
extern void CONTROL_UART_IRQHandler(void);
extern void ADC_IRQHandler(void);
#endif
extern void TWENTY_KHZ_IRQHandler(void);
extern void CMP_IRQHandler(void);

#endif /* INC_8051U_STC8051U_IT_H_ */
