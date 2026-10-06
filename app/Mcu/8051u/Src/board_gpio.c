/*
 * board_gpio.c —— 整口/逐位引脚配置 + 上电阶段信标与示波器心跳
 *
 * 蓝本：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/peripherals.c
 * 原始位置：app/Mcu/8051u/Src/peripherals.c 的「GPIO」小节与
 *           `#if ESC_BRINGUP_LED` 的信标块
 *           （git show 416657c:app/Mcu/8051u/Src/peripherals.c）
 * 寄存器依据：/home/Sighthesia/Downloads/Firefox/Ai8051U.pdf（手册 §13.1）
 *
 * 职责：
 *   · GPIO_Init() —— 整口扫一遍再逐位覆写。**P1.6/P1.7 的三项口模式
 *     （高阻 RX + 推挽 TX + 快速 + 强驱动）在这一段**，由
 *     tools/verify-esc-build-contract.py 的六条 P1_* 片段钉住。
 *   · escBringupBeacon() / escBringupPulse() / escHeartbeatInit() 与它们
 *     私有的 beaconDelay()。
 *
 * ⚠ 脚与其它模块的分工（别在这里「顺手统一」）：
 *   ENABLE=P3.5 只配**模式**，电平由 board_protection.c 的 driverDisable()
 *     负责（initCorePeripherals 在 GPIO_Init 之后又调了一次）。
 *   nFAULT=P3.3 配施密特 + 数字输入（开漏 + R16 10k 上拉，见 GPIO_Init）。
 *   BEMF P4.4/P4.5/P4.6/P5.0/P5.1 配成模拟输入由 board_compare.c 负责，
 *     因为它们是**比较器**的输入而不是普通 GPIO；P4.1 的比较器输出路由同理。
 *   PWM 六路 P0.0..P0.5 的推挽 + 快驱动由 board_pwm.c 负责。
 */
#include "peripherals.h"
#include "targets.h"

/* ================================================================== *
 * GPIO
 * ================================================================== */

