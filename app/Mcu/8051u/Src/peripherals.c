/*
 * peripherals.c —— AI8051U 外设初始化 + 栅极驱动硬保护
 *
 * 蓝本：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/peripherals.c
 * 上一轮移植：git show 8baa391^:app/Mcu/8051u/Src/peripherals.c（引脚已按本板网表改过，
 *            但时钟选型反复出错、20kHz 没跑通）
 * 寄存器依据：/home/Sighthesia/Downloads/Firefox/Ai8051U.pdf（手册 §x.y）
 *
 * 归属：代理 A（硬件层）。
 */
#include "peripherals.h"
#include "targets.h"
#include "adc.h"
#include "uart.h"
#include "phaseouts.h"
#if ESC_DEBUG_UART_ENABLE
#include "debug_uart.h"
#endif

/* 栅极驱动故障锁存。1 = 已因 nFAULT 拉低而永久关断，不再自动重启。
 * 理由：DRV8320 的 nFAULT 可能来自过流 / 过温 / 欠压 / 栅极驱动欠压，
 * 这些都不是「再等一会儿就好」的瞬态。上游 AM32 对 nFAULT 完全没有处理
 * （上游硬件没有 nFAULT 输入脚），旧移植也没做 —— 本板是唯一一处硬保护，
 * 必须宁可锁死也不能自动重启，否则故障会反复拉满电流。 */
static uint8_t driver_fault_latched = 0;

/* 编译期默认值 ESC_POWER_STAGE_ENABLE 落到运行期变量。
 * 见 initCorePeripherals() 末尾的注释：写成 `if (宏 && …)` 会被判成死代码。 */
static uint8_t power_stage_enable = ESC_POWER_STAGE_ENABLE;

/* 1 = 时钟源没起振。见 targets.h 的 ESC_CLOCK_SOURCE 段落：没有运行期
 * fallback 是刻意的，因为所有时基常数都是编译期按 CPU_FREQUENCY_MHZ 算死的。 */
static uint8_t esc_clock_fault = 0;

/* ================================================================== *
 * 栅极驱动硬保护
 * ================================================================== */

void driverDisable(void)
{
    /* 先把输出锁存位写 0，再切模式：反过来的话，从准双向（弱上拉=1）
     * 切到推挽的那一瞬间之前，引脚是高电平，驱动器是开着的。 */
    DRIVER_ENABLE_PIN = 0;
    gpio_mode_set(DRIVER_ENABLE_PORT, DRIVER_ENABLE_MODE_PIN, GPIO_Mode_Out_PP);
    gpio_mode_set(DRIVER_ENABLE_PORT, DRIVER_ENABLE_MODE_PIN, GPIO_Mode_Out_FAST);
    DRIVER_ENABLE_PIN = 0;
}

void driverEnable(void)
{
    if (driver_fault_latched) {
        return;                 /* 锁死后不接受任何重新使能请求 */
    }
    DRIVER_ENABLE_PIN = (DRIVER_ENABLE_ACTIVE ? DRIVER_ENABLE_LEVEL : (1 - DRIVER_ENABLE_LEVEL));
}

uint8_t driverFaultLatched(void)
{
    return driver_fault_latched;
}

uint8_t driverFaultPresent(void)
{
    /* nFAULT 低有效。DRV8320 的 nFAULT 是开漏 + R16(10k) 上拉到 5V，
     * 所以 P3.3 平时读到 1，故障时读到 0。
     * ⚠ P3.3 必须配成数字输入（施密特 + 数字缓冲开），不能用高阻 ——
     *   GPIO_Init() 里已经这么配了，见下方 DRIVER_FAULT 的处理。 */
    if (DRIVER_FAULT_PIN == DRIVER_FAULT_ACTIVE) {
        if (!driver_fault_latched) {
            driver_fault_latched = 1;
            allOff();                 /* 先断 PWM，再断使能 */
            driverDisable();
        }
        return 1;
    }
    return 0;
}

/* ================================================================== *
 * 初始化总入口
 * ================================================================== */

void initCorePeripherals(void)
{
    /* ⚠ 第一条语句必须是 driverDisable()。
     *   网表：ENABLE_1 经 **R17(10k) 下拉到 GND**（R17.1 在 GND 网络、
     *   R17.2 在 ENABLE_1），DRV8320 的 EN 高有效。
     *   ⇒ 硬件已经保证复位瞬间驱动器是关断的，不依赖固件。
     *   固件的义务是尽早把 P3.5 从准双向口（内部弱上拉）切成推挽并输出低，
     *   把「固件没跑到」这段窗口压到最短 —— 这段时间里 MCU 引脚是弱上拉高，
     *   靠 R17 拉下来。 */
    driverDisable();

    configSystemClock();
    GPIO_Init();
    driverDisable();            /* GPIO_Init() 整口重配后再确认一次 */

    /* ESC_BRINGUP_LED 打开时**推迟**比较器初始化：P4.1 要留给阶段信标，
     * 打完信标再由 main() 调 CMP_Init() 把 LED 交还比较器。
     * 推迟期间零交叉不工作，但 bring-up 阶段本来就不该让电机转。 */
#if !ESC_BRINGUP_LED
    CMP_Init();
#endif
    PWMA_Init();
    TMR0_Init();
    TMR1_Init();
    TMR4_Init();
    UN_TIM2_Init();
    UN_PWMB_Init();
    ADC_Init();
    UART1_Init();

#if ESC_DEBUG_UART_ENABLE
    debugUartInit();
#endif

#if ESC_WATCHDOG_ENABLE
    IWDG_Init();
#endif

    __enable_irq();

    /* ⚠ 时钟故障闸门。放在最后是因为 escClockFaultBlink() 的闪烁要用
     *   halDelayMs()，而 TMR3 是延时用的定时器，必须先配好。
     *
     *   时钟没起振就绝不往下走：PWM ARR、换相计时器分频、延时系数、波特率
     *   全是编译期按 CPU_FREQUENCY_MHZ 算死的，晶振没振的时候跑起来的
     *   一切时序都是错的。此时功率级还没使能（driverEnable() 还没被调用），
     *   R17 下拉把驱动器按住，所以停在这里电机状态是安全的 —— 不会转，
     *   也不会被误判成「固件没跑」。 */
    if (esc_clock_fault) {
        escClockFaultBlink();        /* 不返回 */
    }

    /* 上电时驱动器保持关断，除非显式允许。
     * ESC_POWER_STAGE_ENABLE = 1 时也只有在 nFAULT 确认为高之后才使能。
     *
     * ⚠ 判据用**运行期变量**而不是宏：写成
     *     if (ESC_POWER_STAGE_ENABLE && ...) driverEnable();
     *   宏是 0 时编译器会把整段判成死代码并报 warning C177: unreachable code，
     *   而那块代码恰恰是上电时唯一允许动功率级的地方，不该被优化掉。
     *   做成变量后，调试器或串口命令还能在运行期改主意，不必重烧。 */
    if (power_stage_enable && !driverFaultPresent()) {
        driverEnable();
    }
}

