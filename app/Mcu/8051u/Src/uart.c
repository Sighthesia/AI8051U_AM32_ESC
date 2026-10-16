/*
 * uart.c —— 控制总线：UART1 重映射到 P1.6(RX) / P1.7(TX)，带缓冲的非阻塞传输层
 *
 * 蓝本：docs/ref/Icey7122_AM32_AI8051U/.../Mcu/8051u/Src/uart.c
 * 参考：旧工程 git 历史 e302449（本版本沿用其 TX 状态机与 REN 回环
 *      抑制设计，只换成简报规定的 uartRxPop/uartTxPush/uartTxKick/
 *      uartRxFlush 接口名）
 * 寄存器依据：手册 §13.5.1（UART1 中断）、§17.3（波特率）、§17.3.1（SCON）
 */
#include "targets.h"
#if !ESC_MINIMAL_ENGINE
#include "uart.h"
#include "main.h"
#include "targets.h"
#include "peripherals.h"

/* RX 环形缓冲。索引取 5 位，容量必须是 2 的幂（这里 32）。 */
static uint8_t rx_buf[ESC_UART_RX_BUFFER_SIZE];
static volatile uint8_t rx_head = 0;   /* 中断写入 */
static volatile uint8_t rx_tail = 0;   /* 主循环读出 */
#define RX_MASK   (ESC_UART_RX_BUFFER_SIZE - 1U)

/* TX 环形缓冲。容量必须是 2 的幂（这里 64）。
 * 主循环写 tx_head，TI 中断读 tx_tail —— 单生产者/单消费。 */
static uint8_t tx_buf[ESC_UART_TX_BUFFER_SIZE];
static volatile uint8_t tx_head = 0;          /* 主循环入队 */
static volatile uint8_t tx_tail = 0;          /* TI 中断出队 */
static volatile uint8_t tx_busy = 0;          /* 1 = 有一个字节在移位寄存器里 */
static volatile uint8_t tx_ren_muted = 0;     /* 1 = REN 被刻意关掉（回环抑制窗口）*/
#define TX_MASK   (ESC_UART_TX_BUFFER_SIZE - 1U)

/* 诊断计数器：链路分层判据（rx=0 而 tx>0 → 接线/波特率；
 * rx>0 而上层无帧 → 分流或协议）。 */
volatile uint16_t esc_uart_rx_total = 0;
volatile uint16_t esc_uart_tx_total = 0;
volatile uint16_t esc_uart_rx_drop = 0;
static volatile uint8_t rx_overflow_sticky = 0;
volatile uint8_t esc_uart_tx_overflow = 0;

/* 有界等待的自旋上限。48MHz 1T 下约 60000 次 * 0.2µs ≈ 12ms，
 * 仍然是有界的：UART1 没在移位时不能把整块板子挂死。 */
#define ESC_UART_SPIN_GUARD   60000U

/* 交还接收机。**只**在 TI 中断里、且环已排空时调用一次。
 * ⚠ 不能调 uartRxFlush()：那个函数内部 __enable_irq()，而此刻在 ISR 里
 *   （8051 入口自动清 EA），__enable_irq() 会让同级甚至更低的中断嵌套进来。
 *
 * 顺序：① 等约一个字节时间让最后的回环字节到达（参数名的"100µs"是
 *   保守过量，实测约 37µs）；② 丢干净残留 RI/缓冲；③ REN=1。 */
static void uartTxRestoreRx(void)
{
    halDelayUs(100);
    rx_tail = rx_head;
    RI      = 0;
    SCON |= 0x10;                 /* REN = 1 */
    tx_ren_muted = 0;
}

/* 前置声明：C251 会把先出现的调用当成隐式声明，定义时报
 * error C53。uartTxKick 在文件前部就调了下面的 static 函数。 */
static void uartTxKickBody(void);

void UART1_Init(void)
{
    /* P1.7 在 GPIO_Init() 中已经被置为推挽输出，但先把锁存器明确置高。
     * 这样在下面把 UART1 复用到 P1.7 之前，TX 仍保持 UART 的空闲电平。 */
    P17 = 1;
    /* 先关 UART1 中断，避免重启后残留的 TI/RI 在初始化中途进入 ISR。 */
    ES = 0;

    /* 先切换 UART1 引脚复用（S1_S = 0b10 → P1.6/P1.7）。P17 已在上面置高，
     * 这里不会重现复位边界的低毛刺。 */
    P_SW1 = (unsigned char)((P_SW1 & 0x3F) | 0x80);

    /* SCON = 0x50：模式 1 = 8 位可变波特率（8N1），REN=1 允许接收。 */
    SCON = 0x50;

    /* 波特率发生器用 **TMR2**（不能用 TMR1 —— TMR1 是换相间隔计时器）。
     * 48MHz / 115200 → BAUD_RATE_RELOAD = 65536 - 104 = 0xFF98，
     * 实际波特率 ≈ 115.4k，误差约 +0.2%，可以接受。 */
    AUXR |= 0x01;                              /* S1BRT = 1 → TMR2 做波特率发生器 */
    T2_CT = 0;                                 /* TMR2 作定时器，不是计数器 */
    AUXR |= 0x04;                              /* T2x12 = 1 → 1T 模式 */
    T2H  = (uint8_t)(BAUD_RATE_RELOAD >> 8);
    T2L  = (uint8_t)(BAUD_RATE_RELOAD & 0xFF);
    T2R  = 1;

    P17 = 1;

    rx_head = 0;
    rx_tail = 0;
    tx_head = 0;
    tx_tail = 0;
    tx_busy = 0;
    tx_ren_muted = 0;
    TI = 0;
    RI = 0;

    /* 优先级：级别 2（PS=0, PSH=1）。与 ADC 同级 → 互不抢占（见
     * stc8051u_it.c 顶部的分配表）。 */
    PS  = 0;
    PSH = 1;

    /* 最后才开中断。TI 与 RI 共用向量 4；切换复用脚时若硬件置过标志，
     * 上面的清零已经把它丢掉，不会伪造一个发送字节。 */
    ES = 1;
}

