#ifndef UART_H
#define UART_H

#include "mcu.h"
#include "targets.h"

#define BAUD_RATE_RELOAD	(uint16_t)(0x10000 - ((CPU_FREQUENCY_MHZ * 1000000) / 4 / BAUD_RATE))

extern void UART1_Init(void);
#if ESC_BUS_EXTERNAL_RX
void escbusUartRxStart(void);
uint8_t escbusUartRxOverflow(void);
uint8_t escbusUartRxRead(uint8_t *byte);
/*
 * 整帧一次交给 TI 中断推进（每个字节一次中断），所以 22 字节在 484 us
 * 内发完（500 kbaud、8-O-1 下 22 us/字节），而不是 22 个主环 tick 的 1.1 ms。
 *
 * 返回 1 = 已开始发送，0 = 上一帧还没发完或参数非法（1..32 字节）。
 * 发送期间 P1.7 是开漏输出（只拉低），最后一字节进入停止位后立刻放回
 * 高阻输入：那条线经 BAT54 与飞控共用，推挽驱动会两边对推。
 */
uint8_t escbusUartTxStart(const uint8_t *buf, uint8_t len);
uint8_t escbusUartTxBusy(void);
void escbusUartTxPoll(void);
#endif

#endif // !UART_H
