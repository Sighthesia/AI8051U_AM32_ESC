/*
 * debug_uart.c —— 转速调试台「传输层」（P3.0 RX / P3.1 TX，9600 8N1）
 *
 * 蓝本：docs/ref/Icey7122_AM32_AI8051U (AM32 2.18 C251 移植)
 *
 * ============================ 为什么重写成 9600 ============================
 * 原实现是 115200 + 8 倍过采样，采样中断率 = 115200 x 8 = 921.6 kHz。
 * 40MHz CPU 每个中断约 40 周期，921.6k x 40 ≈ 37M 周期/秒 ≈ 92% CPU，
 * 会直接饿死 20kHz 换相主循环并连带触发看门狗复位 —— 这就是
 * targets.h 里 ESC_DEBUG_CONSOLE 默认 0 的原因。
 *
 * 改 9600 之后，中断只在「确实有一个字节正在到达」时才产生，
 * 每字节 10 位 x 4 倍过采样 = 40 次中断 ≈ 1.04ms；空闲时为 0 次。
 * ==========================================================================
 *
 * ------------------------------- 架构 --------------------------------------
 *
 * 发送（TX，P3.1）—— 纯轮询、阻塞式
 *   完全不用 Timer11、不用中断。逐位驱动 P3.1，位间用 delayMicros()。
 *   delayMicros() 走 Timer3（见 functions.c），与采样用的 Timer11 互不干扰，
 *   也不会碰到换相用的 T0/T1 和 20kHz 主循环用的 T4。
 *   9600 下 1 字节 = 10 位 ≈ 1.04ms。所以：
 *     - banner 只允许开机时打（speed_debug_init() 里一次性）
 *     - 运行时单条回复必须 <= 40 字符（≈ 42ms 阻塞）
 *
 * 接收（RX，P3.0）—— 轮询检测起始位 + Timer11 单次采样
 *   1) 空闲时零开销：主循环每轮调一次 debug_uart_rx_poll()，
 *      只做「一次引脚读」，不碰定时器、不进中断。
 *   2) 读到 P3.0 为低（起始位）→ 启动 Timer11，1T 模式 4 倍过采样
 *      （T11PS=0 → 每拍 40e6/(9600*4)=1041 个 SYSclk ≈ 26.04µs）。
 *   3) 中断里等起始位结束（低->高）后，再过半位到 bit0 中心开始采样，
 *      每 4 拍采 1 位，8 个数据位 + 1 个停止位，凑满立即关闭 Timer11。
 *   4) 第 9 位按「停止位」处理：必须为高，否则整帧丢弃。
 *      因此普通 8N1 终端直接可用（校验位不参与）。
 *
 *   起始位重对齐（第 3 步）说明：主循环是轮询检测，检测时刻相对起始位
 *   真实起点有一个未知延迟 d ∈ [0, 104µs)。如果照搬上游「检测后再等
 *   整整一位」的写法，采样点会落在 d+104µs，d 偏小时贴着 bit0 左边沿、
 *   偏大时贴着右边沿，抗噪裕度被吃光。改成「先等起始位的低->高跳变、
 *   再等半位」，采样点就固定落在每个数据位的中心，与 d 无关。
 *
 * ------------------------- 中断优先级 / 成本 -------------------------------
 *   DEBUG_UART_IRQHandler 走 INTERRUPT(31)（默认 using 优先级，最低），
 *   低于换相 COM_TIMER(using 1) 和过零比较器 CMP(using 2)。
 *   硬件向量 67(0x021B) 由 Mcu/8051u/Src/interrupt_vectors.asm 的 LJMP 跳板
 *   指到 C251 生成的 31 号向量 0x00FB（INTVECTOR(0x0000)，向量 n 在 8n+3）。
 * ==========================================================================
 */
#include "debug_uart.h"
#include "targets.h"
#include "functions.h"
#include "peripherals.h"

/* 9600 8N1。位宽 104µs，4 倍过采样后每拍 26.04µs。 */
#define DEBUG_UART_BAUD        9600UL
#define DEBUG_UART_OVERSAMPLE  4
#define DEBUG_UART_BIT_US      104                 /* 1000000 / 9600 = 104.17 */

