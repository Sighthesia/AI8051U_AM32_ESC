/*
 * uart.c —— 控制总线：UART1 重映射到 P1.6(RX) / P1.7(TX)，带缓冲的非阻塞传输层
 *
 * 蓝本：docs/ref/Icey7122_AM32_AI8051U/.../Mcu/8051u/Src/uart.c
 * 寄存器依据：手册 §13.5.1（UART1 中断）、§17.3（波特率）、§17.3.1（SCON）
 *
 * ⚠⚠ 为什么传输层从「阻塞轮询 TI」改成「TI 中断排空 TX 环」
 * （2026-10-03，调试控制台从 P3.0/P3.1 软件 UART 迁到这条线时）：
 *
 *   原来的 escSerialWrite() 每字节自旋到 TI。一行 40 字符的 ASCII 就要
 *   把主循环按住 3.5ms（115200），而控制台现在也走这条线，信标每秒一次、
 *   `status` 应答近 80 字节 ≈ 7ms —— 主循环被按住的量级已经和 20kHz
 *   换相节拍（50µs）差两个数量级。
 *
 *   改成缓冲 + TI 中断之后：主循环只做入队；字节移位节奏交给 UART1 自己的
 *   TI 中断（向量 4，级别 2），一次中断只推一个字节，代价与波特率成正比
 *   （115200 下约每 87µs 一次，占 50µs 换相窗口的量级但绝不阻塞它）。
 *
 *   ⚠ UART1 的 TI 中断级别是 2（PS=0/PSH=1），与 ADC 同级且共用寄存器组 1
 *     （见 stc8051u_it.c 顶部的分配表）。同级 → 互不抢占，安全。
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
#define RX_MASK   (ESC_UART_RX_BUFFER_SIZE - 1U)

/* TX 环形缓冲。索引取 6 位，容量必须是 2 的幂（这里 64）。
 * 主循环写 tx_head，TI 中断读 tx_tail —— 单生产者/单消费，不需要双缓冲。 */
static uint8_t tx_buf[ESC_UART_TX_BUFFER_SIZE];
static volatile uint8_t tx_head = 0;          /* 主循环入队 */
static volatile uint8_t tx_tail = 0;          /* TI 中断出队 */
static volatile uint8_t tx_busy = 0;          /* 1 = 有一个字节在移位寄存器里 */
static volatile uint8_t tx_ren_muted = 0;     /* 1 = REN 被刻意关掉（回环抑制窗口）*/
#define TX_MASK   (ESC_UART_TX_BUFFER_SIZE - 1U)

/* 诊断计数器。⚠ 刻意做成 volatile 全局而不是取值函数：没人调用的 static
 * 函数会被链接器整段丢掉（L16 uncalled segment），计数器也跟着消失。
 * 调试器 Watch 窗口直接看这几个地址即可。
 *
 * ⚠⚠ 这几个计数器是 2026-10-04 应答式改造后加的**链路分层判据**：控制台
 * 不主动发言，所以「主机没收到任何东西」有四种完全不同的原因，光看输出
 * 分不开。@1 ping 一次就能把它们区分开：
 *
 *   rx=0                → 主机一个字节都没送到 P1.6（接线 / RX-TX 接反 / 没共地）
 *   rx>0 而 con=0       → 字节进了 UART 但没被分流到控制台（分流判据或波特率）
 *   con>0 而 tx=0       → 命令收到了但没匹配上（命令解析）
 *   tx>0 而主机收不到   → TX 侧的问题（口模式 / 波特率）
 *
 * 顺带一说 2026-10-04 之前那次「收到 0x3F 0xFF」的真实原因就是 P1.7 配成
 * 准双向口（见 peripherals.c 的 GPIO_Init），高位抬不起来 —— 见 @1 ping 的 tx。
 */
volatile uint16_t esc_uart_rx_total = 0;      /* UART1 RX 中断收到的字节数 */
volatile uint16_t esc_uart_tx_total = 0;      /* 主循环入队的发送字节数 */
volatile uint8_t esc_uart_rx_drop = 0;
volatile uint8_t esc_uart_tx_overflow = 0;

/* 有界等待的自旋上限。40MHz 1T 下一次自旋（含 RELOAD_WATCHDOG_COUNTER 的
 * 一次 SFR 写）约 0.25µs → 60000 次约 15ms。
 * 参照：一字节 @115200 只需 87µs，排空整个 64 字节环需 5.6ms —— 上限已
 * 足够宽松，但仍然是**有界**的：UART1 没在移位时不能把整块板子挂死。 */
#define ESC_UART_SPIN_GUARD   60000U

