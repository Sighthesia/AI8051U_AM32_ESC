/*
 * phaseouts.c —— 六步换相的相输出
 *
 * 参考实现：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/phaseouts.c
 * 上游蓝本  ：docs/ref/AM32/Mcu/g431/Src/phaseouts.c（comStep 是 1 基 switch）
 * 寄存器依据：手册 §27.9
 *
 * ==================================================================== *
 *  CCER 位定义（手册 §27.9.17 / §27.9.18）—— 所有字码的依据
 *
 *    CCER1: B7=CC2NP B6=CC2NE B5=CC2P B4=CC2E
 *           B3=CC1NP B2=CC1NE B1=CC1P B0=CC1E
 *    CCER2: B7=CC4NP B6=CC4NE B5=CC4P B4=CC4E
 *           B3=CC3NP B2=CC3NE B1=CC3P B0=CC3E
 *
 *  BKR = 0x88（MOE=1, OSSI=1, OSSR=0）时各组合的实际效果：
 *
 *    CCnE CCnNE | OCn（高边）        | OCnN（低边）
 *      1     0  | OCnREF（PWM 斩波） | 常关
 *      0     1  | 常关               | OCnREF（PWM 斩波）
 *      1     1  | OCnREF 互补 PWM    | ~OCnREF 互补 PWM（带死区）
 *      0     0  | 禁用（该相悬空）   | 禁用（该相悬空）
 *
 *  DRV8320 走 6-PWM 模式：INHx=OCx、INLx=OCxN。
 * ==================================================================== *
 *
 * ⚠ 每次改完 CCER 必须写 EGR = 0x20。
 *
 *   0x20 = EGR.b5 = **COMG**（捕获/比较控制更新）。而 PWMA_Init() 里
 *   CR2.CCPC = 1，正是把这些位变成预装载。
 *   所以「换了 CCER 却不发 COM 事件」= 新使能位不生效。
 *   换相路径用 0x20（COMG）；generatePwmTimerEvent() 用 0x01（UG）——
 *   两者语义不同，不可混用。本文件只许出现 0x20。
 *
 * 归属：硬件层。
 */
#include "phaseouts.h"
#include "peripherals.h"
#include "main.h"
#include "targets.h"
#include "common.h"

/* 互补斩波选择。AM32 运行期由 temp_comp_pwm（main.c，Task 4）按
 * brake_on_zero_throttle 在 0（单边斩波）与 1（互补斩波）之间切；
 * The runtime value is owned by AM32 main.c and updated by the
 * zero-throttle brake state machine. */
#define phase_comp_pwm temp_comp_pwm

/* 上游 main.c 的 step 是 1 基。映射见
 * docs/ref/AM32/Mcu/g431/Src/phaseouts.c 的 comStep()：
 *   1 A-B  2 C-B  3 C-A  4 B-A  5 B-C  6 A-C                     */
void comStep(int newStep)
{
    switch (newStep) {
    case 1: phaseAB(); break;   /* A-B */
    case 2: phaseCB(); break;   /* C-B */
    case 3: phaseCA(); break;   /* C-A */
    case 4: phaseBA(); break;   /* B-A */
    case 5: phaseBC(); break;   /* B-C */
    case 6: phaseAC(); break;   /* A-C */
    default: break;
    }
}

/* ------------------------------------------------------------------ *
 * 六个换相步（字码与参考移植一致；CMPEXCFG 选浮空相的 BEMF）
 * ------------------------------------------------------------------ */

/* step 1：A 高边斩波，B 悬空，监视 BEMF(C) */
void phaseAB(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCER1 = phase_comp_pwm ? 0x85 : 0x81;
    PWMA->CCER2 = 0x00;
    PWMA->EGR   = 0x20;         /* COMG：让上面两个使能位立即生效 */
    CMPEXCFG   = PHASE_C_COMP;  /* 浮空相是 C，监视 C 的 BEMF */
}

