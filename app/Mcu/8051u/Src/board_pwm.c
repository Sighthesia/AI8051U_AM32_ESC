/*
 * board_pwm.c —— PWMA 配置 + PWM 寄存器访问器
 *
 * 蓝本：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/peripherals.c
 * 寄存器依据：手册 §27.9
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
 *   两者语义不同、不可混用。
 *
 * ⚠ 本文件的 GPIO 只负责 P0.0..P0.5 六路栅极输出的推挽 + 快驱动；
 *   整口 / 逐位的其它引脚配置在 board_gpio.c。
 */
#include "peripherals.h"
#include "targets.h"

/* ================================================================== *
 * 高级 PWM（PWMA）—— 三相互补栅极驱动
 * ================================================================== */
void PWMA_Init(void)
{
#if ESC_DEBUG_UART_ENABLE && !ESC_POWER_BRINGUP_ENABLE
    /* Service images do not run the motor-control PWM peripheral. */
    return;
#else
    PWM_TypeDef *PWMA = PWMA_ADDRESS;

    /* Clear the six gate-drive output latches before switching GPIO mode.
     * Keep P0.6/P0.7 intact: P0.6 is the current ADC input on this board. */
    P0 &= 0xC0;

    /* 六路栅极输出 P0.0..P0.5：推挽 + 快驱动（高速边沿，减小开关损耗）。 */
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

    /* Keep every channel disabled until the first explicit commutation.
     * The previous 0x55/0x05 state armed all six channel enables during
     * initialization, even though CCR was zero.  With DRV8320 in 6x PWM
     * mode, an all-disabled state is the unambiguous Hi-Z startup state. */
    PWMA->CCR1H = 0x00;
    PWMA->CCR1L = 0x00;
    PWMA->CCR2H = 0x00;
    PWMA->CCR2L = 0x00;
    PWMA->CCR3H = 0x00;
    PWMA->CCR3L = 0x00;
    PWMA->CCER1 = 0x00;
    PWMA->CCER2 = 0x00;

    /* 手册 §27.9.34：BKR = 0x88 → MOE=1（主输出使能）+ OSSI=1，
     * BKE=0（不用刹车输入，板上没接）、LOCK=00、OSSR=0。 */
    PWMA->BKR = 0x88;

    /* 手册 §27.9.5：CR1 = 0x81 → ARPE=1（ARR 预装载）+ CEN=1（启动计数器），
     * CMS=00 边沿对齐、DIR=0 向上计数、UDIS=0（允许更新事件）。 */
    PWMA->CR1 = 0x81;

    /* 手册 §27.9.6：CR2 = 0x21
     *   b0 CCPC = 1 → CCnE/CCnNE/CCnP/CCnNP/OCnM 变成预装载，
     *                  **只在 COM 事件（EGR.COMG，即 EGR=0x20）时才生效**
     *   b6:b4 MMS = 010 → 更新事件作为 TRGO（可触发 ADC，Task 3 接线）
     * ⚠ 这就是 phaseouts.c 每次换相后必须写 EGR = 0x20 的原因。 */
    PWMA->CR2 = 0x21;

    PWMA->EGR = 0x01;                /* UG：装载 ARR/CCR 影子并清计数器 */
    PWMA_ENO = 0x3F;                 /* 手册 §27.9.3：ENO1P..ENO3N 六路全使能 */
#endif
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
}

void SET_AUTO_RELOAD_PWM(uint16_t relval)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->ARRH = (uint8_t)(relval >> 8);
    PWMA->ARRL = (uint8_t)(relval & 0xFF);
}

void SET_DUTY_CYCLE_ALL(uint16_t newdc)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCR1H = PWMA->CCR2H = PWMA->CCR3H = (uint8_t)(newdc >> 8);
    PWMA->CCR1L = PWMA->CCR2L = PWMA->CCR3L = (uint8_t)(newdc & 0xFF);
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

#if ESC_POWER_BRINGUP_ENABLE
/* 诊断自检：当前 CCER 里到底使能了几个「低边返回相」。
 *
 * 6x PWM 模式下 6x 换相的每一步都必须让**恰好一个**低边返回相导通
 * （上游 comStep 的 phaseBLOW/phaseALOW/phaseCLOW 组合），否则相线没有
 * 回路、电机不产生任何转矩。
 *
 * 低边使能位是 CCnNE：CCER1.b2(CC1NE) / CCER1.b6(CC2NE) / CCER2.b2(CC3NE)。
 * 极性位 CCnNP（CCER1.b3 / CCER1.b7 / CCER2.b3）**不使能输出**，写错它该相
 * 仍然悬空 —— 历史字码 0x81/0x80/0x08 恰好置的是 NP 而不是 NE，见
 * docs/bringup/power-bringup.md 的「低边使能自检」。
 *
 * 仅 power-bringup 编译，production 映像逐字节不变。 */
uint8_t escPhaseLowEnableCount(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    uint8_t count = 0U;
    if(PWMA->CCER1 & 0x04U) count++;   /* CC1NE：A 相低边 */
    if(PWMA->CCER1 & 0x40U) count++;   /* CC2NE：B 相低边 */
    if(PWMA->CCER2 & 0x04U) count++;   /* CC3NE：C 相低边 */
    return count;
}
#endif
