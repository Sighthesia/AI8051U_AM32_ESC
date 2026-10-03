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

/* ESC_UART_SOFT_TEST=1/2：二分定位镜像的入口，永不返回。
 * ⚠ 名字里的「SOFT」指的是**历史**——它原本用 debug_uart.c 的软件 UART
 *   （TMR3 逐位 + INT4 起始边沿）。软件 UART 已于 2026-10-03 删除（INT4 与
 *   TMR3 都是硬件固定 0 级、无法避开 20kHz 循环，无寄存器位可修），
 *   现在这个入口走的是同一套「UART1 在 P3.0/P3.1 + 全轮询」的实现。
 *   入口名与开关名保留下来，是为了不破坏 tools/build-softtest.sh 与
 *   .skills/ 下的排障记录。 */
extern void softUartTestRun(void);

#endif /* INC_8051U_UART_BRINGUP_H_ */
