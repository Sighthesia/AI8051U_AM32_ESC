/*
 * uart.c —— 控制总线：UART1 重映射到 P1.6(RX) / P1.7(TX)
 *
 * 蓝本：docs/ref/Icey7122_AM32_AI8051U/.../Mcu/8051u/Src/uart.c
 * 寄存器依据：手册 §3.1.1（S1_S 脚切换）、§13.5.1（UART1 中断）、§17.3（波特率）
 *
 * 归属：代理 A（硬件层）。
 */
#include "uart.h"
#include "main.h"
#include "targets.h"
#include "peripherals.h"

/* RX 环形缓冲。索引取 5 位，容量必须是 2 的幂（这里 32）。 */
static uint8_t rx_buf[ESC_UART_RX_BUFFER_SIZE];
static volatile uint8_t rx_head = 0;   /* 中断写入 */
static volatile uint8_t rx_tail = 0;   /* 主循环读出 */
static volatile uint8_t rx_drop = 0;   /* 溢出丢弃计数（诊断用） */
#define RX_MASK   (ESC_UART_RX_BUFFER_SIZE - 1U)

void UART1_Init(void)
{
    /* 引脚切换：手册 §3.1.1，**S1_S 在 P_SW1（A2H）的 b7:b6**，不是 P_SW2。
     *   S1_S = 0b10 → RxD = P1.6, TxD = P1.7        ← 网表的 CTRL_RX / CTRL_TX
     * 复位值 P_SW1 = nn00_0000，即默认 P3.0/P3.1，必须显式改。 */
    P_SW1 = (unsigned char)((P_SW1 & 0x3F) | 0x80);

    /* SCON = 0x50：手册 §17.3.1，SM1=0/SM0=1 → 模式 0 = 8 位数据可变波特率，
     * 即 8N1 一帧 10 位（1 起始 + 8 数据 + 1 停止）；REN=1 允许接收。 */
    SCON = 0x50;

    /* 波特率发生器用 **TMR2**（不能用 TMR1 —— TMR1 是换相间隔计时器）。
     * 手册 §17.3 的 UART1 模式 0 范例：
     *     BRT = 65536 - (FOSC/baud + 2)/4
     *     S1BRT = 1;  T2x12 = 1;  T2R = 1;
     * 40MHz / 115200 → BRT = 65536 - (347+2)/4 = 65536 - 87 = 0xFFA9
     * 实际波特率 = 40e6/(4*87) = 114942.5，误差 -0.22%。 */
    AUXR |= 0x01;                              /* S1BRT = 1 → TMR2 做波特率发生器 */
    T2_CT = 0;                                 /* TMR2 作定时器，不是计数器 */
    AUXR |= 0x04;                              /* T2x12 = 1 → 1T 模式 */
    T2H  = (uint8_t)(BAUD_RATE_RELOAD >> 8);
    T2L  = (uint8_t)(BAUD_RATE_RELOAD & 0xFF);
    T2R  = 1;

    rx_head = 0;
    rx_tail = 0;
    TI = 0;
    RI = 0;

    ES = 1;      /* IE[4]，使能 UART1 中断（向量 4） */

    /* 优先级：级别 2（IP.PS=0, IPH.PSH=1 → 位对 (PSH,PS)=(1,0)=2 级）。
     *
     * ⚠ 原来写的是 `PS = 1; PSH = 0;` → 级别 1。它与 ADC 共用寄存器组 1，
     *   而 ADC 是 `PADC = 1` → 单 bit，固定 2 级 —— 两者优先级不同却共用
     *   一个寄存器组，ADC 抢占 UART1 时会把 UART1 ISR 的寄存器踩烂
     *   （8051 只在中断进入/返回时压栈/弹栈保存寄存器组）。
     *   现在同为 2 级，互不抢占，同组才安全。级别 2 也仍高于 20kHz 循环
     *   所在的 3 级之上的…见 stc8051u_it.c 顶部的完整分配表。 */
    PS  = 0;
    PSH = 1;
}

/* ------------------------------------------------------------------ *
 * 收发
 * ------------------------------------------------------------------ */