void GPIO_Init(void)
{
    /* 厂商 clock_init() 的做法：整口先 IN_REST（施密特 + 数字输入开），
     * 再整口 Out_REST。逐位配置随后覆盖。 */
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

    /* 栅极驱动 ENABLE = P3.5：推挽 + 快驱动，输出 0（保持关断）。
     * 这里只配模式，电平由 driverDisable()（board_protection.c）负责
     * （initCorePeripherals 在 GPIO_Init 之后又调了一次 driverDisable）。 */
    gpio_mode_set(DRIVER_ENABLE_PORT, DRIVER_ENABLE_MODE_PIN, GPIO_Mode_Out_PP);
    gpio_mode_set(DRIVER_ENABLE_PORT, DRIVER_ENABLE_MODE_PIN, GPIO_Mode_Out_FAST);

    /* nFAULT = P3.3：开漏输入 + 10k 外部上拉。
     * 必须开施密特与数字输入缓冲（开漏 + 长走线），关掉内部下拉。 */
    gpio_mode_set(DRIVER_FAULT_PORT, DRIVER_FAULT_MODE_PIN, GPIO_Mode_IN_FLOATING);
    P3_ST_ENABLE(DRIVER_FAULT_MODE_PIN);
    P3_DIGIT_IN_ENABLE(DRIVER_FAULT_MODE_PIN);
    P3_PULL_DOWN_DISABLE(DRIVER_FAULT_MODE_PIN);

    /* ADC 输入：P0.6（电流）、P1.0（母线）。手册 §21.1.1 要求高阻输入
     * 且关掉数字输入缓冲（否则引脚自身的数字门限会在模拟量上吃电流）。 */
    gpio_mode_set(CURRENT_ADC_PORT, CURRENT_ADC_MODE_PIN, GPIO_Mode_AIN);
    gpio_mode_set(VOLTAGE_ADC_PORT, VOLTAGE_ADC_MODE_PIN, GPIO_Mode_AIN);

    /* ⚠⚠⚠ P1.7（UART1 TX）必须推挽 + **快速 + 强驱动**；P1.6（RX）必须高阻输入。
     *
     * 原来的写法是 `P1_MODE_IO_PU(Pin_6 | Pin_7)`，注释说「靠 UART1 外设驱动，
     * 配成准双向即可」—— **这个假设是错的，而且症状极其容易误判。**
     *
     * ① 准双向口的高电平靠内部弱上拉（手册 §13.3.1 + §13.3.5：约 4K@5V）实现，
     *    源电流很小；而 P1.7 要经 **R2 33Ω** 驱动控制总线、对端 RX 还有
     *    **R1 100Ω** 到地，需要毫安级。**高电平抬不起来**，主机看到的是
     *    勉强越过门限的残包：`0xFF` 是全 mark（连起始位沿都没认出来），
     *    `0x3F` 是 '?' 且停止位为 0（成帧错误）。这与「波特率不对」的假象
     *    几乎一样，但根因完全不同。
     *
     * ② 手册 §13.1.5 / §13.1.6：**P1SR / P1DR 的复位值都是 `1111,1111`**，
     *    而 `0` 才是「快速翻转 / 增强驱动」。全工程从未写过这两个寄存器，
     *    所以只把 P1M1/P1M0 改成推挽**还不够** —— 口仍是
     *    SPEED_LOW + DRIVE_MEDIUM，正是同一个病根。
     *    ⚠ P1SR(0x7EFE21) / P1DR(0x7EFE29) 是**扩展 SFR，不开 EAXFR 会被
     *      硬件静默丢弃且不报错**（这条坑在「带看门狗的诊断固件跑不起来」
     *      那次踩过）。此处依赖 initAfterJump()（board_protection.c）已经
     *      `P_SW2 = 0x80`（实际是 configSystemClock() 写的，见下）。
     *
     * ③ P1.6 用准双向口会给共享总线加一个 4K 上拉到 5V，**并在总线上与对端
     *    驱动对抗**；而且它自己的输入门限还要额外跨过这个弱上拉。SDK 的
     *    `GPI_FLOATING_IN`（`zf_driver_gpio.c`）是「高阻 + 上下拉全关」，
     *    能双向通的 `uart_bringup.c:126` 也是 `P3_MODE_IN_HIZ`。
     *    **这是能通的镜像与真实固件之间的第三项差异。**
     *
     * 对照证据：硬件 UART1 自检镜像 `uart_bringup.c:121-126` 三项齐全
     *   P3_MODE_OUT_PP + P3_SPEED_HIGH + P3_MODE_IN_HIZ，
     *   而它和真实固件**只差这些**。所以这三项不是洁癖，是判据。
     *
     * 推挽在共用总线上是安全的：两片 MCU 的 TX 各经一颗 BAT54 二极管或到总线，
     * 二极管互相隔离；空闲时 UART 的 TX 停在高电平，推挽只是把它拉成强高，
     * 不会顶到对方（二极管反偏）。
     */
    P1_MODE_IN_HIZ(GPIO_ModePin_6);      /* RX：高阻输入，SDK floating input */
    P1_PULL_UP_DISABLE(GPIO_ModePin_6);   /*   上下拉全关，不给共享总线加载 */
    P1_PULL_DOWN_DISABLE(GPIO_ModePin_6);
    P1_MODE_OUT_PP(GPIO_ModePin_7);      /* TX：推挽 */
    P1_SPEED_HIGH(GPIO_ModePin_7);       /*   快速翻转（P1SR 复位默认是「慢」）*/
    P1_DRIVE_HIGH(GPIO_ModePin_7);       /*   增强驱动（P1DR 复位默认是「一般」）*/

    /* P3.0/P3.1 的最终用途由编译开关决定：
     *   ESC_BRINGUP_LED=1            -> main() 接管为示波器信标 + 8Hz 心跳；
     *   ESC_UART_BRINGUP / _SOFT_TEST -> uart_bringup.c 接管为硬件 UART1
     *                                    （S1_S = 0b00 的原生脚）；
     *   出厂固件（两个都关）           -> 完全交还给 ISP，固件不碰这两个脚。
     *   同时打开任意两个由 targets.h 的 #error 拒绝。
     * 这里先不改变它们，交给对应模块。
     *
     * ⚠ 2026-10-03：调试控制台**不再**用 P3.0/P3.1。它从软件 UART 迁到了
     *   UART1 的 P1.6/P1.7（INT4 与 TMR3 都是硬件固定 0 级，无法避开同样固定
     *   0 级的 20kHz 循环，见 debug_uart.c 的文件头）。 */

    /* 再确认一次 ENABLE 为低（上面整口 Out_REST 之后引脚是准双向态）。 */
    DRIVER_ENABLE_PIN = 0;
}

