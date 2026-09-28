#ifndef DEBUG_UART_H
#define DEBUG_UART_H

#include "mcu.h"

/* 传输层：P3.0 = RX，P3.1 = TX，9600 8N1。
   上层（app/Src/speed_debug.c）只需要 init / rx_poll / read / write 四个入口。 */
void debug_uart_init(void);
void debug_uart_rx_poll(void);
void DEBUG_UART_ISR(void);
uint8_t debug_uart_read_byte(uint8_t *byte);
uint8_t debug_uart_write_byte(uint8_t byte);

#endif