/* T11 跑 1T 模式（位4=1）、T11PS=0（÷1）时，每次溢出 = 1041 个 SYSclk
   ≈ 26.04µs。表达式必须带 UL：C251 的 int 是 16 位。 */
#define DEBUG_UART_RELOAD      ((uint16_t)(65536UL - \
                              ((CPU_FREQUENCY_MHZ * 1000000UL) / \
                               (DEBUG_UART_BAUD * DEBUG_UART_OVERSAMPLE))))

/* T11CR 位定义（厂商头只给了地址，位含义见 docs/ref/Seekfree 的 zf_driver_pit.c
   与 Icey7122 移植的 TMR11_Init，两处一致）：
     bit0  保留
     bit1  T11IE  中断允许
     bit2  保留（Icey7122 用 T11CR &= 0xf3 清掉）
     bit3  保留
     bit4  T11T   0 = 12T 模式，1 = 1T 模式（1T = SYSclk 计数）
     bit5/6 保留
     bit7  T11R   运行
   这里固定 1T 模式（bit4=1）以便用 SYSclk 直接算重装值。 */
#define DEBUG_UART_T11_1T      0x10
#define DEBUG_UART_T11_IE      0x02
#define DEBUG_UART_T11_RUN     0x80

/* RX 环形缓冲（power of 2，低位取模） */
#define DEBUG_UART_RX_MASK     0x0f

/* RX 状态 */
#define RX_IDLE                0
#define RX_START               1
#define RX_DATA                2

/* 起始位等待上限：8 拍 = 208µs。起始位只有 104µs，早该结束了；
   超时说明是干扰毛刺，放弃这一帧并关掉 T11（避免 T11 一直空转）。 */
#define RX_START_GUARD         8

static volatile uint8_t rx_buffer[16];
static volatile uint8_t rx_head, rx_tail;
static volatile uint8_t rx_state;
static volatile uint8_t rx_sub;     /* 子节拍倒计数（RX_START 下当守护计数用） */
static volatile uint8_t rx_bits;
static volatile uint8_t rx_data;

/* ---- Timer11 采样时基 ------------------------------------------------- */

static void debug_uart_timer_reload(void)
{
    T11H = (uint8_t)(DEBUG_UART_RELOAD >> 8);
    T11L = (uint8_t)DEBUG_UART_RELOAD;
}

static void debug_uart_timer_stop(void)
{
    /* 关运行 + 关中断，保留 bit4 的 1T 模式选择 */
    T11CR &= (uint8_t)~(DEBUG_UART_T11_RUN | DEBUG_UART_T11_IE);
}

static void debug_uart_timer_start(void)
{
    debug_uart_timer_reload();
    T11CR |= (uint8_t)(DEBUG_UART_T11_RUN | DEBUG_UART_T11_IE);
}

/* ---- 通用微秒延时（位间计时用；内部走 Timer3） ------------------------- */

static void debug_uart_delay_us(uint16_t micros)
{
    delayMicros((uint32_t)micros);
}

void debug_uart_init(void)
{
    /* P3.0 = RX，输入 + 上拉。上拉是为了台架上没插调试线时不会浮空
       乱触发起始位。 */
    P3_MODE_IN_HIZ(0x01);
    P3PU |= 0x01;
    /* P3.1 = TX，推挽，空闲高 */
    P3_MODE_OUT_PP(0x02);
    P31 = 1;

    rx_head = rx_tail = 0;
    rx_state = RX_IDLE;
    rx_sub = rx_bits = rx_data = 0;

    /* Timer11：先配置好但不启动。启动与否由 debug_uart_rx_poll() 决定。 */
    T11CR = 0;
    T11CR = DEBUG_UART_T11_1T;   /* 1T 模式，停止，不允许中断 */
    T11PS = 0;                   /* 预分频 ÷1 */
    debug_uart_timer_reload();
}

/* ---- 发送：纯轮询，阻塞 ----------------------------------------------- */

/* ⚠ 参数名不能叫 bit —— 那是 C251 的关键字（sbit/sfr 家族） */
static void debug_uart_tx_bit(uint8_t level)
{
    P31 = level;
    debug_uart_delay_us(DEBUG_UART_BIT_US);
}

