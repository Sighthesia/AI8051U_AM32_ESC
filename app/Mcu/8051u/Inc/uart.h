/*
 * uart.h —— UART1 收发接口契约（阶段 2：只定接口，实现在 Task 3）
 *
 * 控制总线 = UART1 重映射到 P1.6/P1.7（P_SW1 的 S1_S = 0b10），
 * 115200 8N1。P1.6 高阻无上下拉，P1.7 高速强推挽（见 board_gpio.c）。
 * P3.0/P3.1 交还 ISP，固件不配成应用输出。
 *
 * Task 3 在 uart.c 里实现 UART1_Init（TMR2 波特率发生器 + 中断收发环），
 * 其装值用下面的 BAUD_RATE_RELOAD（手册 §17.3 BRT 公式）。
 */
#ifndef INC_8051U_UART_H_
#define INC_8051U_UART_H_

#include "mcu.h"
#include "targets.h"

/* ⚠ 全程 32 位：40MHz/4/115200 先算再反减，16 位中间值会回绕。 */
#define BAUD_RATE_RELOAD \
    ((uint16_t)(0x10000UL - (CPU_FREQUENCY_MHZ * 1000000UL / 4UL / BAUD_RATE)))

extern void UART1_Init(void);

#endif /* INC_8051U_UART_H_ */