void escSetPowerStageEnable(uint8_t enable)
{
    power_stage_enable = enable;
    if (enable) {
        driverEnable();
    } else {
        driverDisable();
    }
}

void enableCorePeripherals(void)
{
    /* C251 没有 NVIC。总中断由 initCorePeripherals() 末尾开；
     * 这里保留一个空实现以匹配上游 main() 的调用序列。 */
    EA = 1;
}

void escSoftwareReset(void)
{
    /* 先关总中断：复位指令本身是几条机器周期，期间若有 ISR 进来
     * （尤其 20kHz 循环和换相链）可能把 P_SW2 / 看门狗状态搅乱。 */

#if ESC_DEBUG_UART_ENABLE
    /* ⚠⚠ 必须**先**把发送缓冲排空再关中断。
     *
     * 发送由 UART1 的 TI 中断驱动（环形缓冲，见 uart.c），所以 TX 环里已排队
     * 的字节一个都还在缓冲里。原先这里直接 EA=0，那条线就永远发不出去。
     *
     * ⚠⚠ 2026-10-04：**理由变了**。以前排的是 `RST <reason> st=... armed=...`
     *   那条诊断行 —— 它现在**已经不发了**（改成记进 RAM，主机用 `status` 的
     *   `rst=` 字段问，理由见 app/Src/main.c 的 escResetDiagDump 注释）。
     *   现在要等的是**复位瞬间恰好已排队的应答**：这一圈如果主机刚好问了
     *   `status`/`ping`，而应答还在 TX 环里没发完，那条应答就是主机唯一能看到
     *   的证据（下一圈固件已经重启，`status` 里的实时字段全变了）。
     *   所以这段等待**保留**，只是它保护的对象换了。
     *
     * 上限 60000 次自旋：按 1T 40MHz 估，单次自旋约 0.25µs，最坏约 15ms。
     * 最长的应答是 `status`（约 130 字节 ≈ 11ms @115200），仍在上限之内；
     * 即使没排空也只是丢那条应答，不会卡死。上限与超时行为与改动前完全一致。
     *
     * ⚠ 2026-10-03 的补充仍然成立：调试控制台从 P3.0/P3.1 的软件 UART 迁到
     *   UART1 之后，debugUartTxIdle() 转发的 escSerialTxIdle() 还额外要求
     *   「REN 已交还接收」，所以最坏再多等一个字节时间（100µs）。
     */
    {
        uint16_t guard = 60000U;
        while (guard != 0U) {
            if (debugUartTxIdle()) {
                break;
            }
            guard--;
        }
    }

    /* 在软件复位前先撤销 UART1 到控制总线的复用，并把 P1.7 保持在空闲高电平。
     *
     * AI8051U 的 SWRST 复位边界不应依赖 P_SW1 是否已经恢复到上电默认值：如果
     * P_SW1 在该边界仍是 S1_S=10，后续启动序列会在 configSystemClock() 里先清
     * SCON/AUXR，再重新初始化 UART1；P1.7 可能在这段窗口被 UART 外设接管，产生
     * 一个没有 SBUF 写入的伪起始沿。P1.7 的锁存值先写高，再切回 GPIO，保证
     * 复位前最后一个可控状态就是 UART 空闲电平。 */
    P17 = 1;
    P_SW1 = (unsigned char)(P_SW1 & 0x3F);
#endif

    EA = 0;

    /* IAP_CONTR bit5 = SWRST，bit6 = SWBS。
     * SWBS 保持 0 → 复位后从用户程序启动；置 1 会复位进 ISP 下载模式，
     * 那样串口就永远只有 BSL 的握手、没有固件输出了。
     *
     * EAXFR 必须已开才能写 IAP_CONTR 之外的部分，但 IAP_CONTR 是普通 SFR
     * （0xC7），不受 EAXFR 影响。这里仍然显式打开，避免调用点在
     * configSystemClock() 之前就走到这里。 */
    EAXFR = 1;
    IAP_CONTR = 0x20;               /* SWRST = 1, SWBS = 0 */

    /* 理论上到不了这里。若硬件/手册有出入，也不要静默卡死：
     * 故意不复位回去，停在这里等看门狗兜底（EA=0 且不喂狗，
     * 溢出时间按 ESC_WATCHDOG_PS=7 约 157ms 后必然复位）。
     * ⚠ 实测现象：这种「兜底复位」和真正的软件复位在 WDT_FLAG 上
     * **无法区分**（都是 1），所以复位原因诊断只能靠 RST 行是否存在
     * 来交叉印证。 */
    for (;;) {
        ;
    }
}

/* 上游 main() 在 initCorePeripherals() 前后都调它。
 * 本工程没有 bootloader，也就没有「跳转到 app 后重置 SFR」的需要，
 * 只把 IAP 的等待周期设对（万一将来有人用 IAP 也不会写坏 flash）。 */
/* ------------------------------------------------------------------ *
 * 复位原因标志（必须在任何 WDT_CONTR 写入之前采样）
 *
 * WDT_FLAG = WDT_CONTR.7，只读。手册语义：
 *   · 看门狗溢出复位 / 上电复位 → 该位为 1
 *   · 软件复位（IAP_CONTR.SWRST） → 该位被清 0
 * 于是它一次就分开了「是 NVIC_SystemReset() 那两条判据」与「是看门狗在
 * 某个关中断窗口里溢出」—— 这两者用时序推算分不开（实测 2740ms 与两条
 * 判据的 1800ms / 3900ms 都不吻合）。
 *
 * ⚠ 必须在这里采（IWDG_Init() 是全工程第一处写 WDT_CONTR），晚一步就被
 *   `WDT_CONTR &= ~0x07` 之后的 `|= PS` 覆盖掉，读到的永远是假值。
 *   initAfterJump() 之前没有任何代码写 WDT_CONTR，所以这里安全。
 * ------------------------------------------------------------------ */
static uint8_t reset_cause_wdt_flag;

uint8_t escResetCauseWdtFlag(void)
{
    return reset_cause_wdt_flag;
}

void initAfterJump(void)
{
    IAP_TPS = (uint8_t)CPU_FREQUENCY_MHZ;
    reset_cause_wdt_flag = (uint8_t)WDT_FLAG;
}

/* ================================================================== *
 * 时钟：外部 40MHz 晶振
 * ================================================================== */

