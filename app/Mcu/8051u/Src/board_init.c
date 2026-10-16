/*
 * board_init.c —— 板级初始化编排（线性、可读、有检查）
 *
 * 本文件**只**拥有 initCorePeripherals() / enableCorePeripherals() 两个函数
 * 以及它们的调用顺序。寄存器驱动按职责拆在六个模块里：
 *   board_clock.c       configSystemClock / escClockFaultPending /
 *                       escClockFaultBlink
 *   board_gpio.c        GPIO_Init（Task 6 加信标/心跳）
 *   board_compare.c     CMP_Init
 *   board_pwm.c         PWMA_Init + PWM 寄存器访问器
 *   board_timers.c      TMR0/TMR1/TMR4_Init、UN_TIM2_Init、UN_PWMB_Init
 *   board_protection.c  driverDisable / driverEnable / driverFaultPresent /
 *                       escSetPowerStageEnable / IWDG_Init / 软件复位
 *   phaseouts.c         六步换相输出 + allOff
 * 串口协议桩 escSerialInit() 在 app/Src/esc_serial.c（Task 1 的 no-op，
 * Task 5 替换成 9 字节收帧 + 地址命令实现，接口不变）。
 * 声明全部留在 app/Mcu/8051u/Inc/peripherals.h —— 实现怎么分文件
 * 对调用者不可见。
 *
 * 为什么值得单独抽一个文件：`initCorePeripherals()` 的语句顺序是这块板的
 * 上电安全契约，而顺序不是编译期属性 —— 对调两行，固件照样编过、照样零告警，
 * 但复位瞬间功率级的行为已经变了。把它线性摆出来，
 * 配 tools/verify-board-init-order.py 钉住顺序，这才有意义。
 *
 * ⚠ 顺序见 tools/verify-board-init-order.py 的模块 docstring，那里逐条写了
 *   每一环为什么是承重的。
 *
 *                adc.c / uart.c / stc8051u_it.c 由 Task 3 加入并接入
 *                既有安全顺序（ADC/UART1 在 escSerialInit 之前），
 *                不动既有顺序。
 */
#include "peripherals.h"
#include "targets.h"
#include "esc_serial.h"
#include "phaseouts.h"

void initCorePeripherals(void)
{
    /* ⚠ 第一条语句必须是 driverDisable()。
     *   网表：ENABLE_1 经 **R17(10k) 下拉到 GND**，DRV8320 的 EN 高有效。
     *   ⇒ 硬件已经保证复位瞬间驱动器是关断的，不依赖固件。
     *   固件的义务是尽早把 P3.5 从准双向口（内部弱上拉）切成推挽并输出低，
     *   把「固件没跑到」这段窗口压到最短。 */
    driverDisable();

    configSystemClock();
    GPIO_Init();
    driverDisable();            /* GPIO_Init() 整口重配后再确认一次 */

    /* ESC_BRINGUP_LED 打开时**推迟**比较器初始化：P4.1 要留给阶段信标，
     * 打完信标再由 main() 调 CMP_Init() 把 LED 交还比较器。
     * 推迟期间零交叉不工作，但 bring-up 阶段本来就不该让电机转。
     * （信标实现在 Task 6，本阶段该开关恒为 0。） */
#if !ESC_BRINGUP_LED
    CMP_Init();
#endif
    PWMA_Init();
    TMR0_Init();
    TMR1_Init();
    TMR4_Init();
    UN_TIM2_Init();
    UN_PWMB_Init();
    /* The minimal production engine has no ADC, UART, KISS, or watchdog
     * background path.  Diagnostic profiles retain the original services. */
#if !ESC_MINIMAL_ENGINE
    ADC_Init();
    UART1_Init();
    escSerialInit();

#if ESC_WATCHDOG_ENABLE
    IWDG_Init();
#endif
#endif

#if !ESC_MINIMAL_ENGINE
    __enable_irq();
#endif

    /* ⚠ 时钟故障闸门。escClockFaultBlink() 的闪烁要用 halDelayMs()，
     *   定时器必须先配好，所以闸门放在中断使能之后。
     *
     *   时钟没起振就绝不往下走：PWM ARR、换相计时器分频、延时系数、波特率
     *   全是编译期按 CPU_FREQUENCY_MHZ 算死的，时钟不稳的时候跑起来的
     *   一切时序都是错的。此时功率级还没使能（功率级 setter 还没被调用），
     *   R17 下拉把驱动器按住，所以停在这里电机状态是安全的 —— 不会转，
     *   也不会被误判成「固件没跑」。 */
    if (escClockFaultPending()) {
        escClockFaultBlink();        /* 不返回 */
    }

    /* 上电时驱动器保持关断，除非显式允许。
     * ESC_POWER_STAGE_ENABLE = 1 时也只有在 nFAULT 确认为高之后才请求使能，
     * 并由 board_protection.c 在成功后才提交运行期开关状态。
     *
     * ⚠ 判据用**运行期变量**而不是宏：写成
     *     if (ESC_POWER_STAGE_ENABLE && ...) escSetPowerStageEnable(1);
     *   宏是 0 时编译器会把整段判成死代码并报 warning C177: unreachable code，
     *   而那块代码恰恰是上电时唯一允许动功率级的地方，不该被优化掉。
     *   做成变量后，调试器或串口命令还能在运行期改主意，不必重烧。 */
#if !ESC_MINIMAL_ENGINE
    if (escPowerStageEnabled() && !driverFaultPresent()) {
        escSetPowerStageEnable(1);
    }
#endif
}

void enableCorePeripherals(void)
{
#if ESC_TMP_PROD_CONSOLE
    /* TEMPORARY diagnostic: P3.1 = 20kHz ISR occupancy envelope (set at ISR
     * entry, cleared at exit, so a preempting ISR extends the high time and the
     * duty cycle is the TOTAL control-chain CPU load). P3.0 is free for a
     * second probe if needed. */
    P31 = 0;
    P3_MODE_OUT_PP(GPIO_ModePin_1);
    P3_SPEED_HIGH(GPIO_ModePin_1);
    P3_DRIVE_HIGH(GPIO_ModePin_1);
#endif
    /* C251 没有 NVIC。总中断由 initCorePeripherals() 末尾开；
     * 这里保留一个入口以匹配上游 main() 的调用序列。 */
    EA = 1;
}