#if ESC_BRINGUP_LED
/* 上电阶段信标
 *
 * 见 targets.h 的 ESC_BRINGUP_LED 说明。
 *
 * 时序用**独立的空转延时**而不是 halDelayMs()：halDelayMs 依赖 TMR3，
 * 而 stage 1 的信标要在 initCorePeripherals() **之前**打，那会儿 TMR3
 * 还没配。LED 只要「看起来像」100ms / 800ms 就够，不需要精度 —— 如果
 * 时钟本身有问题，闪的快慢会变，但「闪几下」这个信息仍然成立。
 *
 * LED1 低电平点亮（阴极接 P4.1），所以写 0 = 亮。
 *
 * ⚠ 整个实现（含 beaconDelay）都包在 #if 里。出厂固件
 *   ESC_BRINGUP_LED=0 时这里一个字节都不生成 —— 否则 beaconDelay 会是
 *   一个没人引用的 static 函数（C174），main() 里那四处调用也会因为
 *   参数没用到而报 C138/C183，破坏「编译期零 warning」的基线。 */
static void beaconDelay(uint16_t units)
{
    uint16_t i;
    uint16_t k;

    /* 内层必须是 `_nop_()` 这种**有真实副作用**的指令，不能写成空循环
     * `for (j = 0; j < 600; j++) { }`。C251 会把空循环的计数器初始化和
     * 末次自增都判定为死赋值，报 C183 并把整个延时优化掉。
     * _nop_() 是真指令，优化器删不掉。 */
    for (i = 0; i < units; i++) {
        for (k = 0; k < 1000u; k++) {
            _nop_();
        }
        /* initCorePeripherals() 之后看门狗已经开启；阶段 2/3/4 的长信标
         * 远超约 157ms 超时（ESC_WATCHDOG_PS=7，推导见 targets.h），不喂狗就会在
         * 信标中途复位，永远到不了 P3.0
         * 存活方波。阶段 1 还没开狗，写 CLR_WDT 也无副作用。 */
        RELOAD_WATCHDOG_COUNTER();
    }
}

/* 时间常数（bring-up 模式专用，精度不重要，「看得见」才是关键）
 *
 *   1 unit ≈ 1000 × (nop + 循环开销 ≈ 3 时钟) ≈ 3000 时钟 ≈ 75µs @40MHz
 *
 * ⚠⚠⚠ 上一版的标定**错了两个数量级**：当时内层 200、短闪传 20，单位
 *   只有 200×20 = 4000 个 nop ≈ 0.1ms，**四个阶段加起来 0.3ms** ——
 *   肉眼绝不可能看见，于是被误判成「固件没跑」。
 *   「闪得太快看不见」和「压根没跑」在 LED 上长得一模一样，所以标定必须
 *   往**保守**偏：宁可慢到数得清，也不要快到看不见。 */
#define BEACON_SHORT       1300U    /* ≈ 100ms */
#define BEACON_LONG_ON     8000U    /* ≈ 600ms */
#define BEACON_LONG_OFF    3000U    /* ≈ 225ms */

