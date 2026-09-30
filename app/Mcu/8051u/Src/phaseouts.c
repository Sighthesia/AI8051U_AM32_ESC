/*
 * phaseouts.c —— 六步换相的相输出
 *
 * 参考实现：docs/ref/Icey7122_AM32_AI8051U/.../Mcu/8051u/Src/phaseouts.c
 * 寄存器依据：/home/Sighthesia/Downloads/Firefox/Ai8051U.pdf 手册 §27.9
 * 上游蓝本  ：docs/ref/AM32/Mcu/g431/Src/phaseouts.c（comStep 是 1 基 switch）
 *
 * ==================================================================== *
 *  CCER 位定义（手册 §27.9.17 / §27.9.18）—— 所有字码的依据
 *
 *    CCER1: B7=CC2NP B6=CC2NE B5=CC2P B4=CC2E
 *           B3=CC1NP B2=CC1NE B1=CC1P B0=CC1E
 *    CCER2: B7=CC4NP B6=CC4NE B5=CC4P B4=CC4E
 *           B3=CC3NP B2=CC3NE B1=CC3P B0=CC3E
 *
 *  BKR = 0x88（MOE=1, OSSI=1, OSSR=0）时各组合的实际效果（手册 §27.9.17 末表）：
 *
 *    CCnE CCnNE | OCn（高边）        | OCnN（低边）
 *      1     0  | OCnREF（PWM 斩波） | 常关
 *      0     1  | 常关               | OCnREF（PWM 斩波）
 *      1     1  | OCnREF 互补 PWM    | ~OCnREF 互补 PWM（带死区）
 *      0     0  | 禁用（该相悬空）   | 禁用（该相悬空）
 *
 *  DRV8320 走 6-PWM 模式：INHx=OCx、INLx=OCxN。
 *  「下管常通」在这个拓扑上**不可达** —— 只要 CCnNE=1，OCnN 就跟随 OCnREF。
 *  这是本文件与上游 GD32/STM32 版最本质的差别。
 * ==================================================================== *
 *
 * ⚠ 每次改完 CCER 必须写 EGR = 0x20。
 *
 *   0x20 = EGR.b5 = **COMG**（捕获/比较控制更新）。手册 §27.9.12 原文：
 *     「COMGn：捕获/比较事件，产生控制更新。1：CCPC=1，允许更新 CCIE、CCINE、
 *       CCiP，CCiNP，OCiM 位。注：该位只对拥有互补输出的通道有效」
 *   而 PWMA_Init() 里 CR2.CCPC = 1，正是把这些位变成预装载。
 *   所以「换了 CCER 却不发 COM 事件」= 新使能位不生效。
 *
 *   设计书 §7 风险 3 把 Icey 的 0x20 记成「来源未查实」。查实了：
 *   它就是 COMG，是**必需**的，不是可疑值。
 *   换相路径用 0x20（COMG）；generatePwmTimerEvent() 用 0x01（UG，
 *   手册 §27.9.12「重新初始化计数器，并产生一个更新事件」）—— 两者语义不同，
 *   不要混用。
 *
 * 归属：代理 A（硬件层）。
 */
#include "phaseouts.h"
#include "peripherals.h"
#include "main.h"
#include "targets.h"

/* 换相拓扑判据与上游 Mcu/<各 target>/Src/phaseouts.c 同名同义：读运行期的
 * temp_comp_pwm，而不是开机一次性常量。零油门时 brake_on_zero_throttle
 * 会把它在 0（滑行/单边斩波）与 1（刹车/互补斩波）之间切
 * （app/Src/main.c:1465/1469），这个区分靠它。定义在 main.c（上游同）。 */
extern volatile uint8_t temp_comp_pwm;

/* 上游 main.c 的 step 是 1 基（`char step = 1;`，回绕到 6）。
 * 映射见 docs/ref/AM32/Mcu/g431/Src/phaseouts.c 的 comStep()：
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
 * 六个换相步
 *
 * 字码与 Icey 完全一致。差别是本文件补了 CMPEXCFG 的注释
 * （Icey 的注释把「B:LOW」写在下管关断的字码上，容易误读）。
 * ------------------------------------------------------------------ */

/* step 1：A 高边斩波，C 悬空，监视 BEMF(C)
 * CCER1 = 0x85 → CC2E=0,CC2NE=0（B 悬空）, CC1E=1,CC1NE=1（A 互补）
 *        0x81 → CC1NE=0（A 只切高边，不做回馈斩波）                  */
void phaseAB(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCER1 = temp_comp_pwm ? 0x85 : 0x81;
    PWMA->CCER2 = 0x00;
    PWMA->EGR   = 0x20;         /* COMG：让上面两个使能位立即生效 */
    CMPEXCFG   = PHASE_C_COMP;  /* 浮空相是 C，监视 C 的 BEMF */
}

/* step 2：C 高边斩波，A 悬空，监视 BEMF(A) */
void phaseCB(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCER2 = temp_comp_pwm ? 0x05 : 0x01;   /* CC3E=1(+CC3NE) → C 斩波 */
    PWMA->CCER1 = 0x80;                         /* CC2NP=1，其余 0 → B 悬空 */
    PWMA->EGR   = 0x20;
    CMPEXCFG   = PHASE_A_COMP;
}

/* step 3：C 高边斩波，B 悬空，监视 BEMF(B) */
void phaseCA(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCER2 = temp_comp_pwm ? 0x05 : 0x01;
    PWMA->CCER1 = 0x08;                         /* CC1NP=1，其余 0 → A 悬空 */
    PWMA->EGR   = 0x20;
    CMPEXCFG   = PHASE_B_COMP;
}

