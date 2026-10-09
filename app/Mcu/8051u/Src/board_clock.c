/*
 * board_clock.c —— 时钟源选择 + 起振失败出口
 *
 * 蓝本：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/peripherals.c
 * 寄存器依据：STC AI8051U 系列数据手册（STC 官方发布，本文引作「手册 §x.y」）
 *
 * 职责：唯一拥有 `esc_clock_fault` 这份状态的地方。编排层（board_init.c）
 * 通过 peripherals.h 的 escClockFaultPending() 读它。
 *
 * ⚠ escClockFaultBlink() 也归本文件而不是 board_gpio.c：它是「时钟源没起振」
 *   这条决策的**终点**（不换源、功率级永不放行、P4.1 打两短一长故障码）。
 */
#include "peripherals.h"
#include "targets.h"

/* 1 = 时钟源没起振。见 targets.h 的 ESC_CLOCK_SOURCE 段落：没有运行期
 * fallback 是刻意的，因为所有时基常数都是编译期按 CPU_FREQUENCY_MHZ 算死的。 */
static uint8_t esc_clock_fault = 0;

/* ================================================================== *
 * 时钟：默认内部 IRC48M，外部晶振为编译期 opt-in
 * ================================================================== */

void configSystemClock(void)
{
    uint16_t guard;

    __disable_irq();

    P_SW2 = 0x80;           /* EAXFR = 1，打开 0x7E:xxxx 扩展 SFR */
    CKCON = 0x00;           /* 外部数据总线最快 */
    WTST   = 0x00;          /* 取指不等待，CPU 全速 */

#if ESC_CLOCK_SOURCE == ESC_CLOCK_IRC /* BISECT-6 TEMP: full switch with
         * Flash waits set before stepping up. Survives => WTST was the
         * killer and 48M IRC works; dark => switch itself kills. */
    /* 默认模式：内部 IRC48M（免晶振）。
     * CPU_FREQUENCY_MHZ 在 targets.h 里同步变成 48，所有时基常数随之正确。
     *
     * 严格按手册 §8.6.4 的四步序列，不多写寄存器：
     *   IRC48MCR=0x80 → 等稳定 → CLKDIV → CLKSEL
     * 刻意不碰 MCLKOCR（会无故打开 P4.7 主时钟输出）和 IRCBAND
     *（切换前系统时钟仍是 HIRC，此时改它的频段选择位是在全速
     * 运行的时钟上动源头，实测可致切换后失稳）。
     *
     * ⚠ 起振失败**不切换**（与下面晶振分支同契约）：CLKSEL 一个字
     * 不动 = 留在复位默认时钟，只是时基按 48M 算的 peripheral 会不准，
     * 但 CPU 活着并能打故障码。切到一个没起振的源上等于直接停机。 */
    IRC48MCR = 0x80;                 /* 使能 IRC48M */
    guard = 60000;
    while ((IRC48MCR & 0x01) == 0) { /* 等 IRC 稳定 */
        if (guard == 0) { break; }
        guard--;
    }
    if (guard != 0) {
        /* BISECT-6: give Flash wait clocks BEFORE stepping up to 48M.
         * WTST=0 is proven only at slow clocks; a 48M fetch with zero
         * wait crashes the CPU right after the switch (single blip
         * then dead). If this survives, WTST was the killer. */
        WTST     = 0x04;
        CLKDIV   = 0x00;
        CLKSEL   = 0x0C;             /* MCK2SEL=11 + MCKSEL=00 -> 内部 IRC48M */
        _nop_(); _nop_(); _nop_(); _nop_(); _nop_();
        esc_clock_fault = 0;
    } else {
        esc_clock_fault = 1;        /* CLKSEL 不动 = 留在复位默认时钟 */
    }
#else
    /* 编译期 opt-in：外部 40MHz 晶振（X1 -> XTALO/XTALI）。
     * XOSCCR 位定义见手册 §6.3.5：
     *   b7 ENXOSC=1  使能外部晶体振荡器
     *   b6 XITYPE=1  源是晶体（不是外部有源时钟信号）
     *   b5 GAIN=1    增益
     *   b4:b3 XCFILTER=00 → 晶体在 48M~24M 范围
     *   b0 XOSCST    只读，起振稳定标志
     *
     * ⚠⚠ 起振失败**不切**、留在复位默认的 IRC 上，并置故障标志：
     *     - 功率级永不放行（R17 下拉 + 从不拉高 P3.5），电机不可能转
     *     - P4.1 打可辨认的故障闪烁，和「正常运行」一眼能分开
     *   降级到 IRC48M 不是一个选项：40->48 是 +20%，而 PWM ARR、换相
     *   计时器分频、延时系数、波特率全是编译期按 CPU_FREQUENCY_MHZ 算死的，
     *   带着错的时基驱动三相桥是炸机。有晶振的板子就重新编译
     *   ESC_CLOCK_SOURCE = ESC_CLOCK_CRYSTAL，常数会同步跟上（40MHz）。 */
    XOSCCR = 0xC0;
    guard  = 60000;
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
     *   driverDisable()（board_protection.c）。 */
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
 * LED1 的实际接法是 P4.1 -> LED -> R25 -> GND（R25.2 在 GND 网络内），
 * 所以是**高电平点亮**：写 1 = 亮，写 0 = 灭。
 *
 * 两短一长的节奏：和正常运行时 LED 的表现完全不同，不会认错。
 */
void escClockFaultBlink(void)
{
    uint8_t i;

    gpio_mode_set(CMP_OUTPUT_PORT, CMP_OUTPUT_MODE_PIN, GPIO_Mode_Out_PP);

    while (1) {
        for (i = 0; i < 2; i++) {           /* 短闪 ×2 = 亮 */
            CMP_OUTPUT_PIN = 1;
            halDelayMs(120);
            CMP_OUTPUT_PIN = 0;
            halDelayMs(120);
        }
        CMP_OUTPUT_PIN = 1;                  /* 长闪 ×1 = 亮 720ms */
        halDelayMs(720);
        CMP_OUTPUT_PIN = 0;
        halDelayMs(360);
    }
}