/* UART1 中断（向量 4）的服务体。
 * RI 分支：清 RI -> 读 SBUF -> 推进 RX 环（满了丢新字节并计数）。
 * TI 分支：清 TI -> tx_busy=0 -> 启动下一个字节 -> 环空时交还 REN。 */
void uart1IsrBody(void)
{
    uint8_t b;

    if (RI) {
        RI = 0;
        b = SBUF;
        esc_uart_rx_total++;
        /* 满了就丢新字节。丢字节比覆盖未读字节安全。
         * ⚠ REN 被 TX 突发关着时 RI 根本不会置位 —— 那段时间的
         *   帧是整帧丢失，不是错位。 */
        if (((uint8_t)(rx_head + 1U) & RX_MASK) != rx_tail) {
            rx_buf[rx_head] = b;
            rx_head = (uint8_t)((rx_head + 1U) & RX_MASK);
        } else {
            rx_overflow_sticky = 1;
            if (esc_uart_rx_drop != 0xFFFFU) esc_uart_rx_drop++;
        }
    }
    if (TI) {
        TI = 0;
        tx_busy = 0;
        uartTxKickBody();
        if ((tx_busy == 0U) && (tx_ren_muted != 0U)) {
            uartTxRestoreRx();
        }
    }
}

void uartServicePoll(void)
{
    /* Service image calls this with ES=0. Keeping one service body avoids
     * giving the diagnostic image a second RX/TX implementation. */
    uart1IsrBody();
}

bit uartRxPop(uint8_t *byte)
{
    if (rx_tail == rx_head) {
        return 0;
    }
    *byte   = rx_buf[rx_tail];
    rx_tail = (uint8_t)((rx_tail + 1U) & RX_MASK);
    return 1;
}

bit uartTxPush(uint8_t byte)
{
    uint8_t previous_ea = EA;
    uint8_t next;

    EA = 0;
    next = (uint8_t)((tx_head + 1U) & TX_MASK);
    if (next != tx_tail) {
        tx_buf[tx_head] = byte;
        tx_head = next;
        esc_uart_tx_total++;
        uartTxKickBody();
        EA = previous_ea;
        return 1;
    }
    EA = previous_ea;

    /* 环满：有界等待一次腾位置的机会，超时就丢这一字节并计数。
     * ⚠ 绝不能写成无界 while：UART1 没在移位时会把整块板子挂死。 */
    {
        uint16_t guard = ESC_UART_SPIN_GUARD;
        while ((uint8_t)((tx_head + 1U) & TX_MASK) == tx_tail) {
            if (guard == 0U) {
                break;
            }
            guard--;
        }
    }

    EA = 0;
    next = (uint8_t)((tx_head + 1U) & TX_MASK);
    if (next != tx_tail) {
        tx_buf[tx_head] = byte;
        tx_head = next;
        esc_uart_tx_total++;
        uartTxKickBody();
        EA = previous_ea;
        return 1;
    }
    esc_uart_tx_overflow++;
    EA = previous_ea;
    return 0;
}

void uartTxKick(void)
{
    uint8_t previous_ea = EA;
    EA = 0;
    uartTxKickBody();
    EA = previous_ea;
}

void uartRxFlush(void)
{
    __disable_irq();
    rx_tail = rx_head;
    RI      = 0;
    __enable_irq();
}

uint16_t uartRxOverflowCount(void)
{
    uint8_t previous_ea = EA;
    uint16_t count;
    EA = 0;
    count = esc_uart_rx_drop;
    EA = previous_ea;
    return count;
}

bit uartRxOverflowTake(void)
{
    uint8_t previous_ea = EA;
    uint8_t overflowed;
    EA = 0;
    overflowed = rx_overflow_sticky;
    rx_overflow_sticky = 0;
    EA = previous_ea;
    return (bit)overflowed;
}

/* 启动发送下一个字节。
 *
 * ⚠ 必须在 EA=0 的临界区里调用：它改 tx_busy / tx_ren_muted / SCON.REN。
 * ⚠⚠ 写 SBUF 之前必须先清 TI（踩过的坑）：如果在 EA=0 的临界区里 kick
 *   时上一字节的 TI 还挂着，不清就写 SBUF，开中断后会立刻进一次「假完成」
 *   ISR，把 tx_busy 提前清掉并往正在移位的 SBUF 里再塞一个字节。 */
static void uartTxKickBody(void)
{
    if (tx_busy != 0U) {
        return;                       /* 移位寄存器还占着，等下一次 TI */
    }
    if (tx_tail == tx_head) {
        return;                       /* 环空。REN 的交还在 TI 分支里做。 */
    }

    /* 突发开始（或突发继续）：关接收机杜绝回环。 */
    if (tx_ren_muted == 0U) {
        tx_ren_muted = 1;
        SCON &= 0xEF;                 /* REN = 0（SCON[4]） */
    }

    TI = 0;                           /* ← 必须在写 SBUF 之前 */
    SBUF = tx_buf[tx_tail];
    tx_tail = (uint8_t)((tx_tail + 1U) & TX_MASK);
    tx_busy = 1;
}
#endif /* !ESC_MINIMAL_ENGINE */
