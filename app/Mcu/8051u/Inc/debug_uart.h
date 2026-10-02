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
extern uint8_t debugUartRead(uint8_t *byte);
extern void debugUartWriteByte(uint8_t byte);
extern void debugUartWriteText(const char *text);
extern void debugUartWriteUint(uint32_t value);

/* ISR bodies are kept separate from the vector wrappers. */
extern void DEBUG_UART_EXTI_IRQHandler(void);
extern void DEBUG_UART_TIMER_IRQHandler(void);

#endif /* INC_8051U_DEBUG_UART_H_ */