void configSystemClock(void)
{
    uint16_t guard;

    __disable_irq();

    P_SW2 = 0x80;           /* EAXFR = 1，打开 0x7E:xxxx 扩展 SFR */
    CKCON = 0x00;           /* 外部数据总线最快 */
    WTST   = 0x00;          /* 取指不等待，CPU 全速 */

#if ESC_CLOCK_SOURCE == ESC_CLOCK_IRC
    /* 台架模式：没有晶振的板子。IRCDIV 选 48MHz 档，CLKSEL 选内部 IRC。
     * CPU_FREQUENCY_MHZ 在 targets.h 里同步变成 48，所有时基常数随之正确。 */
    IRC48MCR = 0x80;                 /* 使能 IRC48M */
    guard = 60000;
    while ((IRC48MCR & 0x01) == 0) { /* 等 IRC 稳定 */
        if (guard == 0) { break; }
        guard--;
    }
    MCLKOCR  = 0x01;                 /* 48M 档 */
    IRCBAND &= 0x3F;                 /* 频段切到 48M */
    CLKDIV   = 0x00;
    CLKSEL   = 0x0C;                 /* MCK2SEL=11 + MCKSEL=00 -> 内部 IRC */
    _nop_(); _nop_(); _nop_(); _nop_(); _nop_();
    esc_clock_fault = (guard == 0) ? 1 : 0;
#else
    /* 外部 40MHz 晶振（X1 -> U1.15/U1.16 的 XTALO/XTALI，带 C29/C30）。
     * XOSCCR 位定义见手册 §6.3.5：
     *   b7 ENXOSC=1  使能外部晶体振荡器
     *   b6 XITYPE=1  源是晶体（不是外部有源时钟信号）
     *   b5 GAIN=1    增益
     *   b4:b3 XCFILTER=00 → 晶体在 48M~24M 范围
     *   b0 XOSCST    只读，起振稳定标志
     *
     * ⚠⚠ 起振失败**不再**「带病继续」然后照样 CLKSEL=0x01 —— 那是切到一颗
     *   没在振的晶振，CPU 会停摆或跑在未知频率上，症状和「固件没跑」
     *   完全无法区分。早先那版的注释说「超时后继续往下走，至少示波器上
     *   能看到引脚在动」是错的：切过去之后恰恰什么都看不到。
     *
     *   正确做法是**不切**，留在复位默认的 IRC 上，并置故障标志：
     *     - 功率级永不放行（R17 下拉 + 从不拉高 P3.5），电机不可能转
     *     - P4.1 打可辨认的故障闪烁，和「正常运行」一眼能分开
     *   降级到 IRC48M 不是一个选项：40->48 是 +20%，而 PWM ARR、换相
     *   计时器分频、延时系数、波特率全是编译期按 CPU_FREQUENCY_MHZ 算死的，
     *   带着错的时基驱动三相桥是炸机。台架需要 IRC 就重新编译
     *   ESC_CLOCK_SOURCE = ESC_CLOCK_IRC，常数会同步跟上。 */
    XOSCCR = 0xC0;
    guard  = 60000;                 /* 约 1.2s @40MHz，远大于手册建议的等待 */
    while ((XOSCCR & 0x01) == 0) {
        if (guard == 0) { break; }  /* 起振超时：留在 IRC，见上 */
        guard--;
    }

    if (guard != 0) {
        CLKDIV = 0x00;              /* 不分频 */
        CLKSEL = 0x01;              /* MCKSEL=01 → 外部高速晶振（手册 §6.3.2）*/
        _nop_(); _nop_(); _nop_(); _nop_(); _nop_();
        esc_clock_fault = 0;
    } else {
        esc_clock_fault = 1;        /* CLKSEL 一个字都不动 = 复位默认 IRC */
    }
#endif

    /* ⚠ 故意**不动** P3M0/P3M1。
     *   把 P3 整口清零会让 P3.5（ENABLE）从推挽变回准双向（内部弱上拉 = 高），
     *   而 DRV8320 的 EN 是高有效 —— 那等于把刚关掉的驱动器又打开。
     *   P3 口的逐位配置全部交给 GPIO_Init() / driverDisable()。
     *   厂商 clock_init() 是为了跑 LED 例程才整口清零，本工程不能照抄。 */
    P0M0 = 0x00; P0M1 = 0x00;
    P1M0 = 0x00; P1M1 = 0x00;
    P2M0 = 0x00; P2M1 = 0x00;
    P4M0 = 0x00; P4M1 = 0x00;
    P5M0 = 0x00; P5M1 = 0x00;
    P6M0 = 0x00; P6M1 = 0x00;
    P7M0 = 0x00; P7M1 = 0x00;

    ADCCFG = 0x00;
    AUXR  = 0x00;
    SCON  = 0x00;

    __enable_irq();
}

#if ESC_BRINGUP_LED
/* 上电阶段信标
 *
 * 见 targets.h 的 ESC_BRINGUP_LED 说明。
 *
 * 时序用**独立的空转延时**而不是 halDelayMs()：halDelayMs 依赖 TMR3，
 * 而 stage 1 的信标要在 initCorePeripherals() **之前**打，那会儿 TMR3
 * 还没配。LED 只要「看起来像」100ms / 800ms 就够，不需要精度 —— 如果
 * 时钟本身有问题，闪的快慢会变，但「闪几下」这个信息仍然成立。
 *
 * LED1 低电平点亮（阴极接 P4.1），所以写 0 = 亮。
 *
 * ⚠ 整个实现（含 beaconDelay）都包在 #if 里。出厂固件
 *   ESC_BRINGUP_LED=0 时这里一个字节都不生成 —— 否则 beaconDelay 会是
 *   一个没人引用的 static 函数（C174），main() 里那四处调用也会因为
 *   参数没用到而报 C138/C183，破坏「编译期零 warning」的基线。 */
static void beaconDelay(uint16_t units)
{
    uint16_t i;
    uint16_t k;

    /* 内层必须是 `_nop_()` 这种**有真实副作用**的指令，不能写成空循环
     * `for (j = 0; j < 600; j++) { }`。C251 会把空循环的计数器初始化和
     * 末次自增都判定为死赋值，报 C183 并把整个延时优化掉。
     * _nop_() 是真指令，优化器删不掉。 */
    for (i = 0; i < units; i++) {
        for (k = 0; k < 1000u; k++) {
            _nop_();
        }
        /* initCorePeripherals() 之后看门狗已经开启；阶段 2/3/4 的长信标
         * 远超约 157ms 超时（ESC_WATCHDOG_PS=7，推导见 targets.h），不喂狗就会在
         * 信标中途复位，永远到不了 P3.0
         * 存活方波。阶段 1 还没开狗，写 CLR_WDT 也无副作用。 */
        RELOAD_WATCHDOG_COUNTER();
    }
}

/* 时间常数（bring-up 模式专用，精度不重要，「看得见」才是关键）
 *
 *   1 unit ≈ 1000 × (nop + 循环开销 ≈ 3 时钟) ≈ 3000 时钟 ≈ 75µs @40MHz
 *
 * ⚠⚠⚠ 上一版的标定**错了两个数量级**：当时内层 200、短闪传 20，单位
 *   只有 200×20 = 4000 个 nop ≈ 0.1ms，**四个阶段加起来 0.3ms** ——
 *   肉眼绝不可能看见，于是被误判成「固件没跑」。
 *   「闪得太快看不见」和「压根没跑」在 LED 上长得一模一样，所以标定必须
 *   往**保守**偏：宁可慢到数得清，也不要快到看不见。 */
#define BEACON_SHORT       1300U    /* ≈ 100ms */
#define BEACON_LONG_ON     8000U    /* ≈ 600ms */
#define BEACON_LONG_OFF    3000U    /* ≈ 225ms */