/* step 4：B 高边斩波，C 悬空，监视 BEMF(C) */
void phaseBA(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCER1 = temp_comp_pwm ? 0x58 : 0x18;   /* CC2E=1(+CC2NE) → B 斩波 */
    PWMA->CCER2 = 0x00;
    PWMA->EGR   = 0x20;
    CMPEXCFG   = PHASE_C_COMP;
}

/* step 5：B 高边斩波，A 悬空，监视 BEMF(A) */
void phaseBC(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCER1 = temp_comp_pwm ? 0x50 : 0x10;
    PWMA->CCER2 = 0x08;                         /* CC3NP=1，其余 0 → C 悬空 */
    PWMA->EGR   = 0x20;
    CMPEXCFG   = PHASE_A_COMP;
}

/* step 6：A 高边斩波，B 悬空，监视 BEMF(B) */
void phaseAC(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCER1 = temp_comp_pwm ? 0x05 : 0x01;
    PWMA->CCER2 = 0x08;
    PWMA->EGR   = 0x20;
    CMPEXCFG   = PHASE_B_COMP;
}

/* ------------------------------------------------------------------ *
 * 非换相状态
 * ------------------------------------------------------------------ */

/* 三相全悬空（滑行 / 上电初始 / 故障） */
void allOff(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCER1 = 0x00;
    PWMA->CCER2 = 0x00;
    PWMA->EGR   = 0x20;
}

/* ⚠⚠ 短接三相下管 —— **本拓扑做不到，别指望这个函数真的刹车**
 *
 * 上游（STM32/GD32）把下管当独立 GPIO 推挽输出，phaseALOW() 写
 * `LOW_BITREG_ON = PHASE_A_GPIO_LOW` 就能把下管常通。AM32 main.c 用
 * fullBrake() 做 brake_on_stop / brake_on_zero_throttle 的电制动。
 *
 * 本芯片做不到：CCnNE=1 时 OCnN 恒等于 OCnREF（PWM 波形），
 * 要让它恒高只能把 CCR 顶到 ARR —— 而 20kHz 循环每周期都会
 * SET_DUTY_CYCLE_ALL(duty_cycle) 把它改回去，制动维持不了一个周期。
 * MOE=0 那条路也不行：手册 §27.9.17 的表说明 MOE=0 时输出走
 * OSSI/OSSR 决定的**关断态**，不是 OISn 空闲电平。
 *
 * 0x88/0x08 的实际效果是：三相 CCnE=CCnNE=0 → **全部悬空（滑行）**。
 * Icey 的注释写「A:LOW B:LOW C:LOW」与字码不符 —— 它的注释是错的，
 * 字码是自洽的（悬空），只是语义和 AM32 的 fullBrake 不同。
 *
 * 上板后如果 brake_on_zero_throttle 不工作，就是这里。
 * 可选的解法（都需要改这个函数，都需要实测）：
 *   (a) 接受滑行，把 AM32 的 brake 相关参数关掉；
 *   (b) 用 DRV8320 的刹车输入：PWMA_ETRPS.BRKAPS = 01（比较器输出）
 *       + BKR.BKE=1，但比较器输出每个过零都跳变，不能直接当刹车源；
 *   (c) 在 board 上把 DRV8320 的 nSLEEP/EN 与 PWMFLT 重新布线，
 *       用 PWMA_ETRPS.BRKAPS = 00（P3.5）—— 但 P3.5 现在是 ENABLE。
 */
void fullBrake(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCER1 = 0x88;         /* 见上面的警告：实际是三相全悬空 */
    PWMA->CCER2 = 0x08;
    PWMA->EGR   = 0x20;
}

/* stepper_sine 用：三相全斩波
 * CCER1 = 0x55 → CH1、CH2 上下管都开；CCER2 = 0x05 → CH3 上下管都开
 *        0x11 / 0x01 → 只切高边（不做回馈斩波）                        */
void allpwm(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCER1 = temp_comp_pwm ? 0x55 : 0x11;
    PWMA->CCER2 = temp_comp_pwm ? 0x05 : 0x01;
    PWMA->EGR   = 0x20;
}

/* A + C 斩波（B 悬空）—— 上游的 brushed 直行 */
void twoChannelForward(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCER1 = temp_comp_pwm ? 0x85 : 0x81;
    PWMA->CCER2 = temp_comp_pwm ? 0x05 : 0x01;
    PWMA->EGR   = 0x20;
}

/* B 斩波（A、C 悬空）—— 上游的 brushed 倒车 */
void twoChannelReverse(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCER1 = temp_comp_pwm ? 0x58 : 0x18;
    PWMA->CCER2 = 0x08;
    PWMA->EGR   = 0x20;
}

/* 比例制动：三相**下边**按 duty 斩波、上边关断。
 * CCER1 = 0xCC → CC2E=0,CC2NE=1 + CC1E=0,CC1NE=1
 * CCER2 = 0x0C → CC3E=0,CC3NE=1
 * 这三个字码是本文件里唯一与 Icey 注释完全对得上的：
 * 「上管全关、下管轮流在制动(下边斩波)与滑行(全关)之间切换」。 */
void proportionalBrake(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    PWMA->CCER1 = 0xCC;
    PWMA->CCER2 = 0x0C;
    PWMA->EGR   = 0x20;
}