void escSerialRxIsr(void)
{
    uint8_t b;

    if (RI) {
        RI = 0;
        b = SBUF;
        /* 满了就丢新字节。丢字节比覆盖未读字节安全：帧头被覆盖会让
         * 上层的校验失败并丢弃整帧，语义清晰。
         * ⚠ 必须先读 SBUF（RX 标志的清除靠读 SBUF 也会发生，但显式
         *   读出来才能在满的时候真正丢掉）。 */
        if (((uint8_t)(rx_head + 1U) & RX_MASK) != rx_tail) {
            rx_buf[rx_head] = b;
            rx_head = (uint8_t)((rx_head + 1U) & RX_MASK);
        } else {
            rx_drop++;
        }
    }
    if (TI) {
        TI = 0;     /* 发送用轮询，不用中断 */
    }
}

uint8_t escSerialRxCount(void)
{
    return (uint8_t)((rx_head - rx_tail) & RX_MASK);
}

uint8_t escSerialRead(uint8_t *byte)
{
    if (rx_tail == rx_head) {
        return 0;
    }
    *byte   = rx_buf[rx_tail];
    rx_tail = (uint8_t)((rx_tail + 1U) & RX_MASK);
    return 1;
}

uint8_t escSerialReadTimeout(uint8_t *byte, uint16_t timeout_us)
{
    uint16_t waited = 0;
    while (waited < timeout_us) {
        if (escSerialRead(byte)) {
            return 1;
        }
        halDelayUs(4);
        waited = (uint16_t)(waited + 4U);
    }
    return escSerialRead(byte);
}

void escSerialFlushRx(void)
{
    __disable_irq();
    rx_tail = rx_head;
    RI     = 0;
    __enable_irq();
}

/* 半双工发送
 *
 * ⚠ 必须关接收机（SCON.REN = 0）。网表：TX 经 R2(33Ω) 到 CN3.1，
 *   对方的 RX 经 R1(100Ω) 挂在同一条线上。自己发的字节会经
 *   33Ω + 对方 100Ω 分压回到自己的 P1.6（约 3.3V × 100/133 = 2.5V，
 *   远高于 RX 门限），不关就会被当成回环收进来，让上位机解析错帧。
 *
 *   两条 MCU 同时发送时，TX 各自经 BAT54 二极管或到总线，
 *   二极管互相隔离，谁先发谁赢，不会出现电平冲突（AC-09）。
 *
 * 发送是阻塞轮询 TI：一字节 86.8µs @115200。**不要在 20kHz 循环里
 *   调它** —— 一次 8 字节的遥测就要 694µs，会把 20kHz 主循环饿死
 *   13 个周期。看门狗因此也要算进去。 */
void escSerialWrite(const uint8_t *buf, uint16_t len)
{
    uint16_t i;
    uint16_t guard;

    /* 关接收机，杜绝回环 */
    SCON &= 0xEF;                 /* REN = 0（SCON[4]） */
    TI    = 0;

    for (i = 0; i < len; i++) {
        SBUF = buf[i];
        /* ⚠⚠ 必须有界，且等待期间必须喂狗。
         *
         * 原先是 `while (TI == 0) { _nop_(); }` —— 无界、且不喂狗。
         * 只要 UART1 的 TI 不置位（波特率发生器 TMR2 没跑、控制总线
         * 没接、SBUF 写入被忽略…），整块板子就**永久卡死在这里**。
         *
         * 实测症状：上电只打出 `AM32 debug UART ready` + `RSTCAUSE`，
         * 然后**再也没有每秒信标**（信标在主循环里发，主循环根本没走到），
         * LED 常亮。关掉看门狗就不重启 —— 证实就是卡死而非复位。
         * 开看门狗时则是「卡住 → 不喂狗 → 157ms 后看门狗复位」的循环。
         *
         * guard 上限 60000 次自旋：40MHz 1T 下约 0.25µs/次 ≈ 15ms，
         * 而一字节 @115200 只需 87µs，超时已足够宽松。 */
        guard = 60000U;
        while ((TI == 0) && (guard != 0U)) {
            guard--;
            RELOAD_WATCHDOG_COUNTER();
        }
        if (TI == 0) {
            /* UART1 没在移位。放弃本帧，不要把整块板子挂死。 */
            break;
        }
        TI = 0;
    }

    /* 切回接收：先等发完最后一个停止位，再开 REN 并丢掉回环字节。
     * TI 置位时停止位还在移位寄存器里，立刻开 REN 仍可能收到自己最后
     * 那个字节，所以多等一个字节时间（11 位 @115200 ≈ 95µs）。 */
    halDelayUs(100);
    SCON |= 0x10;                 /* REN = 1 */
    escSerialFlushRx();
}