void escBringupBeacon(uint8_t stage)
{
    uint8_t i;

    /* 一次驱动两个脚，避免调用点漏掉：
     *   P4.1 → LED1（低电平点亮，所以 level 0 = 亮）
     *   P3.1 → 示波器（同一节奏，低脉冲对应「亮」）
     * LED 只有一个状态、没有时间轴，看不出长短；P3.1 在示波器上能数出
     * 短/长，这正是「闪得太快看不见」时唯一还信得过的证据。 */
    gpio_mode_set(CMP_OUTPUT_PORT, CMP_OUTPUT_MODE_PIN, GPIO_Mode_Out_PP);

    for (i = 0; i < stage; i++) {          /* 短闪 ×stage */
        CMP_OUTPUT_PIN = 0;                 /* 低 = 亮 */
        HEARTBEAT_STAGE_PIN = 0;
        beaconDelay(BEACON_SHORT);
        CMP_OUTPUT_PIN = 1;
        HEARTBEAT_STAGE_PIN = 1;
        beaconDelay(BEACON_SHORT);
    }
    CMP_OUTPUT_PIN = 0;                     /* 长闪 ×1 作分隔 */
    HEARTBEAT_STAGE_PIN = 0;
    beaconDelay(BEACON_LONG_ON);
    CMP_OUTPUT_PIN = 1;
    HEARTBEAT_STAGE_PIN = 1;
    beaconDelay(BEACON_LONG_OFF);
}

void escBringupPulse(uint8_t count)
{
    uint8_t i;

    for (i = 0; i < count; i++) {
        CMP_OUTPUT_PIN = 0;
        HEARTBEAT_STAGE_PIN = 0;
        beaconDelay(BEACON_SHORT);
        CMP_OUTPUT_PIN = 1;
        HEARTBEAT_STAGE_PIN = 1;
        beaconDelay(BEACON_SHORT);
    }
}

/* P3.0 / P3.1 示波器心跳
 *
 * 为什么加这一路：LED1 接的是比较器输出，本来就不是心跳；而且 LED 只有
 * 两个状态，示波器上什么也看不出来。P3.0/P3.1 是 U4/U8 排针上的 ISP 脚，
 * **物理上最容易探测**，而固件本来不用它们（UART1 已重映射到 P1.6/P1.7）：
 *   P3.1 = 开机阶段信标（与 LED 同节奏，示波器单通道能数出短/长）
 *   P3.0 = 主循环存活心跳，由 main() 反复翻转 → 干净方波
 *
 * ⚠⚠ **烧完必须把 U4/U8 上的 USB 转串口线拔掉再上电。**
 *   P3.0 是 ISP 的 RX 脚，转串口芯片的 TX 也在驱动它。本工程把 P3.0 配成
 *   推挽输出，两个输出顶在一起会打架。只在 bring-up 模式下有这个问题，
 *   出厂固件不碰这两个脚。
 *
 * ⚠ 初值让 P3.1 为高、P3.0 为低。手册 p.55：上电时 P3.0/P3.1/P3.2 不能
 *   同时为低，否则进 USB 下载模式。P3.1 给高正是为了避开它。 */
void escHeartbeatInit(void)
{
    gpio_mode_set(HEARTBEAT_PORT, GPIO_ModePin_0 | GPIO_ModePin_1, GPIO_Mode_Out_PP);
    HEARTBEAT_STAGE_PIN = 1;      /* P3.1 = 静默高 */
    HEARTBEAT_LIVE_PIN  = 0;      /* P3.0 = 低 */
}
#else
/* 出厂固件：信标**整个不存在** —— 既不定义函数，也不定义 beaconDelay。
 * main() 里四处调用点同样被 #if 包住，所以没有任何地方会引用它。
 * 空函数体的写法会被报 C47（形参未引用）且留下 L16 未调用段，
 * 破坏「编译期零 warning」的基线。
 * 声明留在 peripherals.h 里，纯为让 main.c 的调用点在两种配置下都能编过。 */
#endif

/* 晶振/IRC 起振失败时的唯一出口。
 *
 * P4.1 在正常路径上是比较器输出（`CMPO_S=1`），而这里**不初始化比较器**，
 * 所以 P4.1 归我们当普通 GPIO 用。
 * LED1 是低电平点亮（网表：阴极接 P4.1，阳极经 R25 接地），
 * 所以下面写 1 = 灭，写 0 = 亮。
 *
 * 两短一长的节奏：和正常运行时 LED 的表现完全不同，不会认错。
 * 故意不喂看门狗也没关系——这里本来就该永远停在这个状态。
 */
void escClockFaultBlink(void)
{
    uint8_t i;

    gpio_mode_set(CMP_OUTPUT_PORT, CMP_OUTPUT_MODE_PIN, GPIO_Mode_Out_PP);

    while (1) {
        for (i = 0; i < 2; i++) {           /* 短闪 ×2 = 亮 */
            CMP_OUTPUT_PIN = 0;
            halDelayMs(120);
            CMP_OUTPUT_PIN = 1;
            halDelayMs(120);
        }
        CMP_OUTPUT_PIN = 0;                  /* 长闪 ×1 = 亮 720ms */
        halDelayMs(720);
        CMP_OUTPUT_PIN = 1;
        halDelayMs(360);
    }
}

/* ================================================================== *
 * GPIO
 * ================================================================== */

