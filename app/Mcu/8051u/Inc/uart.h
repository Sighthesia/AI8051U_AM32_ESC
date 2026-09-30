/*
 * uart.h —— 控制总线（UART1 重映射到 P1.6 / P1.7）
 *
 * 网表：CTRL_RX = U1.3 = P1.6（R1 100Ω 到 CN3.2，两颗 MCU 并联）
 *       CTRL_TX = U1.4 = P1.7（R2 33Ω + BAT54 D1 二极管或到 CN3.1）
 *
 * 归属：代理 A（硬件层）。
 */
#ifndef INC_8051U_UART_H_
#define INC_8051U_UART_H_

#include "main.h"
#include "targets.h"

/* ------------------------------------------------------------------ *
 * 波特率
 *
 * 手册 §17.3 的 UART1 模式 0（8 位数据、可变波特率，即 8N1）范例：
 *     SCON = 0x50;
 *     BRT  = 65536 - (FOSC/baud + 2)/4;     // +2 是为了让编译器四舍五入
 *     T2L = BRT; T2H = BRT >> 8;
 *     S1BRT = 1;   // 波特率发生器用 TMR2（不能用 TMR1，TMR1 是换相间隔计时器）
 *     T2x12 = 1;   // TMR2 走 1T
 *     T2R   = 1;
 * 40MHz / 115200 → BRT = 65536 - 87 = 0xFFA9，
 * 实际波特率 40e6/(4*87) = 114942.5 baud，误差 -0.22%，可以接受。
 * ⚠ 必须走 32 位：`(CPU_FREQUENCY_MHZ * 1000000)` 不带 UL 会在 C251 的
 *   16 位 int 里回绕。
 * ------------------------------------------------------------------ */
#define BAUD_RATE_RELOAD \
    ((uint16_t)(0x10000UL - (((CPU_FREQUENCY_MHZ * 1000000UL) / BAUD_RATE) + 2UL) / 4UL))

/* RX 环形缓冲。115200 baud 下一字节 86.8µs；节流帧最长几十字节，
 * 32 字节足够吸收主循环 / zcfoundroutine() 忙等期间的一次整帧。 */
#ifndef ESC_UART_RX_BUFFER_SIZE
#define ESC_UART_RX_BUFFER_SIZE  32U
#endif

extern void UART1_Init(void);

/* 半双工收发。
 *
 * ⚠ 为什么必须半双工：两颗 MCU 的 RX 直接并联，TX 经 BAT54 二极管或。
 *   自己发出去的字节会经 33Ω(R2) + 对方的 100Ω(R1) 分压回到自己的 RX
 *   （3.3V × 200/233 ≈ 2.8V，远高于 RX 门限），所以发送期间必须
 *   关闭接收机（SCON.REN = 0），发完再打开并丢弃回环字节。
 *   两条 MCU 同时发送时二极管互相隔离，不会出现电平冲突（AC-09）。 */
extern void   escSerialWrite(const uint8_t *buf, uint16_t len);
extern uint8_t escSerialRead(uint8_t *byte);                  /* 1 = 取到一字节 */
extern uint8_t escSerialReadTimeout(uint8_t *byte, uint16_t timeout_us);
extern void   escSerialFlushRx(void);
extern uint8_t escSerialRxCount(void);

/* UART1 中断（向量 4）把 SBUF 推进环形缓冲；由 stc8051u_it.c 调用 */
extern void escSerialRxIsr(void);

#endif /* INC_8051U_UART_H_ */
