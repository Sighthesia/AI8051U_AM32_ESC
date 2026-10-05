/*
 * board_pwm.c —— PWMA（PWMA 地址 0x7EFEC0）配置 + PWM 寄存器访问器
 *
 * 蓝本：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/peripherals.c
 * 原始位置：app/Mcu/8051u/Src/peripherals.c 的「高级 PWM（PWMA）」小节
 *           与末尾的「PWM 寄存器访问」小节
 *           （git show 416657c:app/Mcu/8051u/Src/peripherals.c）
 * 寄存器依据：手册 §27.9（寄存器表逐条标在下面）
 *
 * 职责：
 *   · PWMA_Init() —— 上电那一次的 PWMA 配置（引脚复用、死区、比较模式、
 *     CCER、BKR、CR1/CR2、一次 UG）。
 *   · generatePwmTimerEvent() / SET_*_PWM() / setPWMCompareN() —— 主循环
 *     与换相路径用的寄存器访问器。
 *
 * ⚠ 本文件与 phaseouts.c 的分工是**本工程最容易踩的一条**：
 *   这里（初始化路径）只发 **UG**（EGR = 0x01）；
 *   phaseouts.c 的每次换相必须发 **COMG**（EGR = 0x20），
 *   因为 CR2.CCPC = 1 把 CCER 变成了预装载，不发 COM 事件新使能位不生效。
 *   两者语义不同、不可混用。tools/verify-esc-build-contract.py 对这两个
 *   文件分别做 uniform-write 断言（0x01 全在本文件、0x20 全在 phaseouts.c），
 *   所以「混用」会被门禁挡住而不是静默改变三相桥的时序。
 *
 * ⚠ 本文件的 GPIO 只负责 P0.0..P0.5 六路栅极输出的推挽 + 快驱动；
 *   整口 / 逐位的其它引脚配置在 board_gpio.c。
 */
#include "peripherals.h"
#include "targets.h"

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