/* step 2：C 高边斩波，B 悬空，监视 BEMF(A) */
void phaseCB(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCER2 = phase_comp_pwm ? 0x05 : 0x01;
    PWMA->CCER1 = 0x80;
    PWMA->EGR   = 0x20;
    CMPEXCFG   = PHASE_A_COMP;
}

/* step 3：C 高边斩波，B 悬空，监视 BEMF(B) */
void phaseCA(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCER2 = phase_comp_pwm ? 0x05 : 0x01;
    PWMA->CCER1 = 0x08;
    PWMA->EGR   = 0x20;
    CMPEXCFG   = PHASE_B_COMP;
}

/* step 4：B 高边斩波，C 悬空，监视 BEMF(C) */
void phaseBA(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCER1 = phase_comp_pwm ? 0x58 : 0x18;
    PWMA->CCER2 = 0x00;
    PWMA->EGR   = 0x20;
    CMPEXCFG   = PHASE_C_COMP;
}

/* step 5：B 高边斩波，A 悬空，监视 BEMF(A) */
void phaseBC(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCER1 = phase_comp_pwm ? 0x50 : 0x10;
    PWMA->CCER2 = 0x08;
    PWMA->EGR   = 0x20;
    CMPEXCFG   = PHASE_A_COMP;
}

/* step 6：A 高边斩波，B 悬空，监视 BEMF(B) */
void phaseAC(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCER1 = phase_comp_pwm ? 0x05 : 0x01;
    PWMA->CCER2 = 0x08;
    PWMA->EGR   = 0x20;
    CMPEXCFG   = PHASE_B_COMP;
}

/* ------------------------------------------------------------------ *
 * 非换相状态
 * ------------------------------------------------------------------ */

/* 三相全悬空（滑行 / 上电初始 / 故障）。所有失效路径的统一关断入口：
 * 关 PWM 输出、清换相使能，并经保护层把 ENABLE 拉低。 */
void allOff(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    DISABLE_COM_TIMER_INT();
    TF0 = 0;
    PWMA->CCER1 = 0x00;
    PWMA->CCER2 = 0x00;
    PWMA->EGR   = 0x20;
    escSetPowerStageEnable(0);
}

/* ⚠ 本拓扑下 0x88/0x08 的实际效果是三相全悬空（滑行），不是下管短接制动：
 * CCnNE=1 时 OCnN 恒等于 OCnREF（PWM 波形），要让它恒高只能把 CCR 顶到
 * ARR —— 而主循环每周期都会 SET_DUTY_CYCLE_ALL(duty_cycle) 改回去。
 * 上板后如果 brake_on_zero_throttle 不工作，先查这里（Task 4 对照）。 */
void fullBrake(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCER1 = 0x88;
    PWMA->CCER2 = 0x08;
    PWMA->EGR   = 0x20;
}

/* stepper_sine 用：三相全斩波 */
void allpwm(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCER1 = phase_comp_pwm ? 0x55 : 0x11;
    PWMA->CCER2 = phase_comp_pwm ? 0x05 : 0x01;
    PWMA->EGR   = 0x20;
}

/* A + C 斩波（B 悬空）—— 上游的 brushed 直行 */
void twoChannelForward(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCER1 = phase_comp_pwm ? 0x85 : 0x81;
    PWMA->CCER2 = phase_comp_pwm ? 0x05 : 0x01;
    PWMA->EGR   = 0x20;
}

/* B 斩波（A、C 悬空）—— 上游的 brushed 倒车 */
void twoChannelReverse(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCER1 = phase_comp_pwm ? 0x58 : 0x18;
    PWMA->CCER2 = 0x08;
    PWMA->EGR   = 0x20;
}

/* 比例制动：三相下边按 duty 斩波、上边关断。 */
void proportionalBrake(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCER1 = 0xCC;
    PWMA->CCER2 = 0x0C;
    PWMA->EGR   = 0x20;
}