/* 前置声明。⚠ C251 不像标准 C 那样「先定义后使用」就够了 —— 它会把先出现的
 *   那次调用当成隐式声明 `extern int xxx()`，然后在真正定义时报
 *   error C53: redefinition of 'xxx': different return types。
 *   下面 escSerialRxIsr() 在文件前部就调了这两个定义在文件后部的 static
 *   函数，所以必须在这里先声明。 */
static void escSerialTxKick(void);
static void escSerialTxRestoreRx(void);

void UART1_Init(void)
{
    /* P1.7 在 GPIO_Init() 中已经被置为推挽输出，但先把锁存器再明确置高。
     * 这样在下面把 UART1 复用到 P1.7 之前，TX 仍保持 UART 的空闲电平。
     * AI8051U 复位后的 P1.7 是高阻输入；若先切 P_SW1、后配置 SCON，复位周期
     * 的这个复用窗口可能被逻辑分析仪误解为一个起始位。 */
    P17 = 1;
    /* 先关 UART1 中断，避免重启后残留的 TI/RI 在初始化中途进入 ISR。 */
    ES = 0;

    /* SCON = 0x50：手册 §17.3.1，SM0=0/SM1=1 → 模式 1 = 8 位可变波特率，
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

    /* 引脚切换：手册 §3.1.1，**S1_S 在 P_SW1（A2H）的 b7:b6**，不是 P_SW2。
     *   S1_S = 0b10 → RxD = P1.6, TxD = P1.7        ← 网表的 CTRL_RX / CTRL_TX
     * 复位值 P_SW1 = nn00_0000，即默认 P3.0/P3.1，必须显式改。
     *
     * 必须把这一步放在 SCON、TMR2 和 TX 标志都准备好之后：P1.7 在复用切换
     * 前由 GPIO 强制保持高电平，切换后 UART 外设直接从空闲高电平开始。 */
    P_SW1 = (unsigned char)((P_SW1 & 0x3F) | 0x80);

    /* 复用切换后再写一次 TX 锁存器高电平。部分 AI8051U 外设复用路径会
     * 在接管 TxD 的瞬间重新采样 P1.7 锁存器；把高电平写在切换前不足以
     * 保证外设看到的是 UART 空闲态。该写入不产生发送帧，只建立 idle。 */
    P17 = 1;

    rx_head = 0;
    rx_tail = 0;
    tx_head = 0;
    tx_tail = 0;
    tx_busy = 0;
    tx_ren_muted = 0;
    TI = 0;
    RI = 0;

    /* 优先级：级别 2（IP.PS=0, IPH.PSH=1 → 位对 (PSH,PS)=(1,0)=2 级）。
     *
     * ⚠ 原来写的是 `PS = 1; PSH = 0;` → 级别 1。改成 2 级是为了与 ADC 对齐
     *   （ADC 是 `PADC = 1`，单 bit → 固定 2 级）。**注意理由不是「共用寄存器组
     *   必须同级」** —— 那个说法是错的：8051 中断进入时压栈当前寄存器组、
     *   返回时弹栈还原，嵌套中断共用一组是安全的（见
     *   .skills/8051-isr-register-bank-sharing.md）。同级的真正价值在于
     *   **可预测**：UART1 与 ADC 互不抢占，两者的 ISR 时长不会互相叠加。
     *   级别 2 高于 20kHz 循环的硬件固定 0 级，见 stc8051u_it.c 顶部的表。 */
    PS  = 0;
    PSH = 1;

    /* 最后才开中断。TI 与 RI 共用向量 4；切换复用脚时若硬件置过标志，
     * 上面的清零已经把它丢掉，不会伪造一个发送字节。 */
    ES = 1;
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
        esc_uart_rx_total++;
        /* 满了就丢新字节。丢字节比覆盖未读字节安全：帧头被覆盖会让
         * 上层的校验失败并丢弃整帧，语义清晰。
         * ⚠ 必须先读 SBUF（RX 标志的清除靠读 SBUF 也会发生，但显式
         *   读出来才能在满的时候真正丢掉）。
         * ⚠ REN 被 escSerialTxKick() 关着时（回环抑制窗口）RI 根本不会
         *   置位，所以这个窗口内的 KISS 帧是**整帧丢失**，不是错位。 */
        if (((uint8_t)(rx_head + 1U) & RX_MASK) != rx_tail) {
            rx_buf[rx_head] = b;
            rx_head = (uint8_t)((rx_head + 1U) & RX_MASK);
        } else {
            esc_uart_rx_drop++;
        }
    }
    if (TI) {
        TI = 0;
        tx_busy = 0;
        escSerialTxKick();
        if ((tx_busy == 0U) && (tx_ren_muted != 0U)) {
            escSerialTxRestoreRx();
        }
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

/* ------------------------------------------------------------------ *
 * TX 状态机
 *
 * 一个突发（burst）= 从环里取第一个字节到环排空为止。突发期间 REN=0
 * 抑制回环，突发结束后等一个字节时间再交还接收。
 * ------------------------------------------------------------------ */

/* 交还接收机。**只**在 TI 中断里、且环已排空时调用一次。
 *
 * ⚠⚠ 这里绝对不能调 escSerialFlushRx()：那个函数内部 __enable_irq()，
 *   而此刻已经在 ISR 里（8051 入口自动清 EA），__enable_irq() 会把 EA
 *   打开，允许**同级甚至更低**的中断在 ISR 内部嵌套进来。直接改 rx_tail。
 *   接收环是单写者（RX ISR）/ 单读者（主循环），此刻唯一的中断就是本
 *   ISR 自己，所以直接赋值安全。
 *
 * ⚠ 顺序很重要：
 *   1. halDelayUs(100) —— 等发完最后一个字节的停止位、以及回环字节全部
 *      到达。这一段 REN 还是 0，所以 RI 不会置位，收到的回环不会进环。
 *
 *      ⚠⚠ halDelayUs(100) 实际只有约 **37µs**，既不是 100µs、也不是这行
 *      原先声称的「一个字节时间 95µs」。mcu.c 的实现是
 *      `for(i=0;i<us;i++) for(j=0;j<5;j++) _nop_();` —— 每个外层迭代约
 *      15 个时钟（5×NOP + 两层 DEC/JNZ + MOV），100 次 ≈ 1500 时钟，
 *      40MHz 1T 下是 37.5µs。写这段注释时把**参数名当成了实测值**。
 *
 *      **37µs 够用**，但理由不是「等满一个字节时间」：TI 置位意味着最后
 *      一个字节的**停止位已经完整移出**，对端的回环（TX 经 R2 33Ω 到总线、
 *      对端 RX 经 R1 100Ω 回来）在导线上的传播是纳秒级、对端接收器延迟
 *      不到半个位时间，所以回环在 TI 之前就已经到达；更早那些字节的回环
 *      躺在 RX 环里，被下面第 2 步整段丢弃。真正需要等的只有「自己最后
 *      一位的对端回显」，而那早到了。
 *      ⚠ 若哪天把波特率降到很低（回环窗口按比例变长），这 37µs 不会再
 *        自动跟着放大，届时必须重新按字节时间算。
 *      ⚠⚠ 全工程**只有这一处**用 halDelayUs 等一个字节时间。原来
 *        escSerialWrite() 每次调用末尾都等 100µs；改成缓冲后每字节都等
 *        的话，一行 63 字符就要额外停 6.3ms —— 正好把这次改动要解决的
 *        问题又请回来。现在是「每个突发等一次」。
 *   2. 丢干净残留 RI/缓冲内容。
 *   3. REN = 1。
 *      为什么不需要「等回环彻底消失」：UART 接收机靠**下降沿**重新同步，
 *      REN 打开时线上已经是空闲高电平，残留的半帧不会被当成帧头。
 *
 * ⚠ 这一处 100µs 忙等发生在 UART1 ISR 里（级别 2，与 ADC 同级、寄存器
 *   组 1）。代价：ADC 最多晚 100µs 采一次样（ADC 由 24kHz PWM 触发，
 *   少采一次无后果），20kHz 循环（TMR4，硬件固定 0 级）最多晚 100µs
 *   跑完一次 —— 而 TMR4 是自由运行的硬件定时器，下一次中断照常触发，
 *   所以只是相位抖一下，不是周期丢失。每个突发只发生一次。
 *
 * ⚠ 已知的小缺口（可接受）：如果同一个 ISR 里 RI 和 TI 同时置位，上面第 2 步
 *   的清空会把 RI 分支刚存进去的那一个字节一起丢掉 —— 那一字节是在 REN 还开着
 *   时到达的，属于「突发边界上的那一个」。KISS 解析器下一个 0x0F 会重新同步；
 *   控制台侧的表现是握手里偶尔少一个字符（`echo=hell` 而不是 `echo=hello`），
 *   重发一次即可。想要严格零缺口就得在清空前先把该字节转交给
 *   debugUartPushRx()，代价是把 console 的耦合引进硬件层，不值得。
 */
static void escSerialTxRestoreRx(void)
{
    halDelayUs(100);
    rx_tail = rx_head;
    RI      = 0;
    SCON |= 0x10;                 /* REN = 1 */
    tx_ren_muted = 0;
}

/* 启动发送下一个字节。
 *
 * ⚠ 必须在 EA=0 的临界区里调用：它改 tx_busy / tx_ren_muted / SCON.REN，
 *   而同一个向量里的 RI 分支会改 rx_head；调试控制台那边也会在主循环里
 *   从这个函数入队。只在 TI 中断（EA 已被硬件清零）和
 *   escSerialWriteByte() 的 EA=0 临界区里调用。
 *
 * ⚠⚠ 写 SBUF 之前必须先清 TI（这条坑踩过，见 .skills/8051-uart-send-order.md）：
 *   8051 里 TI 只能由软件清。如果在 EA=0 的临界区里 kick 时上一字节的
 *   TI 还挂着（中断还没来得及跑），不清就写 SBUF，开中断后会立刻进一次
 *   「假完成」ISR，把 tx_busy 提前清掉并往正在移位的 SBUF 里再塞一个
 *   字节 —— 线上就变成重叠的帧。
 *   正常路径（TI 中断里）刚清过 TI，再清一次是幂等的。
 */
static void escSerialTxKick(void)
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

void escSerialWriteByte(uint8_t byte)
{
    uint8_t previous_ea = EA;
    uint8_t next;
    uint16_t guard;

    EA = 0;
    next = (uint8_t)((tx_head + 1U) & TX_MASK);
    if (next != tx_tail) {
        tx_buf[tx_head] = byte;
        tx_head = next;
        esc_uart_tx_total++;
        escSerialTxKick();
        EA = previous_ea;
        return;
    }
    EA = previous_ea;

    /* 环满。正常情况走不到这里：调试控制台最长的一行 63 字节正好塞进
     * 64 字节的环，而主循环里 EA=1，TI 中断会持续腾位置。真走到了就
     * 有界等待 —— **等待期间必须喂狗**（.skills/8051-uart-send-order.md）。
     * ⚠ 绝不能写成无界的 `while (环满) {}`：UART1 没在移位（波特率发生器
     *   TMR2 没跑、控制总线没接、SBUF 写入被忽略…）时会把整块板子挂死，
     *   症状是「上电只打出启动横幅、然后再也没有每秒信标」。 */
    guard = ESC_UART_SPIN_GUARD;
    while ((uint8_t)((tx_head + 1U) & TX_MASK) == tx_tail) {
        RELOAD_WATCHDOG_COUNTER();
        if (guard == 0U) {
            break;
        }
        guard--;
    }

    EA = 0;
    next = (uint8_t)((tx_head + 1U) & TX_MASK);
    if (next != tx_tail) {
        tx_buf[tx_head] = byte;
        tx_head = next;
        /* ⚠ 这里也必须计数。原先只有正常路径（uart.c 里 escSerialWriteByte
         * 开头那段）累加 tx_total，兜底分支漏掉了 —— 而 tx_total 是
         * `@1 ping` 的诊断字段，漏算会让「TX 卡死」看起来像「TX 很少」。
         * 诊断计数器不准会把排障引到错误方向。 */
        esc_uart_tx_total++;
        escSerialTxKick();
    } else {
        /* 有界等待也没等到位置 → 只能丢这一字节，并计数。
         * 保留计数是为了让「丢字节」在上板时是可见的，而不是静默错乱。 */
        esc_uart_tx_overflow++;
    }
    EA = previous_ea;
}

uint8_t escSerialTxIdle(void)
{
    /* 环空 + 没有字节在移位 + REN 已交还接收 = 这条线彻底空出来了。 */
    return (uint8_t)((tx_tail == tx_head) &&
                     (tx_busy == 0U) &&
                     (tx_ren_muted == 0U));
}

void escSerialWaitTxIdle(void)
{
    uint16_t guard = ESC_UART_SPIN_GUARD;

    while (escSerialTxIdle() == 0U) {
        RELOAD_WATCHDOG_COUNTER();
        if (guard == 0U) {
            return;                 /* 超时：最多丢一段诊断输出，不挂死 */
        }
        guard--;
    }
}

/* 阻塞封装：入队 len 个字节，**返回前保证它们已经真的发出去了**。
 * escSerialBootReport()（开机自检报告）和 kiss_telemetry（遥测回话）在用。
 *
 * ⚠ 这两个调用点都在主循环里（不是 20kHz 中断），所以这里可以等。
 *   绝不要在 20kHz 循环里调本函数：一行 63 字符就是 5.6ms，会把换相主循环
 *   饿死 100 多个周期。
 *
 * ⚠ REN 的开关由 TX 状态机在**突发边界**统一处理，本函数不再自己关/开，
 *   所以一行几十字节只会产生一个 REN 窗口，而不是每字节一个。 */
void escSerialWrite(const uint8_t *buf, uint16_t len)
{
    uint16_t i;

    for (i = 0; i < len; i++) {
        escSerialWriteByte(buf[i]);
    }
    escSerialWaitTxIdle();
}
