/*
 * uart_bringup.h —— 硬件 UART1 归位 P3.0/P3.1 的最小自检
 *
 * ⚠ 这里两个入口都用 `S1_S = 0b00` 把 UART1 挪到**原生** P3.0/P3.1，
 *   与正常固件的 uart.c（`S1_S = 0b10` → P1.6/P1.7）**直接冲突**，
 *   所以它们必须与 ESC_DEBUG_UART_ENABLE / ESC_BRINGUP_LED 互斥
 *   （见 app/Inc/targets.h 的 #error）。它们只验串口，不初始化任何电机外设。
 */
#ifndef INC_8051U_UART_BRINGUP_H_
#define INC_8051U_UART_BRINGUP_H_

#include "main.h"

extern void uartBringupRun(void);

#endif /* INC_8051U_UART_BRINGUP_H_ */
