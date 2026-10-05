/*
 * board_protection.c —— 栅极驱动硬保护 / 看门狗 / 复位原因 / 软件复位
 *
 * 蓝本：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/peripherals.c
 * 原始位置：app/Mcu/8051u/Src/peripherals.c 顶部的「栅极驱动故障锁存」
 *           与「栅极驱动硬保护」小节
 *           （git show 416657c:app/Mcu/8051u/Src/peripherals.c）
 * 寄存器依据：手册 §8（WDT_CONTR）、§17/§21（IAP_CONTR 复位）
 *
 * 职责：唯一拥有下面这两份状态的地方
 *   · driver_fault_latched  —— nFAULT 锁存
 *   · power_stage_enable    —— 运行期功率级开关
 *   · reset_cause_wdt_flag  —— 复位原因采样
 *
 * ⚠ **这是全工程唯一能把三相桥放行的代码。** driverEnable() / driverFaultPresent()
 *   的判据由 tools/verify-board-init-order.py 钉住（后者额外钉住
 *   `escPowerStageEnabled() && !driverFaultPresent()` 这个双项条件，
 *   任何一项被拿掉门禁都会失败）。driverFaultPresent() 自身**不是纯读**：
 *   读到低就立刻 allOff() → driverDisable() → 置锁存位，并且此后永远返回 1。
 *   锁存后不自动重启 —— 理由见下面的 driver_fault_latched 注释。
 *
 * ⚠ initAfterJump() 在这里而不是 board_clock.c：它是复位边界的入口，
 *   而它唯一的工作就是把 WDT_FLAG 采下来（必须在任何 WDT_CONTR 写入之前）。
 *   它同时设置 IAP_TPS；本工程没有 bootloader，只是把 IAP 的等待周期设对。
 *
 * ⚠ escSoftwareReset() 是 targets.h 里 NVIC_SystemReset() 的真实实现：
 *   STC 没有 NVIC，用 IAP_CONTR.SWRST（**SWBS 必须为 0**，否则复位进
 *   ISP 下载模式，串口就永远只有 BSL 的握手、没有固件输出）。
 */
#include "peripherals.h"
#include "targets.h"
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
 * 见 board_init.c 里 initCorePeripherals() 末尾的注释：写成
 * `if (宏 && …)` 会被判成死代码。 */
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
     *   GPIO_Init()（board_gpio.c）里已经这么配了。 */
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

uint8_t escPowerStageEnabled(void)
{
    return power_stage_enable;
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
 * ⚠ 必须在这里采（IWDG_Init() 是全工程第一处写 WDT_CONTR，且它现在就在
 *   本文件的下方），晚一步就被 `WDT_CONTR &= ~0x07` 之后的 `|= PS` 覆盖掉，
 *   读到的永远是假值。initAfterJump() 之前没有任何代码写 WDT_CONTR。
 * ------------------------------------------------------------------ */
static uint8_t reset_cause_wdt_flag;

uint8_t escResetCauseWdtFlag(void)
{
    return reset_cause_wdt_flag;
}

/* 上游 main() 在 initCorePeripherals() 前后都调它。
 * 本工程没有 bootloader，也就没有「跳转到 app 后重置 SFR」的需要，
 * 只把 IAP 的等待周期设对（万一将来有人用 IAP 也不会写坏 flash）。 */
void initAfterJump(void)
{
    IAP_TPS = (uint8_t)CPU_FREQUENCY_MHZ;
    reset_cause_wdt_flag = (uint8_t)WDT_FLAG;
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
     * configSystemClock()（board_clock.c）之前就走到这里。 */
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