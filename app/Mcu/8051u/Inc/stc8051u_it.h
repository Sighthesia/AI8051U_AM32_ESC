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
 *     调试串口的软件 UART（INT4 起始边沿 + TMR3 逐位）因此两个中断都固定
 *     0 级，与同样固定 0 级的 TMR4 彼此无法抢占 —— 起始边沿最多被压掉一整个
 *     ISR 时长，而起始位只有 52µs。**没有任何寄存器位能修**，软件 UART 结构上
 *     不可用。2026-10-03 起调试控制台改走硬件 UART1，向量 16/19 随之删除。
 *
 *   **为什么换相链必须在 20kHz 循环之上**（2026-09-30 修正，原先排反了）：
 *   20kHz 循环干的是累加 5 个计数器、1kHz 门控跑 PID、爬升门控、占空比
 *   换算、两次 PWM 寄存器写 —— **抖几微秒没有任何后果**：计数器多一少一在
 *   50µs 尺度上无意义，PID 本身是 1kHz 的，抖 1µs 就被淹没了。
 *
 *   换相链（CMP 零交叉 → TMR0 换相定时）**直接决定换相时刻**，延迟就是扭矩
 *   损失，而换相间隔本身才 50µs。
 *
 *   原先的配法是 TMR4 级别 3、CMP 级别 1（PCMP=1, PCMPH=0），等于
 *   「零交叉要等整个 20kHz 循环跑完」。该循环占用率在 20%~90% 之间随
 *   是否跑 PID 浮动，所以零交叉延迟在 10µs~45µs 之间抖 —— 换相时刻跟着抖，
 *   而且是正反馈恶化（循环越满 → 零交叉越晚 → 越容易误判失步）。
 *   原注释还写着「比较器与换相定时器同级」，但 TMR0 是 PT0=1/PT0H=1=级别 3，
 *   自相矛盾。现已改为：CMP 提到级别 3，TMR4 保持它硬件固定的 0 级 ——
 *   **结果仍然是换相链在 20kHz 循环之上**，而且是硬件保证的。
 *
 *   本循环被换相链打断，对 AC-05 的「周期误差」实际没有影响：TMR4 是硬件
 *   定时器，无论上一圈什么时候跑完，每 50µs 都照常触发一次中断。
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
/* ⚠ 2026-10-03 删除：INT4_VECTOR(16) 与 TMR3_VECTOR(19) 原本属于 P3.0/P3.1
 *   的软件 UART。调试控制台已迁到 UART1（P1.6/P1.7），这两个向量不再使用。 */

/* ISR 名（与 Icey 一致，便于对照） */
extern void COM_TIMER_IRQHandler(void);
extern void CONTROL_UART_IRQHandler(void);
extern void ADC_IRQHandler(void);
extern void TWENTY_KHZ_IRQHandler(void);
extern void CMP_IRQHandler(void);

#endif /* INC_8051U_STC8051U_IT_H_ */
