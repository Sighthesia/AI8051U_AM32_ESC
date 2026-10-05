/*
 * board_init.c —— 板级初始化编排（线性、可读、有检查）
 *
 * 本文件**只**拥有 initCorePeripherals() / enableCorePeripherals() 两个函数，
 * 以及它们的调用顺序。寄存器驱动按职责拆在六个模块里（Task 5）：
 *   board_clock.c       configSystemClock / escClockFaultPending /
 *                       escClockFaultBlink
 *   board_gpio.c        GPIO_Init / escBringupBeacon / escBringupPulse /
 *                       escHeartbeatInit
 *   board_compare.c     CMP_Init
 *   board_pwm.c         PWMA_Init + PWM 寄存器访问器
 *   board_timers.c      TMR0/1/4_Init、UN_TIM2_Init、UN_PWMB_Init
 *   board_protection.c  driverDisable / driverEnable / driverFaultPresent /
 *                       escSetPowerStageEnable / IWDG_Init
 * 以及 adc.c 的 ADC_Init()、uart.c 的 UART1_Init()。
 * 声明全部留在 app/Mcu/8051u/Inc/peripherals.h —— AM32 代码只 include 那一个
 * 头，实现怎么分文件对它们不可见。
 *
 * 拆分前的原始位置：app/Mcu/8051u/Src/peripherals.c:83-163
 * （git show e302449:app/Mcu/8051u/Src/peripherals.c）。函数体逐字搬迁，
 * 没有改任何寄存器值、判据或条件编译 —— 变的只有两点：
 *   ① `power_stage_enable` / `esc_clock_fault` 这两个原本的 file-static
 *      变量改成读 board_protection.c / board_clock.c 的取值函数（它们仍然
 *      只有各自那一处定义）；
 *   ② 注释里指向本文件的新行号。
 *
 * 为什么值得单独抽一个文件：`initCorePeripherals()` 的语句顺序是这块板的
 * 上电安全契约，而顺序不是编译期属性 —— 对调两行，固件照样编过、照样零告警、
 * 其它检查照样全绿，但复位瞬间功率级的行为已经变了。把它线性摆出来，
 * 配 tools/verify-board-init-order.py 钉住顺序，这才有意义；
 * 藏在某个驱动模块的寄存器细节中间则读不出来。
 *
 * ⚠ 顺序见 tools/verify-board-init-order.py 的模块 docstring，那里逐条写了
 *   每一环为什么是承重的。
 */
#include "board_init.h"
#include "peripherals.h"
#include "targets.h"
#include "adc.h"
#include "uart.h"
#if ESC_DEBUG_UART_ENABLE
#include "debug_uart.h"
#endif

void initCorePeripherals(void)
{
    /* ⚠ 第一条语句必须是 driverDisable()。
     *   网表：ENABLE_1 经 **R17(10k) 下拉到 GND**（R17.1 在 GND 网络、
     *   R17.2 在 ENABLE_1），DRV8320 的 EN 高有效。
     *   ⇒ 硬件已经保证复位瞬间驱动器是关断的，不依赖固件。
     *   固件的义务是尽早把 P3.5 从准双向口（内部弱上拉）切成推挽并输出低，
     *   把「固件没跑到」这段窗口压到最短 —— 这段时间里 MCU 引脚是弱上拉高，
     *   靠 R17 拉下来。 */
    driverDisable();

    configSystemClock();
    GPIO_Init();
    driverDisable();            /* GPIO_Init() 整口重配后再确认一次 */

    /* ESC_BRINGUP_LED 打开时**推迟**比较器初始化：P4.1 要留给阶段信标，
     * 打完信标再由 main() 调 CMP_Init() 把 LED 交还比较器。
     * 推迟期间零交叉不工作，但 bring-up 阶段本来就不该让电机转。 */
#if !ESC_BRINGUP_LED
    CMP_Init();
#endif
    PWMA_Init();
    TMR0_Init();
    TMR1_Init();
    TMR4_Init();
    UN_TIM2_Init();
    UN_PWMB_Init();
    ADC_Init();
    UART1_Init();

#if ESC_DEBUG_UART_ENABLE
    debugUartInit();
#endif

#if ESC_WATCHDOG_ENABLE
    IWDG_Init();
#endif

    __enable_irq();

    /* ⚠ 时钟故障闸门。放在最后是因为 escClockFaultBlink() 的闪烁要用
     *   halDelayMs()，而 TMR3 是延时用的定时器，必须先配好。
     *
     *   时钟没起振就绝不往下走：PWM ARR、换相计时器分频、延时系数、波特率
     *   全是编译期按 CPU_FREQUENCY_MHZ 算死的，晶振没振的时候跑起来的
     *   一切时序都是错的。此时功率级还没使能（driverEnable() 还没被调用），
     *   R17 下拉把驱动器按住，所以停在这里电机状态是安全的 —— 不会转，
     *   也不会被误判成「固件没跑」。 */
    if (escClockFaultPending()) {
        escClockFaultBlink();        /* 不返回 */
    }

    /* 上电时驱动器保持关断，除非显式允许。
     * ESC_POWER_STAGE_ENABLE = 1 时也只有在 nFAULT 确认为高之后才使能。
     *
     * ⚠ 判据用**运行期变量**而不是宏：写成
     *     if (ESC_POWER_STAGE_ENABLE && ...) driverEnable();
     *   宏是 0 时编译器会把整段判成死代码并报 warning C177: unreachable code，
     *   而那块代码恰恰是上电时唯一允许动功率级的地方，不该被优化掉。
     *   做成变量后，调试器或串口命令还能在运行期改主意，不必重烧。 */
    if (escPowerStageEnabled() && !driverFaultPresent()) {
        driverEnable();
    }
}

void enableCorePeripherals(void)
{
    /* C251 没有 NVIC。总中断由 initCorePeripherals() 末尾开；
     * 这里保留一个空实现以匹配上游 main() 的调用序列。 */
    EA = 1;
}