void GPIO_Init(void)
{
    /* 厂商 clock_init() 的做法：整口先 IN_REST（施密特 + 数字输入开），
     * 再整口 Out_REST。逐位配置随后覆盖。 */
    gpio_mode_set(P0, GPIO_ModePin_All, GPIO_Mode_IN_REST);
    gpio_mode_set(P1, GPIO_ModePin_All, GPIO_Mode_IN_REST);
    gpio_mode_set(P2, GPIO_ModePin_All, GPIO_Mode_IN_REST);
    gpio_mode_set(P3, GPIO_ModePin_All, GPIO_Mode_IN_REST);
    gpio_mode_set(P4, GPIO_ModePin_All, GPIO_Mode_IN_REST);
    gpio_mode_set(P5, GPIO_ModePin_All, GPIO_Mode_IN_REST);
    gpio_mode_set(P6, GPIO_ModePin_All, GPIO_Mode_IN_REST);
    gpio_mode_set(P7, GPIO_ModePin_All, GPIO_Mode_IN_REST);

    gpio_mode_set(P0, GPIO_ModePin_All, GPIO_Mode_Out_REST);
    gpio_mode_set(P1, GPIO_ModePin_All, GPIO_Mode_Out_REST);
    gpio_mode_set(P2, GPIO_ModePin_All, GPIO_Mode_Out_REST);
    gpio_mode_set(P3, GPIO_ModePin_All, GPIO_Mode_Out_REST);
    gpio_mode_set(P4, GPIO_ModePin_All, GPIO_Mode_Out_REST);
    gpio_mode_set(P5, GPIO_ModePin_All, GPIO_Mode_Out_REST);
    gpio_mode_set(P6, GPIO_ModePin_All, GPIO_Mode_Out_REST);
    gpio_mode_set(P7, GPIO_ModePin_All, GPIO_Mode_Out_REST);

    /* 逐位覆写 ---------------------------------------------------------- */

    /* 栅极驱动 ENABLE = P3.5：推挽 + 快驱动，输出 0（保持关断）。
     * 这里只配模式，电平由 driverDisable() 负责（initCorePeripherals
     * 在 GPIO_Init 之后又调了一次 driverDisable）。 */
    gpio_mode_set(DRIVER_ENABLE_PORT, DRIVER_ENABLE_MODE_PIN, GPIO_Mode_Out_PP);
    gpio_mode_set(DRIVER_ENABLE_PORT, DRIVER_ENABLE_MODE_PIN, GPIO_Mode_Out_FAST);

    /* nFAULT = P3.3：开漏输入 + 10k 外部上拉。
     * 必须开施密特与数字输入缓冲（开漏 + 长走线），关掉内部下拉。 */
    gpio_mode_set(DRIVER_FAULT_PORT, DRIVER_FAULT_MODE_PIN, GPIO_Mode_IN_FLOATING);
    P3_ST_ENABLE(DRIVER_FAULT_MODE_PIN);
    P3_DIGIT_IN_ENABLE(DRIVER_FAULT_MODE_PIN);
    P3_PULL_DOWN_DISABLE(DRIVER_FAULT_MODE_PIN);

    /* ADC 输入：P0.6（电流）、P1.0（母线）。手册 §21.1.1 要求高阻输入
     * 且关掉数字输入缓冲（否则引脚自身的数字门限会在模拟量上吃电流）。 */
    gpio_mode_set(CURRENT_ADC_PORT, CURRENT_ADC_MODE_PIN, GPIO_Mode_AIN);
    gpio_mode_set(VOLTAGE_ADC_PORT, VOLTAGE_ADC_MODE_PIN, GPIO_Mode_AIN);

    /* ⚠⚠⚠ P1.7（UART1 TX）必须推挽 + **快速 + 强驱动**；P1.6（RX）必须高阻输入。
     *
     * 原来的写法是 `P1_MODE_IO_PU(Pin_6 | Pin_7)`，注释说「靠 UART1 外设驱动，
     * 配成准双向即可」—— **这个假设是错的，而且症状极其容易误判。**
     *
     * ① 准双向口的高电平靠内部弱上拉（手册 §13.3.1 + §13.3.5：约 4K@5V）实现，
     *    源电流很小；而 P1.7 要经 **R2 33Ω** 驱动控制总线、对端 RX 还有
     *    **R1 100Ω** 到地，需要毫安级。**高电平抬不起来**，主机看到的是
     *    勉强越过门限的残包：`0xFF` 是全 mark（连起始位沿都没认出来），
     *    `0x3F` 是 '?' 且停止位为 0（成帧错误）。这与「波特率不对」的假象
     *    几乎一样，但根因完全不同。
     *
     * ② 手册 §13.1.5 / §13.1.6：**P1SR / P1DR 的复位值都是 `1111,1111`**，
     *    而 `0` 才是「快速翻转 / 增强驱动」。全工程从未写过这两个寄存器，
     *    所以只把 P1M1/P1M0 改成推挽**还不够** —— 口仍是
     *    SPEED_LOW + DRIVE_MEDIUM，正是同一个病根。
     *    ⚠ P1SR(0x7EFE21) / P1DR(0x7EFE29) 是**扩展 SFR，不开 EAXFR 会被
     *      硬件静默丢弃且不报错**（这条坑在「带看门狗的诊断固件跑不起来」
     *      那次踩过）。此处依赖 initAfterJump() 已经 `P_SW2 = 0x80`。
     *
     * ③ P1.6 用准双向口会给共享总线加一个 4K 上拉到 5V，**并在总线上与对端
     *    驱动对抗**；而且它自己的输入门限还要额外跨过这个弱上拉。SDK 的
     *    `GPI_FLOATING_IN`（`zf_driver_gpio.c`）是「高阻 + 上下拉全关」，
     *    能双向通的 `uart_bringup.c:126` 也是 `P3_MODE_IN_HIZ`。
     *    **这是能通的镜像与真实固件之间的第三项差异。**
     *
     * 对照证据：硬件 UART1 自检镜像 `uart_bringup.c:121-126` 三项齐全
     *   P3_MODE_OUT_PP + P3_SPEED_HIGH + P3_MODE_IN_HIZ，
     *   而它和真实固件**只差这些**。所以这三项不是洁癖，是判据。
     *
     * 推挽在共用总线上是安全的：两片 MCU 的 TX 各经一颗 BAT54 二极管或到总线，
     * 二极管互相隔离；空闲时 UART 的 TX 停在高电平，推挽只是把它拉成强高，
     * 不会顶到对方（二极管反偏）。
     */
    P1_MODE_IN_HIZ(GPIO_ModePin_6);      /* RX：高阻输入，SDK floating input */
    P1_PULL_UP_DISABLE(GPIO_ModePin_6);   /*   上下拉全关，不给共享总线加载 */
    P1_PULL_DOWN_DISABLE(GPIO_ModePin_6);
    P1_MODE_OUT_PP(GPIO_ModePin_7);      /* TX：推挽 */
    P1_SPEED_HIGH(GPIO_ModePin_7);       /*   快速翻转（P1SR 复位默认是「慢」）*/
    P1_DRIVE_HIGH(GPIO_ModePin_7);       /*   增强驱动（P1DR 复位默认是「一般」）*/

    /* P3.0/P3.1 的最终用途由编译开关决定：
     *   ESC_BRINGUP_LED=1            -> main() 接管为示波器信标 + 8Hz 心跳；
     *   ESC_UART_BRINGUP / _SOFT_TEST -> uart_bringup.c 接管为硬件 UART1
     *                                    （S1_S = 0b00 的原生脚）；
     *   出厂固件（两个都关）           -> 完全交还给 ISP，固件不碰这两个脚。
     *   同时打开任意两个由 targets.h 的 #error 拒绝。
     * 这里先不改变它们，交给对应模块。
     *
     * ⚠ 2026-10-03：调试控制台**不再**用 P3.0/P3.1。它从软件 UART 迁到了
     *   UART1 的 P1.6/P1.7（INT4 与 TMR3 都是硬件固定 0 级，无法避开同样固定
     *   0 级的 20kHz 循环，见 debug_uart.c 的文件头）。 */

    /* 再确认一次 ENABLE 为低（上面整口 Out_REST 之后引脚是准双向态）。 */
    DRIVER_ENABLE_PIN = 0;
}

/* ================================================================== *
 * BEMF 比较器
 *
 * 手册 §19：CMP+ 由 CMPEXCFG.CMPPS[1:0] 选，CMP- 由 CMPNS 选；
 *         输出脚由 P_SW2.CMPO_S 选（0 → P4.5，1 → P4.1）。
 * 网表：CMP_O_1 = U1.31 = P4.1 → LED1，所以 CMPO_S = 1。
 * ================================================================== */
