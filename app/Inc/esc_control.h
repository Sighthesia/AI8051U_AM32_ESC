#ifndef ESC_CONTROL_H
#define ESC_CONTROL_H

void esc_control_init(void);
void esc_control_poll(void);
unsigned char esc_control_tick(void);
/* 只读：协议层 faults | ESC_FAULT_DRIVER，不参与任何控制决策 */
unsigned char esc_control_faults(void);
void esc_uart_receive(unsigned char byte);
void esc_uart_tx_done(void);

#endif
