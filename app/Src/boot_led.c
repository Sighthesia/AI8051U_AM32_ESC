/*
 * boot_led.c —— 启动阶段 LED 指示（P4.1 外接 LED1）
 *
 * ============================ 为什么需要它 ==============================
 *
 * 现状：调试口 P3.0/P3.1 收不到任何字节，而 STC-ISP 烧录是正常的。
 * 烧录正常证明 BSL 活着、P3.0 双向通、供电共地正常 —— 所以问题在 app
 * 镜像里，但「app 死在 init 的哪一步」没有任何观测手段：板上没有别的
 * 可视指示，串口又不通。
 *
 * 关键发现：LED1 就挂在 P4.1（网表 'CMP_O_1' ; LED1.1 U1.31，而 U1.31
 * 在 QFN48 上就是 P4.1），也就是比较器输出。而过零捕获读的是 **CMPRES
 * 寄存器**，不是 P4.1 的电平（commutate.h: #define getCompOutputLevel()
 * (CMPRES)）。所以 P4.1 纯粹是「把比较器输出引到板子给人看」的观察窗，
 * **换相逻辑一行都不依赖它**。
 *
 * 因此可以把 P4.1 抢过来做纯 GPIO 驱动，代价只有一个：失去示波器上的
 * 换相观察点。bring-up 阶段这个代价值得 —— 一个能看见的 LED 比一个看不见
 * 的波形有用得多。正式跑电机前把 ESC_BOOT_LED 关掉即可恢复。
 *
 * ============================== 编码方式 ================================
 *
 * 上电后按阶段闪灯，闪完停在灭灯状态（省电、也最容易被误认为「没跑」，
 * 所以同时用 1Hz 慢闪做存活心跳）：
 *
 *   S1  1 快闪   —— 已进入 main()
 *   S2  2 快闪   —— 外设/时钟/调试口就绪
 *   S3  3 快闪   —— 参数页自愈完成
 *   S4  4 快闪   —— 版本已回写 EEPROM
 *   S5  5 快闪   —— 进入主循环
 *   之后 1Hz 慢闪 = 主循环活着
 *
 * 「闪几次」比「亮不亮」信息量大得多：停在 3 次闪 = 死在 S3 之后，
 * 一闪不闪 = 连 main() 都没进。完全不需要串口就能读出卡在哪一步。
 *
 * ⚠ 闪灯用 delayMicros() 忙等，会阻塞主循环。bring-up 阶段（未接电机、
 *   未 armed）无所谓，但这只允许在 ESC_BOOT_LED 打开的构建里用。
 * ==========================================================================
 */
#include "boot_led.h"
#include "functions.h"
#include "mcu.h"

#if ESC_BOOT_LED

/* P4.1 = U1.31 = LED1（网表 'CMP_O_1' ; LED1.1 U1.31）。
   回路：P4.1 -> LED1.1 ... LED1.2 -> R25.1 -> R25.2 -> V_NEUTRAL_2(整板 GND)。
   电流要能从 P4.1 灌进 LED1.1、再从 LED1.2 经 R25 流到地，
   所以 **高电平点亮**。
   ⚠ 第一版写成低电平点亮，是反的 —— 那是 LED 一直不亮的原因之一。 */
#define LED_PIN_ON   1
#define LED_PIN_OFF  0

/* 一次快闪 = 亮 60ms + 灭 60ms；同组内间隔 120ms，组间留 400ms，
   免得两组之间的暗隙被误数成一次闪。 */
#define FLASH_ON_MS      60
#define FLASH_OFF_MS     60
#define FLASH_GAP_MS     120
#define GROUP_GAP_MS     500

/* 存活心跳：1Hz，即亮 250ms + 灭 750ms */
#define HEARTBEAT_ON_MS  250
#define HEARTBEAT_OFF_MS 750

static void led_pin_write(uint8_t level)
{
    if (level) {
        P41 = LED_PIN_OFF;
    } else {
        P41 = LED_PIN_ON;
    }
}

void boot_led_init(void)
{
    /*
      把 P4.1 从比较器输出抢回普通 GPIO。

      ⚠⚠ 关键：必须先关掉比较器的**输出驱动器**，否则 GPIO 写不进去。
        CMP_Init() 里是 `CMPEN = CMPOE = 1` 加 `CMPO_S = 1`
        （peripherals.c，注释原文 "route comparator output to P4.1"），
        也就是硬件的 CMPO 输出正在驱动 P4.1。我们在 P41 里写的值会被
        硬件覆盖 —— LED 只反映比较器状态（无电机时恒定），永远不会闪。
        第一版没关它，那正是 LED 一直不亮的原因之二。

        教训：引脚被外设接管时，抢回来必须先关外设的**输出使能**，
        只改 GPIO 模式寄存器是不够的。

        两个都清：
          CMPOE  (= CMPCR1^1)  输出使能，关掉它 P4.1 才交回 GPIO
          CMPO_S (= P_SW2^3)   输出选路，置 0 避免 CMPO 仍被选到 P4.1
        但 **CMPEN 必须保持 1**：过零捕获在中断里读 CMPRES
        （commutate.h: getCompOutputLevel() == CMPRES），
        关掉比较器本体就没有过零了。CMPOE=0 只停输出驱动，不停比较运算。

      P4 边沿中断（P4INTE）也不关：它服务于过零捕获，读 CMPRES 不读引脚，
      所以 LED 图案不会干扰换相时序。
    */
    CMPOE = 0;
    CMPO_S = 0;

    gpio_mode_set(P4, GPIO_ModePin_1, GPIO_Mode_Out_PP);
    gpio_mode_set(P4, GPIO_ModePin_1, GPIO_Mode_Out_FAST);
    P4_ST_ENABLE(GPIO_ModePin_1);
    P4_DIGIT_IN_ENABLE(GPIO_ModePin_1);
    led_pin_write(1);                 /* 上电先灭 */
}

/* 忙等 ms 级延时。分片成 10ms 一次，免得 16 位计数器溢出。 */
static void led_delay_ms(uint16_t ms)
{
    while (ms >= 10) {
        delayMicros(10000UL);
        ms = (uint16_t)(ms - 10);
    }
    if (ms) {
        delayMicros((uint32_t)ms * 1000UL);
    }
}

/* 闪 n 次。这是「读到哪一步」的唯一信息载体，所以刻意做得慢到
   肉眼数得清：亮 60ms 足够暗房里看清，组间 500ms 的暗隙足够明显。 */
void boot_led_flash(uint8_t count)
{
    uint8_t i;

    for (i = 0; i < count; i++) {
        led_pin_write(0);
        led_delay_ms(FLASH_ON_MS);
        led_pin_write(1);
        led_delay_ms(FLASH_OFF_MS);
    }
    if (count) {
        led_delay_ms(GROUP_GAP_MS);
    }
}

/* 主循环存活心跳：每次调用闪一下，单次耗时约 HEARTBEAT_ON_MS，
   由调用方按 1Hz 节流。 */
void boot_led_heartbeat(void)
{
    led_pin_write(0);
    led_delay_ms(HEARTBEAT_ON_MS);
    led_pin_write(1);
}

#endif /* ESC_BOOT_LED */
