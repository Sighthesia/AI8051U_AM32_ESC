/*
 * uart.h —— 控制总线（UART1 重映射到 P1.6 / P1.7）
 *
 * 网表：CTRL_RX = U1.3 = P1.6（R1 100Ω 到 CN3.2，两颗 MCU 并联）
 *       CTRL_TX = U1.4 = P1.7（R2 33Ω + BAT54 D1 二极管或到 CN3.1）
 *
 * ⚠ 这条线**同时跑两种协议**（见 app/Src/esc_serial.c 的分流）：
 *   1. KISS ESC 帧（飞控 → 电调），二进制，帧头恒为 0x0F
 *   2. 调试控制台 ASCII 命令（主机 → 电调），见 debug_uart.c
 *   两者都是 115200 8N1，靠「0x0F 不是可打印 ASCII」互不干扰。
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

/* 一字节的线位时间（微秒），供回环抑制窗口使用。115200 下约 87µs。 */
#define UART_BYTE_TIME_US  ((uint16_t)((1000000UL + (BAUD_RATE / 2UL)) / BAUD_RATE))

/* RX 环形缓冲。115200 baud 下一字节 86.8µs；节流帧最长几十字节，
 * 32 字节足够吸收主循环 / zcfoundroutine() 忙等期间的一次整帧。 */
#ifndef ESC_UART_RX_BUFFER_SIZE
#define ESC_UART_RX_BUFFER_SIZE  32U
#endif

/* TX 环形缓冲。索引取 6 位，容量必须是 2 的幂（这里 64）。
 * 64 装得下调试控制台最长的一行：
 *   `commands: status,set node,save,load,defaults,test arm|run|stop\r\n` = 63 字节
 * 再长（status 那行约 80 字节）会让 escSerialWriteByte() 走「有界等待」分支
 * 阻塞到 TI 中断腾位置 —— 语义正确，只是主循环多停几毫秒。
 * ⚠ IRAM 总共只有 2KB，见 AGENTS.md。 */
#ifndef ESC_UART_TX_BUFFER_SIZE
#define ESC_UART_TX_BUFFER_SIZE  64U
#endif

extern void UART1_Init(void);

/* 半双工收发。
 *
 * ⚠ 为什么必须半双工：两颗 MCU 的 RX 直接并联，TX 经 BAT54 二极管或。
 *   自己发出去的字节会经 33Ω(R2) + 对方的 100Ω(R1) 分压回到自己的 RX
 *   （3.3V × 100/133 ≈ 2.5V，远高于 RX 门限），所以发送突发期间必须
 *   关闭接收机（SCON.REN = 0），突发结束后再打开并丢弃回环字节。
 *   **REN 只在突发开始/结束这两个时刻开关**，不是每写一个字节开关一次
 *   （每字节开关会把回环尾巴切在窗口里，让 KISS 帧头漏进来）。
 *   两条 MCU 同时发送时二极管互相隔离，不会出现电平冲突（AC-09）。
 *
 * ⚠ 代价（刻意接受）：REN 关着的那段时间里 KISS 帧会整帧丢失。
 *   一条 37 字符的调试信标 @115200 ≈ 3.2ms ≈ 4 帧。**恢复正常接收的正确
 *   做法是「突发边界开关 REN + 发完清 RX」这条软件回环抑制**，而不是把
 *   REN 长期关掉 —— 后者会让飞控彻底失联并触发上游的 signaltimeout 复位。 */
extern void   escSerialWrite(const uint8_t *buf, uint16_t len);
extern void   escSerialWriteByte(uint8_t byte);
extern uint8_t escSerialRead(uint8_t *byte);                  /* 1 = 取到一字节 */
extern uint8_t escSerialReadTimeout(uint8_t *byte, uint16_t timeout_us);
extern void   escSerialFlushRx(void);
extern uint8_t escSerialRxCount(void);

/* TX 环是否已经彻底排空（环空 + 没有字节在移位 + REN 已交还接收）。
 * escSoftwareReset() 在关中断复位前必须等它排空。 */
extern uint8_t escSerialTxIdle(void);
/* 有界等待 TX 彻底排空，等待期间喂看门狗。超时直接返回（最多丢一段
 * 诊断输出，绝不把板子挂死）。escSerialWrite() 返回前会调它。 */
extern void   escSerialWaitTxIdle(void);

/* 诊断计数器。volatile 全局 → 一定留在映像里，调试器 Watch 窗口可直接看。 */
extern volatile uint16_t esc_uart_rx_total;   /* UART1 RX 中断收到的字节数 */
extern volatile uint16_t esc_uart_tx_total;   /* 主循环入队的发送字节数 */
extern volatile uint8_t  esc_uart_rx_drop;
extern volatile uint8_t  esc_uart_tx_overflow;

/* UART1 中断（向量 4）把 SBUF 推进接收环、把 TI 变成发送节奏；
 * 由 stc8051u_it.c 的 CONTROL_UART_IRQHandler 调用。 */
extern void escSerialRxIsr(void);

#endif /* INC_8051U_UART_H_ */
