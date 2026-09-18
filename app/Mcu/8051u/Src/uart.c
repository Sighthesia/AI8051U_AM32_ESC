#include "uart.h"
#include "esc_control.h"

void UART1_Init(void)
{
    ES = 0;
    DMA_UR1R_CR = 0;
    DMA_UR1T_CR = 0;
    CONTROL_TX_PIN = 1;
    gpio_mode_set(CONTROL_PORT, CONTROL_RX_MODE_PIN, GPIO_Mode_IN_FLOATING);
    gpio_mode_set(CONTROL_PORT, CONTROL_TX_MODE_PIN, GPIO_Mode_Out_PP);
    P_SW1 = (P_SW1 & 0x3F) | 0x80;
    SCON = 0x50;
    USARTCR2 = 0;
    AUXR &= ~0x10;
    AUXR |= 0x05;
    TM2PS = 0;
    T2L = BAUD_RATE_RELOAD;
    T2H = BAUD_RATE_RELOAD >> 8;
    AUXR |= 0x10;
    RI = TI = 0;
}

void control_uart_isr(void) INTERRUPT(UART1_VECTOR)
{
    if (RI) {
        unsigned char byte = SBUF;
        RI = 0;
        esc_uart_receive(byte);
    }
    if (TI) {
        TI = 0;
        esc_uart_tx_done();
    }
}

char putchar(char c)
{
    return c;
}