void CMP_Init(void)
{
    /* BEMF 输入与虚拟中点：高阻 + 关施密特 + 关数字输入。
     * 施密特必须关 —— 它会在 BEMF 的慢沿上制造多个假过零点。 */
    gpio_mode_set(P4, GPIO_ModePin_4 | GPIO_ModePin_5 | GPIO_ModePin_6, GPIO_Mode_AIN);
    gpio_mode_set(P5, GPIO_ModePin_0 | GPIO_ModePin_1, GPIO_Mode_AIN);

    /* P4.1 = 比较器外部输出（→ LED1）。推挽 + 快驱动，示波器/LED 都看得见。
     * 施密特与数字输入保持开：万一将来要切回 I/O 口中断（向量 41，
     * 需要汇编跳板）就不用重新配。这里不使能 P4INTE。 */
    gpio_mode_set(CMP_OUTPUT_PORT, CMP_OUTPUT_MODE_PIN, GPIO_Mode_Out_PP);
    gpio_mode_set(CMP_OUTPUT_PORT, CMP_OUTPUT_MODE_PIN, GPIO_Mode_Out_FAST);
    P4_ST_ENABLE(CMP_OUTPUT_MODE_PIN);
    P4_DIGIT_IN_ENABLE(CMP_OUTPUT_MODE_PIN);

    CMPCR1 = 0x00;
    NIE   = 0;                       /* 手册 §19.4.1：先关边沿中断 */
    PIE   = 0;
    CMPOE = 1;                       /* 输出到 P4.1 */
    CMPEN = 1;

    /* CMPCR2 = 0x29 → DISFLT=0（开 0.1µs 模拟滤波），LCDTY=0b101001=41。
     * 手册 §19.3.2：LCDTY=n 时实际滤波时间 = (n+2) 个 CPU 时钟 = 43 个
     * 时钟 ≈ 1.075µs @40MHz。这个延时是**均匀**的，不影响 RPM 标定，
     * 只把零交叉判定的分辨率下压到约 1µs。 */
    CMPCR2 = 41;
    DISFLT = 0;
    INVCMPO = 0;                     /* 非取反输出：P4.1 高 = CMP+ > CMP- */

    CMPO_S = 1;                      /* 比较器输出路由到 P4.1（手册 §19.2） */

    /* I/O 口中断通道（P4.1）—— 默认**不**使能。
     * 零交叉走比较器自身中断（向量 21），见 commutate.h 的说明。
     * 保留这三行是为了让需要切回方案时有现成的配置。 */
    P4INTE &= ~CMP_OUTPUT_MODE_PIN;
    P4IM0   = 0x00;                  /* P4IM1=0,IM0=0 → 下降沿（手册 §14.1.3） */
    P4IM1   = 0x00;

    /* 初始监视 A 相 BEMF。phaseouts.c 的每个相函数会重新选。 */
    CMPEXCFG = PHASE_A_COMP;         /* CMPPS=00 → P4.6，CMPNS=0 */

    /* 比较器中断优先级：级别 3（PCMP=1, PCMPH=1）。
     * 手册 §19 / IP2[5], IP2H[5]。
     *
     * ⚠ 这里原先写的是「级别 1，与换相定时器同级」，**是错的**：
     *   换相定时器 TMR0 是 PT0=1/PT0H=1 = 级别 3（见 TMR0_Init）。
     *   两边都是 level-1 的说法自相矛盾，实际配出来是
     *   「20kHz 循环(3) > 换相定时器(3) > 比较器(1)」。
     *
     *   后果不是「比较器慢一点」，而是**零交叉判定的延迟等于一整个
     *   20kHz 循环的时长**。而 20kHz 循环的占用率在 20%~90% 之间浮动
     *   （取决于那一圈跑不跑 PID），所以零交叉延迟在 10µs~45µs 之间抖。
     *   换相间隔 50µs 量级下，这直接是换相时刻的抖动，直接吃扭矩。
     *   而且是个正反馈恶化：循环越满 → 零交叉越晚 → 越容易误判失步。
     *
     *   上游 AM32 在 ARM 上的意图是明确的：换相链最重、20kHz 循环最轻。
     *   之前把 20kHz 循环顶到最高级，理由是「它的周期是固定的 50µs，
     *   要压周期误差」—— 但那 20kHz 循环只是累加计数器、跑 1kHz PID、
     *   做占空比换算，**抖几微秒没有任何后果**；真正的命脉是零交叉时刻。
     *   优先级排反了。
     *
     *   现在的排法（见 stc8051u_it.h）：
     *     级别 3  CMP + TMR0   换相链，内部互不抢占、整体抢占 20kHz 循环
     *     级别 2  TMR4          20kHz 循环，可被换相链打断
     */
    PCMP  = 1;
    PCMPH = 1;
}

/* ================================================================== *
 * 高级 PWM（PWMA）—— 三相互补栅极驱动
 *
 * 手册 §27.9 的寄存器表；数值与 Icey 一致的地方都注明了依据。
 * ================================================================== */
