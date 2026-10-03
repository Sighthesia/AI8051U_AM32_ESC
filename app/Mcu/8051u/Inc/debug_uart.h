/*
 * debug_uart.h - P3.0/P3.1 software UART transport
 *
 * P1.6/P1.7 remain reserved for the flight-controller UART1/KISS bus.
 * This transport is a separate, low-rate bench/debug channel.
 */
#ifndef INC_8051U_DEBUG_UART_H_
#define INC_8051U_DEBUG_UART_H_

#include "main.h"

#define DEBUG_UART_BAUD  19200UL

extern void debugUartInit(void);
extern void debugUartPoll(void);
/* 20kHz 中断调用：累计 1s 后置位，由主循环的 debugUartService() 实际发送。
 * 为什么不直接在中断里发：debugUartWriteByte() 是自旋阻塞的。 */
extern void debugUartTick(void);
/* 主循环调用：到点的每秒设备信息在这里发出。 */
extern void debugUartService(void);
extern uint8_t debugUartRead(uint8_t *byte);
extern void debugUartWriteByte(uint8_t byte);
extern void debugUartWriteText(const char *text);
extern void debugUartWriteUint(uint32_t value);
/* 发送缓冲是否已排空。escSoftwareReset() 在关中断复位前必须等它排空 ——
 * 发送是 TMR3 中断驱动的，一旦 EA=0 那条线就永远发不出去（这条坑踩过：
 * 复位前排队的 RST 诊断行一个字节都没到主机，害我误判好几轮）。*/
extern uint8_t debugUartTxIdle(void);

/* ISR bodies are kept separate from the vector wrappers. */
extern void DEBUG_UART_EXTI_IRQHandler(void);
extern void DEBUG_UART_TIMER_IRQHandler(void);

#endif /* INC_8051U_DEBUG_UART_H_ */