void escBringupBeacon(uint8_t stage)
{
    uint8_t i;

    /* 一次驱动两个脚，避免调用点漏掉：
     *   P4.1 → LED1（低电平点亮，所以 level 0 = 亮）
     *   P3.1 → 示波器（同一节奏，低脉冲对应「亮」）
     * LED 只有一个状态、没有时间轴，看不出长短；P3.1 在示波器上能数出
     * 短/长，这正是「闪得太快看不见」时唯一还信得过的证据。 */
    gpio_mode_set(CMP_OUTPUT_PORT, CMP_OUTPUT_MODE_PIN, GPIO_Mode_Out_PP);

    for (i = 0; i < stage; i++) {          /* 短闪 ×stage */
        CMP_OUTPUT_PIN = 0;                 /* 低 = 亮 */
        HEARTBEAT_STAGE_PIN = 0;
        beaconDelay(BEACON_SHORT);
        CMP_OUTPUT_PIN = 1;
        HEARTBEAT_STAGE_PIN = 1;
        beaconDelay(BEACON_SHORT);
    }
    CMP_OUTPUT_PIN = 0;                     /* 长闪 ×1 作分隔 */
    HEARTBEAT_STAGE_PIN = 0;
    beaconDelay(BEACON_LONG_ON);
    CMP_OUTPUT_PIN = 1;
    HEARTBEAT_STAGE_PIN = 1;
    beaconDelay(BEACON_LONG_OFF);
}

void escBringupPulse(uint8_t count)
{
    uint8_t i;

    for (i = 0; i < count; i++) {
        CMP_OUTPUT_PIN = 0;
        HEARTBEAT_STAGE_PIN = 0;
        beaconDelay(BEACON_SHORT);
        CMP_OUTPUT_PIN = 1;
        HEARTBEAT_STAGE_PIN = 1;
        beaconDelay(BEACON_SHORT);
    }
}

/* P3.0 / P3.1 示波器输出
 *
 * 为什么加这一路：LED1 接的是比较器输出，本来就不是心跳；而且 LED 只有
 * 两个状态，示波器上什么也看不出来。P3.0/P3.1 是 U4/U8 排针上的 ISP 脚，
 * **物理上最容易探测**，而固件本来不用它们（UART1 已重映射到 P1.6/P1.7）：
 *   P3.1 = 开机阶段信标（与 LED 同节奏，示波器单通道能数出短/长）
 *   P3.0 = 诊断输出，随 ESC_ISR_TIMING_PROBE 而语义不同：
 *            0（默认）      → 主循环存活心跳，由 20kHz 中断分频出 8Hz 方波
 *            1（timing 档） → 20kHz ISR 占空比探针，只在 tenKhzRoutine()
 *                             运行期间为高，见 stc8051u_it.c
 *
 * ⚠⚠ **烧完必须把 U4/U8 上的 USB 转串口线拔掉再上电。**
 *   P3.0 是 ISP 的 RX 脚，转串口芯片的 TX 也在驱动它。本工程把 P3.0 配成
 *   推挽输出，两个输出顶在一起会打架。只在 bring-up 模式下有这个问题，
 *   出厂固件不碰这两个脚。timing 档同样适用。
 *
 * ⚠ 初值让 P3.1 为高、P3.0 为低。手册 p.55：上电时 P3.0/P3.1/P3.2 不能
 *   同时为低，否则进 USB 下载模式。P3.1 给高正是为了避开它。
 *
 * ⚠ 这个函数同时是 timing 档**把 P3.0 配成推挽输出**的地方。所以 timing
 *   档必须 ESC_BRINGUP_LED=1（尽管它不要开机信标）：否则 P3.0 会停在准双向
 *   态，示波器读到的是弱上拉而不是 ISR 的脉冲。
 *   tools/verify-image-profile.py 把这个依赖锁成了断言。 */
void escHeartbeatInit(void)
{
    gpio_mode_set(HEARTBEAT_PORT, GPIO_ModePin_0 | GPIO_ModePin_1, GPIO_Mode_Out_PP);
    HEARTBEAT_STAGE_PIN = 1;      /* P3.1 = 静默高 */
    HEARTBEAT_LIVE_PIN  = 0;      /* P3.0 = 低 */
}
#else
/* 出厂固件：信标**整个不存在** —— 既不定义函数，也不定义 beaconDelay。
 * main() 里四处调用点同样被 #if 包住，所以没有任何地方会引用它。
 * 空函数体的写法会被报 C47（形参未引用）且留下 L16 未调用段，
 * 破坏「编译期零 warning」的基线。
 * 声明留在 peripherals.h 里，纯为让 main.c 的调用点在两种配置下都能编过。 */
#endif