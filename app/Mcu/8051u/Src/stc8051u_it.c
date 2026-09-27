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
#if ESC_DEBUG_CONSOLE
#include "debug_uart.h"
#endif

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

#if ESC_DEBUG_CONSOLE
/*
  ⚠ 采样中断率 = 波特率 x 过采样倍数，115200x8 时是 921.6kHz。
  默认 ESC_DEBUG_CONSOLE=0 就是因为它会饿死换相主循环。
*/
void DEBUG_UART_IRQHandler(void) INTERRUPT(31)
{
	DEBUG_UART_ISR();
}
#endif
