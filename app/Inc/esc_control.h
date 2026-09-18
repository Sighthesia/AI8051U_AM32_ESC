#ifndef ESC_CONTROL_H
#define ESC_CONTROL_H

void esc_control_init(void);
void esc_control_poll(void);
unsigned char esc_control_tick(void);
void esc_uart_receive(unsigned char byte);
void esc_uart_tx_done(void);

#endif