void PWMA_Init(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;

    /* 六路栅极输出 P0.0..P0.5：推挽 + 快驱动（40MHz 边沿，减小开关损耗）。 */
    gpio_mode_set(P0, GPIO_ModePin_0 | GPIO_ModePin_2 | GPIO_ModePin_4, GPIO_Mode_Out_PP);
    gpio_mode_set(P0, GPIO_ModePin_1 | GPIO_ModePin_3 | GPIO_ModePin_5, GPIO_Mode_Out_PP);
    gpio_mode_set(P0, GPIO_ModePin_0 | GPIO_ModePin_2 | GPIO_ModePin_4, GPIO_Mode_Out_FAST);
    gpio_mode_set(P0, GPIO_ModePin_1 | GPIO_ModePin_3 | GPIO_ModePin_5, GPIO_Mode_Out_FAST);

    /* 手册 §27.9.1：C1PS/C2PS/C3PS = 01 → CH1=P0.0/P0.1、CH2=P0.2/P0.3、
     * CH3=P0.4/P0.5。正是网表的 AIN/BIN/CIN_H/L。 */
    PWMA_PS   = 0x55;
    PWMA_ENO  = 0x00;
    PWMA_IOAUX = 0x00;               /* 输出只由 ENO 控制，不受刹车门控 */

    PWMA->OISR = 0x00;               /* 空闲电平全 0（手册 §27.9.36） */
    PWMA->CR2  = 0x00;

    PWMA->ARRH = (uint8_t)((uint32_t)PWM_AUTORELOAD >> 8);
    PWMA->ARRL = (uint8_t)((uint32_t)PWM_AUTORELOAD & 0xFF);

    PWMA->DTR  = DEAD_TIME;          /* 手册 §27.9.35：DTG[7:5]=000 → DTG × tCK_PSC */

    /* 比较模式：OCxM = 110（PWM 模式 1），OCxPE = 1（CCR 预装载）。
     * 0x68 = 0110_1000 → OC1CE=0, OC1M=110, OC1PE=1, OC1FE=0, CC1S=00。 */
    PWMA->CCER1 = 0x00;
    PWMA->CCER2 = 0x00;
    PWMA->CCMR1 = 0x68;
    PWMA->CCMR2 = 0x68;
    PWMA->CCMR3 = 0x68;

    /* 手册 §27.9.17：CCER1 = B7 CC2NP / B6 CC2NE / B5 CC2P / B4 CC2E
     *                        B3 CC1NP / B2 CC1NE / B1 CC1P / B0 CC1E
     * 0x55 → CH1、CH2 全部使能（上下管都开，带死区）。
     * CCER2 = 0x05 → CH3 上下管都使能。
     * 初始化为「三相全斩波」，等不到换相命令时也不会突然驱动电机
     * （CCR 初始为 0 → 占空比 0）。 */
    PWMA->CCER1 = 0x55;
    PWMA->CCER2 = 0x05;

    /* 手册 §27.9.34：BKR = 0x88 → MOE=1（主输出使能）+ OSSI=1，
     * BKE=0（不用刹车输入，板上没接）、LOCK=00（不写保护）、
     * OSSR=0。配合 OSSI=1，MOE 有效时：
     *   CCnE=1,CCnNE=1 → 上下管互补 PWM（带死区）
     *   CCnE=1,CCnNE=0 → 高边 PWM，低边常关
     *   CCnE=0,CCnNE=1 → 低边 PWM，高边常关
     *   CCnE=0,CCnNE=0 → 该相悬空
     * 这张表（手册 §27.9.17 末尾）是 phaseouts.c 里所有 CCER 字码的依据。 */
    PWMA->BKR = 0x88;

    /* 手册 §27.9.5：CR1 = 0x81 → ARPE=1（ARR 预装载）+ CEN=1（计数器启动），
     * CMS=00 边沿对齐、DIR=0 向上计数、UDIS=0（允许更新事件）。 */
    PWMA->CR1 = 0x81;

    /* 手册 §27.9.6：CR2 = 0x21
     *   b0 CCPC = 1 → CCnE/CCnNE/CCnP/CCnNP/OCnM 变成预装载，
     *                  **只在 COM 事件（EGR.COMG，即 EGR=0x20）时才生效**
     *   b6:b4 MMS = 010 → 更新事件作为 TRGO
     * 手册 §27.9.6 末句：「只有第一组 PWM（PWMA）的 TRGO 可用于触发启动 ADC」，
     * 于是每个 PWM 周期（24kHz）自动触发一次 ADC 转换。
     * ⚠ 这就是 phaseouts.c 每次换相后必须写 EGR = 0x20 的原因 ——
     *   换了 CCER 而不发 COM 事件，新使能位不会生效。 */
    PWMA->CR2 = 0x21;

    PWMA->EGR = 0x01;                /* UG：装载 ARR/CCR 影子并清计数器 */
    PWMA_ENO = 0x3F;                 /* 手册 §27.9.3：ENO1P..ENO3N 六路全使能 */
}

/* ================================================================== *
 * 定时器
 * ================================================================== */

/* TMR0 = COM_TIMER（换相定时器），中断向量 1
 *
 * 模式 1（16 位不可重装载）+ 1T + TM0PS = 39 → tick = 40/40MHz = **1.000µs**。
 * ⚠ Icey 用的是 TM0PS = CPU_FREQUENCY_MHZ/2 - 1 = 19 → 0.5µs，
 *   而上游 main.c 的换相时间常数（waitTime、commutation_interval、
 *   advance、POLLING_MODE_THRESHOLD…）全部按 1µs 算。这是旧移植
 *   RPM 差一倍的根因（设计书 §7 风险 2）。本工程统一 1µs。
 *
 * 优先级：级别 3（PT0=1, PT0H=1），与 20kHz 主循环同级 → 互不抢占。
 * Icey 把 TMR0 设成最高优先级、TMR4 留在最低，换相链可以把 20kHz 循环
 * 压后最多一个中断周期（≈2µs / 50µs = 4%），已经吃掉 AC-05 的全部余量。
 * 这里让两者同级，20kHz 循环的相位误差才有界。 */
void TMR0_Init(void)
{
    TM0PS = (uint8_t)(CPU_FREQUENCY_MHZ - 1);   /* ÷40 */
    AUXR &= ~0x80;                               /* T0x12 = 0 → 1T 模式 */
    TMOD &= 0xF0;
    TMOD |= 0x01;                                /* T0 模式 1 = 16 位不可重装载 */
    TMR0_SET(0);
    TF0   = 0;
    TR0   = 1;
    ET0   = 0;                                   /* 换相定时器不自动开中断，
                                                由 SET_AND_ENABLE_COM_INT 装值后开 */
    PT0   = 1;
    PT0H  = 1;
}

/* TMR1 = INTERVAL_TIMER（自由运行的 16 位计数器），中断向量 3 但不产生中断
 *
 * 为什么必须是自由运行的：上游把 INTERVAL_TIMER 当「距上次换相过了多少 µs」
 * 直接读（interruptRoutine() 读它记 thiszctime，zcfoundroutine() 读它判超时），
 * 所以它不能自动重装载，只能被 SET_INTERVAL_TIMER_COUNT(0) 归零。
 * 模式 1 + 1T + TM1PS = 39 → 1.000µs/tick（同上，Icey 的 0.5µs 是错的）。 */
void TMR1_Init(void)
{
    TM1PS = (uint8_t)(CPU_FREQUENCY_MHZ - 1);   /* ÷40 */
    AUXR &= ~0x40;                               /* T1x12 = 0 → 1T 模式 */
    TMOD &= 0x0F;
    TMOD |= 0x10;                                /* T1 模式 1 = 16 位不可重装载 */
    TMR1_SET(0);
    TF1   = 0;
    TR1   = 1;
    ET1   = 0;                                   /* 只当计数器用，不产生中断 */
}

/* TMR4 = 20kHz 主循环，中断向量 20
 *
 * 手册 §15.4：TMR4 是 16 位自动重装载定时器，TM4PS 是 8 位预分频，
 * T4T3M[5] = T4x12 选 12T/1T，T4T3M[7] = T4R 启动，IE2[6] = ET4 开中断。
 * TM4PS = 39 且 1T → 1µs/tick，装载 50 → 50µs = **20.000kHz**。
 * ⚠ 用 T4T3M|=0x20 是「1T」，|=0x80 是启动；Icey 的写法正确，沿用。 */
