/*
 * stc8051u_it.c
 *
 * 中断服务例程。蓝本：docs/ref/Icey7122_AM32_AI8051U (AM32 2.18 C251 移植)
 *
 * 2.21 移植变化：网表无 DShot/PWM 输入引脚，原先的 PWMB 输入捕获中断
 * (IC_IRQHandler) 与 DShot 回读输出 (EXIT_IRQHandler) 全部移除。
 */
#include "main.h"
#include "stc8051u_it.h"
#include "functions.h"
#include "phaseouts.h"
#include "commutate.h"
#include "peripherals.h"
#include "debug_uart.h"

void CMP_IRQHandler(void)
{
	interruptRoutine();
	P4INTF = 0x00;
}

void TWENTY_KHZ_IRQHandler(void)
{
	tenKhzRoutine();
}

void COM_TIMER_IRQHandler(void)
{
	PeriodElapsedCallback();
}

void DEBUG_UART_IRQHandler(void) INTERRUPT(31)
{
	DEBUG_UART_ISR();
}
