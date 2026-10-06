/*
 * board_protection.c —— 栅极驱动硬保护 / 看门狗 / 复位原因 / 软件复位
 *
 * 蓝本：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/peripherals.c
 * 寄存器依据：手册 §8（WDT_CONTR）、§17/§21（IAP_CONTR 复位）
 *
 * 职责：唯一拥有下面这三份状态的地方
 *   · driver_fault_latched  —— nFAULT 锁存
 *   · power_stage_enable    —— 运行期功率级开关
 *   · reset_cause_wdt_flag  —— 复位原因采样
 *
 * ⚠ **这是全工程唯一能把三相桥放行的代码。** driverEnable() /
 *   driverFaultPresent() 的判据由 tools/verify-board-init-order.py 钉住
 *   （`escPowerStageEnabled() && !driverFaultPresent()` 双项条件，
 *   任何一项被拿掉门禁都会失败）。driverFaultPresent() 自身**不是纯读**：
 *   读到低就立刻 allOff() → driverDisable() → 置锁存位，并且此后永远返回 1。
 *   锁存后不自动重启：nFAULT 可能来自过流/过温/欠压/栅极欠压，
 *   都不是「再等一会儿就好」的瞬态，宁可锁死也不能反复拉满电流。
 *
 * ⚠ initAfterJump() 在这里而不是 board_clock.c：它是复位边界的入口，
 *   而它唯一的工作就是把 WDT_FLAG 采下来（必须在任何 WDT_CONTR 写入之前）。
 *
 * ⚠ escSoftwareReset() 是 targets.h 里 NVIC_SystemReset() 的真实实现：
 *   STC 没有 NVIC，用 IAP_CONTR.SWRST（**SWBS 必须为 0**，否则复位进
 *   ISP 下载模式，串口就永远只有 BSL 的握手、没有固件输出）。
 */
#include "peripherals.h"
#include "targets.h"
#include "phaseouts.h"

/* 栅极驱动故障锁存。1 = 已因 nFAULT 拉低而永久关断，不再自动重启。 */
static uint8_t driver_fault_latched = 0;

/* 编译期默认值 ESC_POWER_STAGE_ENABLE（=0）落到运行期变量。
 * 见 board_init.c 末尾的注释：写成 `if (宏 && …)` 会被判成死代码。 */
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

uint8_t driverEnable(void)
{
    if (driver_fault_latched || driverFaultPresent()) {
        return 0;               /* 锁死后不接受任何重新使能请求 */
    }
    DRIVER_ENABLE_PIN = (DRIVER_ENABLE_ACTIVE ? DRIVER_ENABLE_LEVEL : (1 - DRIVER_ENABLE_LEVEL));
    if (driver_fault_latched || driverFaultPresent() ||
        DRIVER_ENABLE_PIN != (DRIVER_ENABLE_ACTIVE ? DRIVER_ENABLE_LEVEL : (1 - DRIVER_ENABLE_LEVEL))) {
        driverDisable();
        return 0;
    }
    return 1;
}

uint8_t driverFaultLatched(void)
{
    return driver_fault_latched;
}

void escDriverFaultHalt(void)
{
    EA = 0;
    EN_WDT = 0;
    driverDisable();
    for (;;) {
        ;
    }
}

uint8_t driverFaultPresent(void)
{
    /* nFAULT 低有效。DRV8320 的 nFAULT 是开漏 + R16(10k) 上拉到 5V，
     * 所以 P3.3 平时读到 1，故障时读到 0。
     * ⚠ P3.3 必须配成数字输入（施密特 + 数字缓冲开），见 GPIO_Init()。 */
    if (driver_fault_latched) {
        return 1;
    }
    if (DRIVER_FAULT_PIN == DRIVER_FAULT_ACTIVE) {
        driver_fault_latched = 1;
        allOff();                     /* 先断 PWM，再断使能 */
        driverDisable();
        return 1;
    }
    return 0;
}

uint8_t escPowerStageEnabled(void)
{
    return power_stage_enable;
}

