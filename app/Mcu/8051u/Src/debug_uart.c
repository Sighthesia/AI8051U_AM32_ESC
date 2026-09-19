#include "debug_uart.h"
#include "targets.h"

#define DEBUG_UART_OVERSAMPLE 8
#define DEBUG_UART_RELOAD ((uint16_t)(65536UL - ((CPU_FREQUENCY_MHZ * 1000000UL) / (BAUD_RATE * DEBUG_UART_OVERSAMPLE))))
#define DEBUG_UART_RX_MASK 0x0f
#define DEBUG_UART_TX_MASK 0x1f

static volatile uint8_t rx_buffer[16];
static volatile uint8_t rx_head, rx_tail, rx_state, rx_sample, rx_bits, rx_data;
static volatile uint8_t tx_buffer[32];
static volatile uint8_t tx_head, tx_tail, tx_state, tx_sample, tx_bits, tx_data;

static void debug_uart_timer_reload(void)
{
    T11H = DEBUG_UART_RELOAD >> 8;
    T11L = DEBUG_UART_RELOAD;
}

void debug_uart_init(void)
{
    P3_MODE_IN_HIZ(0x01);
    P3_MODE_OUT_PP(0x02);
    P31 = 1;
    rx_head = rx_tail = rx_state = rx_sample = rx_bits = rx_data = 0;
    tx_head = tx_tail = tx_state = tx_sample = tx_bits = tx_data = 0;
    T11CR &= 0xf3;
    T11CR |= 0x10;
    T11PS = 0;
    debug_uart_timer_reload();
    T11CR |= 0x80;
    T11CR |= 0x02;
}

void DEBUG_UART_ISR(void)
{
    uint8_t next;

    debug_uart_timer_reload();
    if (rx_state == 0) {
        if (!P30) {
            rx_state = 1;
            rx_sample = 0;
            rx_bits = 0;
            rx_data = 0;
        }
    } else if (rx_state == 1) {
        if (++rx_sample >= 4) {
            rx_sample = 0;
            rx_state = 2;
        }
    } else if (++rx_sample >= DEBUG_UART_OVERSAMPLE) {
        rx_sample = 0;
        if (rx_bits < 8) {
            if (P30) rx_data |= (uint8_t)(1 << rx_bits);
            rx_bits++;
        } else {
            if (P30) {
                next = (uint8_t)((rx_head + 1) & DEBUG_UART_RX_MASK);
                if (next != rx_tail) {
                    rx_buffer[rx_head] = rx_data;
                    rx_head = next;
                }
            }
            rx_state = 0;
        }
    }

    if (tx_state == 0) {
        if (tx_tail != tx_head) {
            tx_data = tx_buffer[tx_tail];
            tx_tail = (uint8_t)((tx_tail + 1) & DEBUG_UART_TX_MASK);
            P31 = 0;
            tx_state = 1;
            tx_sample = 0;
            tx_bits = 0;
        }
    } else if (++tx_sample >= DEBUG_UART_OVERSAMPLE) {
        tx_sample = 0;
        if (tx_state == 1) {
            P31 = (tx_data >> tx_bits) & 1;
            tx_bits++;
            if (tx_bits >= 8) tx_state = 2;
        } else {
            P31 = 1;
            tx_state = 0;
        }
    }
}

uint8_t debug_uart_read_byte(uint8_t *byte)
{
    if (rx_tail == rx_head) return 0;
    *byte = rx_buffer[rx_tail];
    rx_tail = (uint8_t)((rx_tail + 1) & DEBUG_UART_RX_MASK);
    return 1;
}

uint8_t debug_uart_write_byte(uint8_t byte)
{
    uint8_t next = (uint8_t)((tx_head + 1) & DEBUG_UART_TX_MASK);
    if (next == tx_tail) return 0;
    tx_buffer[tx_head] = byte;
    tx_head = next;
    return 1;
}