void TMR4_Init(void)
{
    TM4PS = (uint8_t)(CPU_FREQUENCY_MHZ - 1);   /* ÷40 → 1µs/tick */
    T4T3M |= 0x20;                               /* T4x12 = 0 → 1T 模式 */
    T4T3M &= ~0x80;
    TMR4_RELOAD((uint16_t)(1000000UL / LOOP_FREQUENCY_HZ));
    T4T3M |= 0x80;                               /* T4R = 1 启动 */
    T4IF  = 0;
    IE2  |= 0x40;                                /* ET4 = 1 */

    /* 优先级：级别 2（IP2[4]=1, IP2H[4]=0）。
     *
     * ⚠ 原先是级别 3（最高），理由写的是「50µs 周期误差就是 AC-05 的考核
     *   对象」。这个理由站不住，而且把优先级排反了：
     *
     *   这个循环干的事是：累加 5 个计数器、判 armed/running、1kHz 门控
     *   跑 PID、爬升门控、占空比换算、两次 PWM 寄存器写。
     *   **抖几微秒没有任何后果** —— 计数器多一少一在 50µs 尺度上无意义，
     *   PID 是 1kHz 的，抖 1µs 完全淹没。
     *
     *   而换相链（CMP 零交叉 → TMR0 换相定时）**直接决定换相时刻**，
     *   延迟就是扭矩损失。原来 CMP 在级别 1、TMR4 在级别 3，意味着
     *   零交叉要等整个 20kHz 循环跑完，延迟 10µs~45µs（随占用率浮动），
     *   换相间隔本身才 50µs。
     *
     *   现在：换相链级别 3 互不抢占、整体抢占本循环；本循环降到级别 2。
     *   本循环被换相链打断只会让某次循环晚几十 µs 完成，下一次 TMR4
     *   中断照常按 50µs 触发（硬件定时器不依赖软件），所以对 AC-05
     *   的「周期误差」实际上没有影响。
     */
    /* ⚠⚠ 下面这两行**对 TMR4 完全没有作用**，是历史误读写进来的。
     *
     * 手册 §13.3「中断向量地址及同级中断优先级中断查询次序表」与 §13.4.3
     * 「中断优先级寄存器」：
     *     Timer3 / Timer4 / Timer2 / INT2 / INT3 **没有优先级位，
     *     硬件固定 0 级（最低）**
     *     PX4 / PX4H = IP2^4 / IP2H^4 → 属于 **INT4**（向量 16），不是 Timer4
     *
     * 所以 TMR4 的实际优先级是**硬件固定的 0 级**，与写不写这两行无关。
     * `PX4 = 1; PX4H = 1;` 只是把（未被使能的）INT4 设成 3 级。
     *
     * 好消息：换相链因此**天然**在 20kHz 循环之上 —— CMP 是 3 级、TMR0 是 3 级
     * （PT0=1/PT0H=1），都远高于 TMR4 的固定 0 级，正是设计书 §7 要的排序，
     * 而且是硬件保证的、不依赖任何软件配置。
     *
     * ✅ bank 2 被 CMP(3 级) 和 TMR4(0 级) 共用是**正确的，不要改**。
     *   曾一度把它当成隐患、打算把 TWENTY_KHZ_IRQHandler 挪到 bank 3 ——
     *   那个判断是错的：8051 在中断进入时压栈当前寄存器组、返回时弹栈还原，
     *   Keil 的 USING(n) 还会额外生成一组 PUSH/POP，所以**嵌套中断之间共用
     *   一个寄存器组是安全的**。8051 真正的经典坑是中断与**主程序代码**共用。
     *   实测也支持：板上 CMP 与 TMR4 一直共用 bank 2 在跑，20kHz 循环的计数器
     *   单调递增（tenk/st），电压与电芯数也都正确。 */
    PX4  = 1;
    PX4H = 1;
}

/* TMR2 = UART1 波特率发生器（无中断）
 * 具体装值在 uart.c 的 UART1_Init() 里做（手册 §17.3 的 BRT 公式）。 */
void UN_TIM2_Init(void)
{
    /* 只保证 TMR2 处于「定时器」模式且停止，由 uart.c 接管。 */
    T2_CT = 0;
    T2R   = 0;
    T2IF  = 0;   /* AUXINTIF[0]。⚠ 厂商头没有 TF2 这个 sbit，写 TF2 会报 C67 */
}

/* PWMB 本目标完全不用（网表没有需要 PWMB 的外设），显式关掉省电。 */
void UN_PWMB_Init(void)
{
    PWMB_IER = 0x00;
    PWMB_CR1 = 0x00;
    PWMB_CR2 = 0x00;
    PWMB_ENO = 0x00;
    PWMB_SR1 = 0x00;
    PWMB_SR2 = 0x00;
}

/* 看门狗
 * 手册 §8：WDT_CONTR[2:0] 是预分频，溢出时间 = 12*32768*2*(PS+1)/SYSclk。
 * ESC_WATCHDOG_PS=7 → 40MHz 下约 157ms（手册公式 12*32768*2*(PS+1)/SYSclk）。
 * AM32 自己在 main() 与 tenKhzRoutine() 里喂狗，上游还有 signaltimeout
 * （0.5s / 2s）软看门狗，所以 157ms 宽裕。
 * ⚠ 早期注释的「PS=4 → 314ms」两处都是错的：少乘了一次 2（正确值 98.3ms），
 *   而 PS 早已从 4 改成 7。完整推导见 app/Inc/targets.h。 */
void IWDG_Init(void)
{
    WDT_CONTR &= (unsigned char)~0x07;
    WDT_CONTR |= (unsigned char)(ESC_WATCHDOG_PS & 0x07);
    IDL_WDT = 0;      /* IDLE 模式下继续计数 */
    EN_WDT  = 1;
    CLR_WDT = 1;
}

/* ================================================================== *
 * PWM 寄存器访问
 * ================================================================== */

void generatePwmTimerEvent(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    /* 手册 §27.9.12：UG = 产生更新事件（重装 ARR/CCR 影子 + 清计数器）。
     * ⚠ 换相路径要用的是 COMG = 0x20，不是这个 0x01 —— 见 phaseouts.c。 */
    PWMA->EGR = 0x01;
}

void SET_PRESCALER_PWM(uint16_t presc)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->PSCRH = (uint8_t)(presc >> 8);
    PWMA->PSCRL = (uint8_t)(presc & 0xFF);
    /* 手册 §27.9.21：PSCR 是预装载的，写完必须产生一次更新事件才生效。 */
    PWMA->EGR = 0x01;
}

void SET_AUTO_RELOAD_PWM(uint16_t relval)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->ARRH = (uint8_t)(relval >> 8);
    PWMA->ARRL = (uint8_t)(relval & 0xFF);
    PWMA->EGR = 0x01;      /* ARPE=1，影子值要 UG 才进当前寄存器 */
}

void SET_DUTY_CYCLE_ALL(uint16_t newdc)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCR1H = (uint8_t)(newdc >> 8);
    PWMA->CCR1L = (uint8_t)(newdc & 0xFF);
    PWMA->CCR2H = (uint8_t)(newdc >> 8);
    PWMA->CCR2L = (uint8_t)(newdc & 0xFF);
    PWMA->CCR3H = (uint8_t)(newdc >> 8);
    PWMA->CCR3L = (uint8_t)(newdc & 0xFF);
    /* CCR 有 OCxPE=1 预装载，20kHz 循环里每个 PWM 周期都会随 UEV 生效，
     * 这里不需要额外 UG（多发一次 UG 会把 ARR 影子也重装，白折腾）。 */
}

void setPWMCompare1(uint16_t compareone)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCR1H = (uint8_t)(compareone >> 8);
    PWMA->CCR1L = (uint8_t)(compareone & 0xFF);
}

void setPWMCompare2(uint16_t comparetwo)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCR2H = (uint8_t)(comparetwo >> 8);
    PWMA->CCR2L = (uint8_t)(comparetwo & 0xFF);
}

void setPWMCompare3(uint16_t comparethree)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCR3H = (uint8_t)(comparethree >> 8);
    PWMA->CCR3L = (uint8_t)(comparethree & 0xFF);
}
