#ifndef DEBUG_UART_H
#define DEBUG_UART_H

#include "mcu.h"

void debug_uart_init(void);
void DEBUG_UART_ISR(void);
uint8_t debug_uart_read_byte(uint8_t *byte);
uint8_t debug_uart_write_byte(uint8_t byte);

#endif
