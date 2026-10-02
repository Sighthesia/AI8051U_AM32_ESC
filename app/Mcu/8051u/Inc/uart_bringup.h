/*
 * uart_bringup.h —— 硬件 UART1 归位 P3.0/P3.1 的最小自检
 */
#ifndef INC_8051U_UART_BRINGUP_H_
#define INC_8051U_UART_BRINGUP_H_

#include "main.h"

extern void uartBringupRun(void);

/* ESC_UART_SOFT_TEST=1：软件 UART 的最小环境二分测试，永不返回。 */
extern void softUartTestRun(void);

#endif /* INC_8051U_UART_BRINGUP_H_ */