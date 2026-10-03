/*
 * debug_uart.h —— 调试控制台（走控制总线 UART1 / P1.6 RX + P1.7 TX，115200 8N1）
 *
 * ⚠ 2026-10-03：从 P3.0/P3.1 的**软件 UART**（INT4 起始边沿 + TMR3 逐位）迁到
 *   硬件 UART1。迁移理由是硬性的，不是风格问题：
 *
 *   手册 §13.3「中断向量地址及同级中断优先级中断查询次序表」与 §13.4.3
 *   「中断优先级寄存器」给出：
 *     PX4  / PX4H   = IP2^4  / IP2H^4  → 属于 **INT4**（可设 0~3 级）
 *     PS3  / PS3H   = IP3^0  / IP3H^0  → 属于 **UART3**，不是 Timer3
 *     PS4  / PS4H   = IP3^1  / IP3H^1  → 属于 **UART4**，不是 Timer4
 *     Timer3 / Timer4 / INT2 / INT3 / Timer2 **没有优先级位，硬件固定 0 级**
 *   （厂商头 stc8051u_32bit.h:225/235 只给了 `sbit PX4 = IP2^4`，没写归属；
 *     归属必须查手册这两节。之前把 PX4 读成 TMR4 的、给 TMR3 写 PS3/PS3H
 *     的，两处都是错的。）
 *
 *   于是软件 UART 的两个中断 INT4（起始边沿）和 TMR3（位采样）**都固定 0 级**，
 *   和同样固定 0 级的 TMR4（20kHz 循环，占每 50µs 中的 27~55µs）**彼此无法
 *   抢占**：起始边沿最多被压掉一整个 ISR 时长，而起始位在 19200 下只有 52µs；
 *   位采样同样排队错位。**TMR3 的饥饿没有任何寄存器位能修** —— 软件 UART 在
 *   结构上就不可用，这就是「发得出去、一条命令都不回」的全部原因。
 *
 * 现在 P3.0/P3.1 完全交还给 ISP（不再被固件配成输出），调试口与飞控
 * KISS 油门总线**同线同波特率**，靠帧头 0x0F 与可打印 ASCII 的不相交来分流
 * （见 app/Src/esc_serial.c 的 escSerialPoll）。
 */
#ifndef INC_8051U_DEBUG_UART_H_
#define INC_8051U_DEBUG_UART_H_

#include "main.h"

/* 波特率统一用 uart.h 里的 BAUD_RATE（115200），与 KISS 帧同。
 * 不再单独定义 DEBUG_UART_BAUD —— 控制台和飞控在同一条线上，两者必须相等。 */

extern void debugUartInit(void);
extern void debugUartPoll(void);
/* 20kHz 中断调用：累计 1s 后置位，由主循环的 debugUartService() 实际发送。
 * 为什么不直接在中断里发：debugUartWriteByte() 可能因为 TX 环满而阻塞。 */
extern void debugUartTick(void);
/* 主循环调用：到点的每秒设备信息在这里发出。 */
extern void debugUartService(void);
extern uint8_t debugUartRead(uint8_t *byte);
extern void debugUartWriteByte(uint8_t byte);
extern void debugUartWriteText(const char *text);
extern void debugUartWriteUint(uint32_t value);
/* 发送缓冲是否已排空。escSoftwareReset() 在关中断复位前必须等它排空 ——
 * 发送由 UART1 的 TI 中断驱动，一旦 EA=0 那条线就永远发不出去（这条坑踩过：
 * 复位前排队的 RST 诊断行一个字节都没到主机，害我误判好几轮）。*/
extern uint8_t debugUartTxIdle(void);

/* escSerialPoll() 在「等帧头」状态下收到可打印 ASCII 时转发到这里。
 * 控制台有自己的 16 字节小环，避免一个命令的字节被 KISS 解析器吃掉。*/
extern void debugUartPushRx(uint8_t byte);

#endif /* INC_8051U_DEBUG_UART_H_ */