uint8_t escSetPowerStageEnable(uint8_t enable)
{
    if (!enable) {
        power_stage_enable = 0;
        driverDisable();
        return 1;
    }

    /* Runtime arming may request enable, but never overrides either the
     * latched fault or the live active-low nFAULT input. */
    if (driver_fault_latched || driverFaultPresent()) {
        power_stage_enable = 0;
        driverDisable();
        return 0;
    }
    if (!driverEnable()) {
        power_stage_enable = 0;
        driverDisable();
        return 0;
    }
    power_stage_enable = 1;
    return 1;
}

/* ------------------------------------------------------------------ *
 * 复位原因标志（必须在任何 WDT_CONTR 写入之前采样）
 *
 * WDT_FLAG = WDT_CONTR.7，只读。手册语义：
 *   · 看门狗溢出复位 / 上电复位 → 该位为 1
 *   · 软件复位（IAP_CONTR.SWRST） → 该位被清 0
 * 于是它一次就分开了「软件复位」与「看门狗复位」。
 *
 * ⚠ 必须在 initAfterJump() 里采（IWDG_Init() 是全工程第一处写 WDT_CONTR，
 *   就在本文件的下方），晚一步读到的就是假值。initAfterJump() 之前没有
 *   任何代码写 WDT_CONTR。
 * ------------------------------------------------------------------ */
static uint8_t reset_cause_wdt_flag;

uint8_t escResetCauseWdtFlag(void)
{
    return reset_cause_wdt_flag;
}

/* 本工程没有 bootloader，也就没有「跳转到 app 后重置 SFR」的需要，
 * 只把 IAP 的等待周期设对（万一将来有人用 IAP 也不会写坏 flash）。
 * Task 4 在 AM32 启动链里调它（initCorePeripherals 前后各一次）。 */
void initAfterJump(void)
{
    IAP_TPS = (uint8_t)CPU_FREQUENCY_MHZ;
    reset_cause_wdt_flag = (uint8_t)WDT_FLAG;
    driverDisable();
}

void escSoftwareReset(void)
{
    /* 先关总中断：复位指令本身是几条机器周期，期间若有 ISR 进来
     * 可能把 P_SW2 / 看门狗状态搅乱。 */
    EA = 0;

    /* IAP_CONTR bit5 = SWRST，bit6 = SWBS。
     * SWBS 保持 0 → 复位后从用户程序启动；置 1 会复位进 ISP 下载模式，
     * 那样串口就永远只有 BSL 的握手、没有固件输出了。
     *
     * IAP_CONTR 是普通 SFR（0xC7），不受 EAXFR 影响。这里仍然显式打开，
     * 避免调用点在 configSystemClock() 之前就走到这里。 */
    EAXFR = 1;
    IAP_CONTR = 0x20;               /* SWRST = 1, SWBS = 0 */

    /* 理论上到不了这里。若硬件/手册有出入，也不要静默卡死：
     * 故意不复位回去，停在这里等看门狗兜底（EA=0 且不喂狗，
     * 溢出后必然复位）。
     * ⚠ 本阶段 ESC_WATCHDOG_ENABLE = 0（没有喂狗点），这条兜底只在
     *   Task 4 装上看门狗后生效；此前停在这里就是停机，需断电重启。 */
    for (;;) {
        ;
    }
}

/* 看门狗
 * 手册 §8：WDT_CONTR[2:0] 是预分频，溢出时间 = 12*32768*2*(PS+1)/SYSclk。
 * ESC_WATCHDOG_PS=7 → 40MHz 下约 157ms。
 * ⚠ 本阶段默认关闭（ESC_WATCHDOG_ENABLE = 0）：喂狗点在 Task 4 的
 *   AM32 主循环与长延时里，此前装上就是复位循环。 */
void IWDG_Init(void)
{
    WDT_CONTR &= (unsigned char)~0x07;
    WDT_CONTR |= (unsigned char)(ESC_WATCHDOG_PS & 0x07);
    IDL_WDT = 0;      /* IDLE 模式下继续计数 */
    EN_WDT  = 1;
    CLR_WDT = 1;
}
