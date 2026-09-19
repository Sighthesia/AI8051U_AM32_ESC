#include "speed_debug.h"
#include "debug_uart.h"
#include "main.h"

static char line[16];
static uint8_t line_length;
static uint8_t discard_line;
static uint8_t periodic;
static uint16_t last_period;

static void send_text(const char *text)
{
    while (*text) debug_uart_write_byte((uint8_t)*text++);
}

static void send_rpm(void)
{
    char digits[10];
    uint16_t current_e_rpm;
    uint32_t rpm;
    uint8_t count = 0;

    EA = 0;
    current_e_rpm = e_rpm;
    EA = 1;
    rpm = (uint32_t)current_e_rpm * 10;

    send_text("RPM=");
    if (!rpm) {
        debug_uart_write_byte('0');
    } else {
        while (rpm) {
            digits[count++] = (char)('0' + (rpm % 10));
            rpm /= 10;
        }
        while (count) debug_uart_write_byte((uint8_t)digits[--count]);
    }
    send_text("\r\n");
}

static uint8_t line_is(const char *text)
{
    uint8_t index = 0;
    while (text[index] && index < line_length) {
        if (line[index] != text[index]) return 0;
        index++;
    }
    return text[index] == 0 && index == line_length;
}

static void process_line(void)
{
    if (line_is("RPM?")) {
        send_rpm();
    } else if (line_is("START")) {
        periodic = 1;
        send_text("OK\r\n");
    } else if (line_is("STOP")) {
        periodic = 0;
        send_text("OK\r\n");
    } else {
        send_text("ERR\r\n");
    }
}

void speed_debug_init(void)
{
    line_length = 0;
    discard_line = 0;
    periodic = 0;
    last_period = 0;
}

void speed_debug_poll(void)
{
    uint8_t byte;
    uint8_t budget = 32;

    while (budget-- && debug_uart_read_byte(&byte)) {
        if (byte == '\r') {
            if (!discard_line) process_line();
            line_length = 0;
            discard_line = 0;
        } else if (byte != '\n') {
            if (line_length < sizeof(line) - 1 && !discard_line) {
                line[line_length++] = (char)byte;
            } else {
                discard_line = 1;
            }
        }
    }

    if (periodic && (uint16_t)(tenkhzcounter / 2000) != last_period) {
        last_period = (uint16_t)(tenkhzcounter / 2000);
        send_rpm();
    }
}
