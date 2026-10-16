/*
 * board_gpio.c —— 整口/逐位引脚配置（阶段 2：GPIO_Init）
 *
 * 蓝本：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/peripherals.c
 * 寄存器依据：手册 §13.1
 *
 * 职责：GPIO_Init() —— 整口扫一遍再逐位覆写。**P1.6/P1.7 的口模式
 * （高阻 RX + 推挽 TX + 快速 + 强驱动）在这一段**。
 * 上电阶段信标与示波器心跳（escBringupBeacon / escHeartbeatInit）在
 * Task 6（诊断镜像）落地，本阶段出厂固件不需要它们。
 *
 * ⚠ 脚与其它模块的分工（别在这里「顺手统一」）：
 *   ENABLE=P3.5 只配**模式**，电平由 board_protection.c 的 driverDisable()
 *     负责（initCorePeripherals 在 GPIO_Init 之后又调了一次）。
 *   nFAULT=P3.3 配高阻 + 施密特 + 数字输入（开漏 + R16 10k 上拉）。
 *   BEMF P4.4/P4.5/P4.6/P5.0/P5.1 配成模拟输入由 board_compare.c 负责，
 *     因为它们是**比较器**的输入而不是普通 GPIO；P4.1 的比较器输出路由同理。
 *   PWM 六路 P0.0..P0.5 的推挽 + 快驱动由 board_pwm.c 负责。
 *   P3.0/P3.1 交还 ISP，固件不碰。
 */
#include "peripherals.h"
#include "targets.h"

/* ================================================================== *
 * GPIO
 * ================================================================== */

void GPIO_Init(void)
{
    /* 整口先 IN_REST（施密特 + 数字输入开），再整口 Out_REST。
     * 逐位配置随后覆盖。 */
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

    /* 栅极驱动 ENABLE = P3.5：推挽 + 快驱动。这里只配模式，电平由
     * driverDisable()（board_protection.c）负责（initCorePeripherals
     * 在 GPIO_Init 之后又调了一次 driverDisable）。 */
    gpio_mode_set(DRIVER_ENABLE_PORT, DRIVER_ENABLE_MODE_PIN, GPIO_Mode_Out_PP);
    gpio_mode_set(DRIVER_ENABLE_PORT, DRIVER_ENABLE_MODE_PIN, GPIO_Mode_Out_FAST);

    /* nFAULT = P3.3：高阻输入 + 外部 R16(10k)上拉到 5V。
     * 必须开施密特与数字输入缓冲（开漏 + 长走线），内部上拉与下拉都关掉：
     * 唯一的上拉是硬件 R16，固件不提供第二个上拉源。
     * 寄存器：P3M1|=0x08,P3M0&=~0x08（高阻）；P3NCS&=~0x08（施密特开）；
     * P3IE|=0x08（数字缓冲开）；P3PU&=~0x08（内部上拉关）；
     * P3PD&=~0x08（内部下拉关）。P3SR/P3DR 只影响输出，本脚是输入，
     * 整口 Out_REST 留下的值对本脚无意义。P3.3 永不配推挽/开漏输出，
     * 全工程无任何写 P33 的路径（2026-10-11 审计结论，见
     * docs/port/am32-deviation-matrix.md N1）。 */
    gpio_mode_set(DRIVER_FAULT_PORT, DRIVER_FAULT_MODE_PIN, GPIO_Mode_IN_FLOATING);
    P3_ST_ENABLE(DRIVER_FAULT_MODE_PIN);
    P3_DIGIT_IN_ENABLE(DRIVER_FAULT_MODE_PIN);
    P3_PULL_UP_DISABLE(DRIVER_FAULT_MODE_PIN);
    P3_PULL_DOWN_DISABLE(DRIVER_FAULT_MODE_PIN);

    /* ADC 输入：P0.6（电流）、P1.0（母线）。手册 §21.1.1 要求高阻输入
     * 且关掉数字输入缓冲（否则引脚自身的数字门限会在模拟量上吃电流）。 */
#if !ESC_MINIMAL_ENGINE
    gpio_mode_set(CURRENT_ADC_PORT, CURRENT_ADC_MODE_PIN, GPIO_Mode_AIN);
    gpio_mode_set(VOLTAGE_ADC_PORT, VOLTAGE_ADC_MODE_PIN, GPIO_Mode_AIN);
#endif

    /* ⚠⚠⚠ P1.7（UART1 TX）必须推挽 + **快速 + 强驱动**；
     * P1.6（RX）必须高阻输入且上下拉全关。三项缺一不可：
     *
     * ① 准双向口的高电平靠内部弱上拉（约 4K@5V）实现，源电流很小；
     *    而 P1.7 要经 R2 33Ω 驱动控制总线，高电平抬不起来，主机看到
     *    0xFF/0x3F 这类非法位模式 —— 与「波特率不对」的假象几乎一样，
     *    但根因完全不同，别去查波特率。
     * ② P1SR/P1DR 的复位值都是 1111,1111，而 0 才是「快速/增强驱动」。
     *    只改 P1M1/P1M0 的话口仍停在 SPEED_LOW + DRIVE_MEDIUM。
     *    ⚠ P1SR/P1DR 是 0x7EFE.. 扩展 SFR，不开 EAXFR 会被硬件静默丢弃
     *    且不报错；此处依赖 configSystemClock() 已经 P_SW2 = 0x80。
     * ③ P1.6 用准双向口会给共享总线加一个约 4K 上拉到 5V 并与对端对抗。
     *
     * 推挽在共用总线上是安全的：两片 MCU 的 TX 各经一颗 BAT54 二极管或
     * 到总线，二极管互相隔离；空闲 UART TX 停在高电平，推挽只是强高。 */
#if !ESC_MINIMAL_ENGINE
    P1_MODE_IN_HIZ(GPIO_ModePin_6);
    P1_PULL_UP_DISABLE(GPIO_ModePin_6);
    P1_PULL_DOWN_DISABLE(GPIO_ModePin_6);
    P1_MODE_OUT_PP(GPIO_ModePin_7);
    P1_SPEED_HIGH(GPIO_ModePin_7);
    P1_DRIVE_HIGH(GPIO_ModePin_7);
#endif

    /* 再确认一次 ENABLE 为低（上面整口 Out_REST 之后引脚是准双向态）。 */
    DRIVER_ENABLE_PIN = 0;
}
