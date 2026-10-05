/*
 * board_clock.c —— 时钟源选择 + 起振失败出口
 *
 * 蓝本：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/peripherals.c
 * 原始位置：app/Mcu/8051u/Src/peripherals.c 的「时钟：外部 40MHz 晶振」小节
 *           （git show 416657c:app/Mcu/8051u/Src/peripherals.c）
 * 寄存器依据：/home/Sighthesia/Downloads/Firefox/Ai8051U.pdf（手册 §6.3）
 *
 * 职责：唯一拥有 `esc_clock_fault` 这份状态的地方。搬进来之前它是
 * peripherals.c 的 file-static；拆分后它在本文件定义一次，编排层
 * （board_init.c）通过 peripherals.h 里已有的 `escClockFaultPending()`
 * 读它 —— 没有变成两份状态，判据也没有被复制。
 *
 * ⚠ 为什么 `escClockFaultBlink()` 也归本文件而不是 board_gpio.c：
 *   它是「晶振没起振」这条决策的**终点**（不切回 IRC、功率级永不放行、
 *   P4.1 打两短一长故障码）。三件事是同一条策略，分开放会让读者必须跨
 *   三个文件才能确认「没起振会怎样」。它确实要把 P4.1 当普通 GPIO 用，
 *   但那只是这段策略的最后一行动作。
 *
 * ⚠ `escClockFaultBlink()` 用 halDelayMs()，而 halDelayMs 依赖 TMR3
 *   （board_timers.c 的定时器组）。所以它必须排在 initCorePeripherals()
 *   的定时器之后调用 —— 这条顺序由 tools/verify-board-init-order.py 钉住。
 */
#include "peripherals.h"
#include "targets.h"

/* 1 = 时钟源没起振。见 targets.h 的 ESC_CLOCK_SOURCE 段落：没有运行期
 * fallback 是刻意的，因为所有时基常数都是编译期按 CPU_FREQUENCY_MHZ 算死的。 */
static uint8_t esc_clock_fault = 0;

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
     *   P3 口的逐位配置全部交给 GPIO_Init()（board_gpio.c）/
     *   driverDisable()（board_protection.c）。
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

uint8_t escClockFaultPending(void)
{
    return esc_clock_fault;
}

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