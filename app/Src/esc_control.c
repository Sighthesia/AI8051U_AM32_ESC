#include "main.h"
#include "common.h"
#include "input.h"
#include "commutate.h"
#include "phaseouts.h"
#include "eeprom.h"
#include "peripherals.h"
#include "targets.h"
#include "esc_protocol.h"
#include "esc_control.h"

static esc_protocol xdata control;
static volatile esc_u8 xdata rx[64];
static volatile esc_u8 rx_head;
static volatile esc_u8 rx_tail;
static volatile esc_u8 rx_overflow;
static volatile esc_u8 ready;
static volatile esc_u8 emergency;
static volatile esc_u16 milliseconds;
static volatile esc_u16 lease_ms;
static volatile esc_u8 lease_active;
static esc_u8 divider;
static esc_u8 xdata tx[ESC_FRAME_SIZE];
static volatile esc_u8 tx_index;
static volatile esc_u8 tx_busy;

static void stop_motor(void)
{
    DRIVER_ENABLE_PIN = 0;
    PWMA_ENO = 0;
    armed = 0;
    running = 0;
    newinput = 0;
    adjusted_input = 0;
    input = 0;
    duty_cycle = 0;
    duty_cycle_setpoint = 0;
    last_duty_cycle = 0;
    prop_brake_active = 0;
    maskPhaseInterrupts();
    DISABLE_COM_TIMER_INT();
    allOff();
    SET_DUTY_CYCLE_ALL(0);
}

/*
  只读状态出口，给 app/Src/speed_debug.c 的 `?` 命令用。
  纯粹的取值，不碰任何判定分支 —— 功率级闸门（ESC_POWER_STAGE_ENABLE）
  仍然只在下面的 esc_control_poll() 里生效。
  协议层 faults 字节的位定义见 app/Inc/esc_protocol.h。
*/
unsigned char esc_control_faults(void)
{
    unsigned char faults = control.faults;
    if (!DRIVER_FAULT_PIN) {
        faults |= ESC_FAULT_DRIVER;
    }
    return faults;
}

void esc_uart_receive(unsigned char byte)
{
    esc_u8 next = (esc_u8)((rx_head + 1) & 63);
    if (next == rx_tail) {
        rx_overflow = 1;
        emergency |= ESC_FAULT_RX;
        DRIVER_ENABLE_PIN = 0;
        PWMA_ENO = 0;
    } else {
        rx[rx_head] = byte;
        rx_head = next;
    }
}

void esc_uart_tx_done(void)
{
    if (tx_busy && tx_index < ESC_FRAME_SIZE) {
        SBUF = tx[tx_index++];
    } else {
        tx_busy = 0;
    }
}

void esc_control_init(void)
{
    esc_protocol_init(&control, ESC_NODE_ADDRESS);
    rx_head = rx_tail = rx_overflow = 0;
    milliseconds = lease_ms = 0;
    lease_active = divider = emergency = 0;
    tx_busy = tx_index = 0;
    /* 纯串口控制：无 DShot / PWM 输入，固定走模拟量(舵机)标定路径 */
    servoPwm = 0;
    dshot = 0;
    inputSet = 1;
    stop_motor();
    ready = 1;
    ES = 1;
}

unsigned char esc_control_tick(void)
{
    if (!ready) {
        DRIVER_ENABLE_PIN = 0;
        PWMA_ENO = 0;
        return 0;
    }
    if (++divider >= (LOOP_FREQUENCY_HZ / 1000)) {
        divider = 0;
        milliseconds++;
        if (lease_active && lease_ms < ESC_TIMEOUT_MS) {
            lease_ms++;
        }
        if (lease_active && lease_ms >= ESC_TIMEOUT_MS) {
            emergency |= ESC_FAULT_TIMEOUT;
        }
    }
    if (!DRIVER_FAULT_PIN) {
        emergency |= ESC_FAULT_DRIVER;
    }
    if (emergency) {
        DRIVER_ENABLE_PIN = 0;
        PWMA_ENO = 0;
        return 0;
    }
    return 1;
}

/* 2.21 把 setInput() 收进了 main.c，这里显式声明以匹配其原型 */
void setInput(void);

void esc_control_poll(void)
{
    esc_u8 byte;
    esc_u8 reply;
    esc_u8 budget = 64;
    esc_u8 pending;
    esc_u8 previous_ea;
    esc_u16 now;
    esc_u16 status;
    previous_ea = EA;
    EA = 0;
    now = milliseconds;
    pending = emergency;
    emergency = 0;
    if (pending || rx_overflow) {
        rx_tail = rx_head;
        rx_overflow = 0;
        lease_active = 0;
    }
    EA = previous_ea;
    if (pending) {
        esc_protocol_trip(&control, pending);
    }
    esc_protocol_tick(&control, now, !DRIVER_FAULT_PIN);
    while (budget-- && rx_tail != rx_head) {
        byte = rx[rx_tail];
        rx_tail = (esc_u8)((rx_tail + 1) & 63);
        reply = esc_protocol_feed(&control, byte, now);
        if (control.refreshed) {
            previous_ea = EA;
            EA = 0;
            lease_ms = 0;
            lease_active = 1;
            EA = previous_ea;
        }
        if (reply && !tx_busy) {
            status = (esc_u16)((esc_u16)control.faults << 8);
            if (control.armed) status |= 1;
            if (running) status |= 2;
            if (ESC_POWER_STAGE_ENABLE) status |= 4;
            esc_frame(tx, ESC_NODE_ADDRESS, ESC_CMD_STATUS, status);
            previous_ea = EA;
            EA = 0;
            tx_index = 1;
            tx_busy = 1;
            TI = 0;
            SBUF = tx[0];
            EA = previous_ea;
        }
    }
    previous_ea = EA;
    EA = 0;
    if (!control.lease_valid) lease_active = 0;
    if (!control.armed || control.faults || emergency || !DRIVER_FAULT_PIN || !ESC_POWER_STAGE_ENABLE) {
        stop_motor();
    } else {
        /*
          S5: 协议里 armed 之后，主循环的 signaltimeout 超时分支
          （signaltimeout > LOOP_FREQUENCY_HZ>>1 就 allOff + NVIC_SystemReset）
          会在 0.5s 后把板子锁死。AM32 原本靠输入解码路径清这个计数，
          本移植没有输入通道，必须在这里清。
        */
        signaltimeout = 0;
        armed = 1;
        newinput = control.throttle ? (uint16_t)(control.throttle + 47) : 0;
        PWMA_ENO = 0x3F;
        DRIVER_ENABLE_PIN = 1;
    }
    EA = previous_ea;
    if (armed) setInput();
}
