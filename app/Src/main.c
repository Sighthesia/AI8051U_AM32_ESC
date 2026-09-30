/*
 * main.c —— 阶段 0 骨架自检：只验证工具链 / 时钟 / 串口重映射能通
 *
 * 完整 AM32 移植完成后，本文件会被 AM32 上游 main.c 取代。
 */
#include "stc8051u_32bit.h"
#include "intrins.h"
#include "nstdint.h"

#define CPU_MHZ     40

void clock_init_40m(void)
{
    P_SW2 = 0x80;              /* EAXFR=1，打开 0x7E:xxxx 扩展 SFR */
    CKCON = 0x00;
    WTST   = 0;

    XOSCCR = 0xC0;             /* 起外部 40MHz 晶振 (X1 -> P5.7/P5.6) */
    while (!(XOSCCR & 1));     /* 等稳定 */
    CLKDIV = 0x00;
    CLKSEL = 0x01;             /* MCKSEL=01 -> 外部晶振 */

    P0M0 = 0x00; P0M1 = 0x00;
    P1M0 = 0x00; P1M1 = 0x00;
    P2M0 = 0x00; P2M1 = 0x00;
    P3M0 = 0x00; P3M1 = 0x00;
    P4M0 = 0x00; P4M1 = 0x00;
    P5M0 = 0x00; P5M1 = 0x00;
}

void delay_ms(uint16_t ms)
{
    uint16_t i, j;
    for (i = 0; i < ms; i++) {
        for (j = 0; j < 2400; j++) { }
    }
}

void main(void)
{
    uint8_t i;

    clock_init_40m();

    /* P4.7 作自检灯：推挽输出 */
    P4M0 |= 0x80;
    P4M1 &= ~0x80;

    /* 控制总线 = UART1 重映射到 P1.6/P1.7 (S1_S = 0x02) */
    P1M0 |= 0xC0;  P1M1 &= ~0xC0;      /* 两脚先给推挽输出 */
    P_SW2 &= ~0x04;                    /* S1_S = 00 -> P3.0/P3.1 (原生) */
    P_SW2 |= 0x08;                     /* S1_S = 10 -> P1.6/P1.7 */

    SCON = 0x50;                       /* 8 位数据, 允许接收 */
    TMOD = (TMOD & 0xF0) | 0x20;       /* Timer1 = 8 位自动重载 */
    TH1  = (65536UL - (CPU_MHZ * 1000000UL / 9600UL / 12UL)) >> 8;
    TL1  = (65536UL - (CPU_MHZ * 1000000UL / 9600UL / 12UL));
    TR1  = 1;
    TI   = 1;
    ES   = 1;
    EA   = 1;

    for (i = 0; i < 250; i++) {
        P47 = ~P47;
        delay_ms(10);
        SBUF = 'A' + (i & 0x0F);       /* 让主机能看见波特率对不对 */
        while (!TI) { }
        TI = 0;
    }

    while (1) {
        P47 = ~P47;
        delay_ms(500);
    }
}
