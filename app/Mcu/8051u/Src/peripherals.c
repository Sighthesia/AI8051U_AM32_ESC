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

/* 栅极驱动故障锁存。1 = 已因 nFAULT 拉低而永久关断，不再自动重启。
 * 理由：DRV8320 的 nFAULT 可能来自过流 / 过温 / 欠压 / 栅极驱动欠压，
 * 这些都不是「再等一会儿就好」的瞬态。上游 AM32 对 nFAULT 完全没有处理
 * （上游硬件没有 nFAULT 输入脚），旧移植也没做 —— 本板是唯一一处硬保护，
 * 必须宁可锁死也不能自动重启，否则故障会反复拉满电流。 */
static uint8_t driver_fault_latched = 0;

/* 编译期默认值 ESC_POWER_STAGE_ENABLE 落到运行期变量。
 * 见 initCorePeripherals() 末尾的注释：写成 `if (宏 && …)` 会被判成死代码。 */
static uint8_t power_stage_enable = ESC_POWER_STAGE_ENABLE;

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

    CMP_Init();
    PWMA_Init();
    TMR0_Init();
    TMR1_Init();
    TMR4_Init();
    UN_TIM2_Init();
    UN_PWMB_Init();
    ADC_Init();
    UART1_Init();

#if ESC_WATCHDOG_ENABLE
    IWDG_Init();
#endif

    __enable_irq();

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

/* 上游 main() 在 initCorePeripherals() 前后都调它。
 * 本工程没有 bootloader，也就没有「跳转到 app 后重置 SFR」的需要，
 * 只把 IAP 的等待周期设对（万一将来有人用 IAP 也不会写坏 flash）。 */
void initAfterJump(void)
{
    IAP_TPS = (uint8_t)CPU_FREQUENCY_MHZ;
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

    /* 外部 40MHz 晶振（X1 → U1.15/U1.16 的 XTALO/XTALI，带 C29/C30）。
     * XOSCCR 位定义见手册 §6.3.5：
     *   b7 ENXOSC=1  使能外部晶体振荡器
     *   b6 XITYPE=1  源是晶体（不是外部有源时钟信号）
     *   b5 GAIN=1    增益
     *   b4:b3 XCFILTER=00 → 晶体在 48M~24M 范围
     *   b0 XOSCST    只读，起振稳定标志
     * ⚠ 设计书要求「加起振失败的超时保护，不要死等」。
     *   死等会表现为「固件没跑」，和「晶振没起振」完全无法区分 ——
     *   而这两者的修法完全不同。超时后继续往下走：CPU 会跑在
     *   还没稳定的晶振上（大概率再过一会儿就稳了），但至少
     *   示波器上能看到引脚在动，能和「固件没跑」区分开。 */
    XOSCCR = 0xC0;
    guard = 60000;                 /* 约 1.2s @40MHz，远大于手册建议的等待 */
    while ((XOSCCR & 0x01) == 0) {
        if (guard == 0) {
            break;                 /* 起振超时：不阻塞，带病继续 */
        }
        guard--;
    }

    CLKDIV = 0x00;                 /* 不分频 */
    CLKSEL = 0x01;                 /* MCKSEL = 01 → 外部高速晶振（手册 §6.3.2） */
    /* 手册 §6.3.1 的注：切时钟前必须先把源准备好。上面已经等到 XOSCST=1
     * （或超时），这里再补几条 NOP 给时钟树切换留建立时间。 */
    _nop_(); _nop_(); _nop_(); _nop_(); _nop_();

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

    /* 控制串口 P1.6/P1.7：靠 UART1 外设驱动，不需要我们配方向，
     * 配成准双向即可（SFR 复位值），这里明确写一遍以防 clock_init 改过。 */
    P1_MODE_IO_PU(GPIO_ModePin_6 | GPIO_ModePin_7);

    /* P3.0/P3.1 是 STC-ISP 的 RXD_1/TXD_1，固件不用，保持准双向。 */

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

    /* 比较器中断优先级：级别 1（PCMP=1, PCMPH=0），与换相定时器同级。
     * 手册 §19 / IP2[5], IP2H[5]。 */
    PCMP  = 1;
    PCMPH = 0;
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

    /* 优先级：级别 3（IP2[4] + IP2H[4]）—— 20kHz 循环必须最高，
     * 它的 50µs 周期误差就是 AC-05 的考核对象。 */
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
 * PS=4 → 40MHz 下约 314ms。AM32 自己在 main() 与 tenKhzRoutine() 里喂狗，
 * 上游还有 signaltimeout（0.5s / 2s）软看门狗，所以 314ms 宽裕。 */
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