uint8_t debug_uart_write_byte(uint8_t byte)
{
    uint8_t i;

    /* 阻塞约 1.04ms。看门狗超时约 9.8ms（peripherals.c IWDG_Init 设
       WDT_CONTR 预分频 = 5 → 2^15 个 WDT 时钟），每字节喂一次足够，
       喂在字节尾以覆盖最坏情况。 */
    debug_uart_tx_bit(0);                          /* 起始位 */
    for (i = 0; i < 8; i++) {
        debug_uart_tx_bit((uint8_t)((byte >> i) & 1));   /* LSB first */
    }
    debug_uart_tx_bit(1);                          /* 停止位 */
    RELOAD_WATCHDOG_COUNTER();
    return 1;
}

/* ---- 接收：轮询起始位检测 ----------------------------------------------- */

void debug_uart_rx_poll(void)
{
    uint8_t previous_ea;

    /* 正在接收：什么都不做，让中断跑完这一帧 */
    if (rx_state != RX_IDLE) return;
    /* 空闲态的全部开销：一次引脚读 */
    if (P30) return;

    /* 起始位。rx_state 必须在开中断之前置好，否则中断一进来看到的还是
       RX_IDLE，会被当成毛刺直接掐掉 T11。 */
    previous_ea = EA;
    EA = 0;
    rx_state = RX_START;
    rx_sub = 0;
    debug_uart_timer_start();
    EA = previous_ea;
}

uint8_t debug_uart_read_byte(uint8_t *byte)
{
    uint8_t previous_ea;
    uint8_t got = 0;

    previous_ea = EA;
    EA = 0;
    if (rx_tail != rx_head) {
        *byte = rx_buffer[rx_tail];
        rx_tail = (uint8_t)((rx_tail + 1) & DEBUG_UART_RX_MASK);
        got = 1;
    }
    EA = previous_ea;
    return got;
}

/* ---- 采样中断 ---------------------------------------------------------- */

void DEBUG_UART_ISR(void)
{
    uint8_t next;

    /*
      防御：RX 空闲时进来 == Timer11 溢出标志没被硬件清掉（8051 的 TF
      语义是「向量时自动清」，AI8051U 的 T11 沿用同一语义，但本工程
      从未在硬件上跑过这条路）。真发生的话立刻把 T11 停下来，
      故障表现退化成「收不到字节」，而不是 38.4kHz 中断风暴。
    */
    if (rx_state == RX_IDLE) {
        debug_uart_timer_stop();
        return;
    }

    debug_uart_timer_reload();

    if (rx_state == RX_START) {
        if (!P30) {
            if (++rx_sub > RX_START_GUARD) {   /* 起始位超长 -> 毛刺 */
                rx_state = RX_IDLE;
                debug_uart_timer_stop();
            }
            return;                            /* 还在起始位里，继续等 */
        }
        /* 起始位结束（首个高电平采样点）。
           ⚠ 这里刻意不额外校验「本次采样之前是否见过低电平」：主循环刚读到
           低电平，而 T11 的第一拍完全可能在起始位结束之后才到（检测延迟接近
           一整位时必然如此），若强制要求先见低会把约 25% 的合法帧误判成毛刺。
           半位之后到 bit0 中心，采样点与检测延迟无关。 */
        rx_state = RX_DATA;
        rx_sub = (uint8_t)(DEBUG_UART_OVERSAMPLE / 2);
        rx_bits = 0;
        rx_data = 0;
        return;
    }

    /* RX_DATA：每 DEBUG_UART_OVERSAMPLE 拍采一位 */
    if (--rx_sub) return;
    rx_sub = (uint8_t)DEBUG_UART_OVERSAMPLE;

    if (rx_bits < 8) {
        if (P30) rx_data |= (uint8_t)(1 << rx_bits);
        rx_bits++;
        return;
    }

    /* 第 9 位按停止位处理：必须为高，否则整帧丢弃（这一位同时起到
       帧格式校验的作用；8N1 终端的停止位恒为高，所以直接兼容）。 */
    if (P30) {
        next = (uint8_t)((rx_head + 1) & DEBUG_UART_RX_MASK);
        if (next != rx_tail) {
            rx_buffer[rx_head] = rx_data;
            rx_head = next;
        }
    }
    rx_state = RX_IDLE;
    debug_uart_timer_stop();      /* 立刻关 T11：空闲期开销为 0 */
}
