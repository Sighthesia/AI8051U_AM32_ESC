/*
 * uart.h —— UART1 收发接口契约（Task 3 落地）
 *
 * 控制总线 = UART1 重映射到 P1.6/P1.7（P_SW1 的 S1_S = 0b10），
 * 115200 8N1。P1.6 高阻无上下拉，P1.7 高速强推挽（见 board_gpio.c）。
 * P3.0/P3.1 交还 ISP，固件不配成应用输出。
 *
 * UART1_Init（TMR2 波特率发生器 + 中断收发环）在 uart.c，
 * 装值用下面的 BAUD_RATE_RELOAD（手册 §17.3 BRT 公式）。
 */
#ifndef INC_8051U_UART_H_
#define INC_8051U_UART_H_

#include "mcu.h"
#include "targets.h"

/* ⚠ 全程 32 位：48MHz/4/115200 先算再反减，16 位中间值会回绕。 */
#define BAUD_RATE_RELOAD \
    ((uint16_t)(0x10000UL - (CPU_FREQUENCY_MHZ * 1000000UL / 4UL / BAUD_RATE)))

/* RX 环形缓冲。115200 baud 下一字节约 87µs；一帧油门帧 9 字节，
 * 32 字节足够吸收主循环忙等期间的一次整帧。容量必须是 2 的幂。 */
#ifndef ESC_UART_RX_BUFFER_SIZE
#define ESC_UART_RX_BUFFER_SIZE  32U
#endif

/* TX 环形缓冲。64 字节，容量必须是 2 的幂。⚠ IRAM 只有 2KB。 */
#ifndef ESC_UART_TX_BUFFER_SIZE
#define ESC_UART_TX_BUFFER_SIZE  64U
#endif

extern void UART1_Init(void);

/* 收：1 = 取到一字节；环空 = 0。非阻塞。 */
extern bit uartRxPop(uint8_t *byte);

/* 发：1 = 已入队；环满 = 0 并丢弃（计入诊断计数器）。非阻塞。 */
extern bit uartTxPush(uint8_t byte);

/* 启动 TX 突发（清 TI -> 写 SBUF -> 等 TI；突发期间 REN 关闭抑制回环）。 */
extern void uartTxKick(void);

/* 丢弃 RX 环中所有未读字节并清 RI。 */
extern void uartRxFlush(void);
extern uint16_t uartRxOverflowCount(void);
/* Atomically consume the sticky overflow indication; the diagnostic count remains cumulative. */
extern bit uartRxOverflowTake(void);

/* UART1 中断（向量 4）的服务体：RI 分支收字节进环，TI 分支排空 TX 环。
 * 由 stc8051u_it.c 的 CONTROL_UART_IRQHandler 调用。 */
extern void uart1IsrBody(void);

/* Service-only fallback: the console profile polls the same RI/TI service
 * body from its main loop with ES disabled, isolating UART behavior from the
 * interrupt-vector path. Production continues to use CONTROL_UART_IRQHandler. */
extern void uartServicePoll(void);

/* 诊断计数器。volatile 全局 → 留在映像里， Watch 窗口可直接看。 */
extern volatile uint16_t esc_uart_rx_total;
extern volatile uint16_t esc_uart_tx_total;
extern volatile uint16_t esc_uart_rx_drop;
extern volatile uint8_t  esc_uart_tx_overflow;

#endif /* INC_8051U_UART_H_ */
