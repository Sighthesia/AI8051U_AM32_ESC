/*
 * boot_led.c —— 启动阶段 LED 指示（P4.1 外接 LED1）
 *
 * ============================ 为什么需要它 ==============================
 *
 * 现状：调试口 P3.0/P3.1 收不到任何字节，而 STC-ISP 烧录是正常的。
 * 烧录正常证明 BSL 活着、P3.0 双向通、供电共地正常 —— 所以问题在 app
 * 镜像里，但「app 死在 init 的哪一步」没有任何观测手段。
 *
 * LED1 挂 P4.1（手册 4.1.7 节：QFN48 引脚 31 = P4.1 = CMPO_2）。
 * 过零捕获读的是 CMPRES 寄存器而非引脚（commutate.h:
 * getCompOutputLevel() == CMPRES），所以 P4.1 只是观察窗，抢回来驱动
 * LED 不影响换相。
 *
 * ============================== 编码方式 ================================
 *
 * 上电后按阶段闪灯，闪完进入 1Hz 存活心跳：
 *
 *   S1  1 快闪   —— 已进入 main()
 *   S2  2 快闪   —— 外设/时钟/调试口就绪
 *   S3  3 快闪   —— 参数页自愈完成
 *   S4  4 快闪   —— 版本已回写 EEPROM
 *   S5  5 快闪   —— 进入主循环
 *   之后 1Hz 慢闪 = 主循环活着
 *
 * 「停在第 N 次闪」直接读出卡在哪一步，完全不需要串口。
 * ==========================================================================
 */
#include "boot_led.h"
#include "functions.h"
#include "mcu.h"
#include "peripherals.h"

/* P4.1 = U1.31 = LED1（网表 'CMP_O_1' ; LED1.1 U1.31）。
   回路：P4.1 -> LED1.1 ... LED1.2 -> R25.1 -> R25.2 -> V_NEUTRAL_2(整板 GND)。
   电流要能从 P4.1 灌进 LED1.1、再从 LED1.2 经 R25 流到地，
   所以 **高电平点亮**。
   ⚠ 第一版写成低电平点亮，是反的 —— 那是 LED 一直不亮的原因之一。 */
#define LED_PIN_ON   1
#define LED_PIN_OFF  0

/* 一次快闪 = 亮 60ms + 灭 60ms；组间暗 500ms，
   免得两组之间的暗隙被误数成一次闪。 */
#define FLASH_ON_MS      60
#define FLASH_OFF_MS     60
#define GROUP_GAP_MS     500

/* 存活心跳：约 1Hz */
#define HEARTBEAT_ON_MS  250
#define HEARTBEAT_OFF_MS 750

/* 每关重复次数。6 x 约 0.62s ≈ 3.7s。重复是必须的：只发一次的话，
   主机晚 200ms 打开口就什么都收不到，和 banner 一模一样的毛病。 */
#define BEACON_REPEAT      6

/* ------------------------------------------------------------------ 活性探针
 *
 * ESC_LIVENESS 打开时，main() 在做完时钟/外设初始化后立刻进入这里，
 * 把 P3.0 和 P3.1 当普通 IO 推挽输出、反相慢速方波，永不返回。
 *
 * 存在的唯一理由是**排除法**：当 LED 和串口都毫无反应时，
 * 「固件根本没跑」和「固件跑了但那两个观测手段都失灵」是无法区分的。
 * 而 P3.0 是**唯一被证明接好的引脚** —— STC-ISP 烧录全程靠它握手。
 * 所以驱动 P3.0：
 *   - 万用表量 P3.0 对 GND，在 0V / 5V 之间摆动  -> 固件在跑，
 *     问题在 LED 或 P3.1 的接线/波特率；
 *   - 恒定不变                                    -> 固件确实没跑起来，
 *     回去查镜像、复位源、时钟。
 * 不依赖 LED、不依赖串口、不依赖比较器之外的任何外设。
 *
 * 方波用纯空转延时而不是 delayMicros()：这里 T3 虽然已经由
 * initCorePeripherals() 配好，但多一个依赖就多一个失败点。
 * 40MHz 下这串空转约 0.5s，精度无所谓，看得见就行。
 * 反相驱动两个脚，万用表/示波器上不会因为两脚同相而抵消。 */
#if ESC_LIVENESS

void liveness_probe(void)
{
    volatile uint16_t outer, inner;

    gpio_mode_set(P3, GPIO_ModePin_0, GPIO_Mode_Out_PP);
    gpio_mode_set(P3, GPIO_ModePin_0, GPIO_Mode_Out_FAST);
    gpio_mode_set(P3, GPIO_ModePin_1, GPIO_Mode_Out_PP);
    gpio_mode_set(P3, GPIO_ModePin_1, GPIO_Mode_Out_FAST);
    P3PU &= (uint8_t)~0x03;          /* 去掉上拉，纯推挽驱动 */

    while (1) {
        P30 = 1;
        P31 = 0;
        for (outer = 0; outer < 400; outer++) {
            for (inner = 0; inner < 250; inner++) {
                ;
            }
        }
        P30 = 0;
        P31 = 1;
        for (outer = 0; outer < 400; outer++) {
            for (inner = 0; inner < 250; inner++) {
                ;
            }
        }
    }
}

#endif /* ESC_LIVENESS */

#if ESC_BOOT_LED

static void led_pin_write(uint8_t level)
{
    if (level) {
        P41 = LED_PIN_ON;
    } else {
        P41 = LED_PIN_OFF;
    }
}

void boot_led_init(void)
{
    /*
      把 P4.1 从比较器输出抢回普通 GPIO。

      ⚠⚠ 关键：必须先关掉比较器的**输出驱动器**，否则 GPIO 写不进去。
        CMP_Init() 里是 `CMPEN = CMPOE = 1` 加 `CMPO_S = 1`
        （peripherals.c），手册 6.2.7 节确认 CMPO_S=1 时比较器输出走
        P4.1、引脚 31 正是 CMPO_2。硬件在驱动这个引脚时，我们在 P41
        里写的值会被覆盖 —— LED 只反映比较器状态（无电机时恒定），
        永远不会闪。

        三个位怎么配，逐一说明：
          CMPOE  (= CMPCR1^1)  输出使能。必须清 0，P4.1 才会交回 GPIO。
          CMPO_S (= P_SW2^3)   输出选路。手册：CMPO_S=0 -> P4.5，
                               CMPO_S=1 -> P4.1。必须清 0，否则比较器
                               仍然占着 P4.1。
          CMPEN               **必须保持 1**。过零捕获在中断里读 CMPRES
                               （commutate.h: getCompOutputLevel() ==
                               CMPRES），关掉比较器本体就没有过零了。
                               CMPOE=0 只停输出驱动，不停比较运算。

      ⚠⚠ 顺序陷阱：这个函数必须在 initCorePeripherals() **之后**再调一次。
        它内部的 CMP_Init() 会把 CMPOE / CMPO_S 又写成 1，排在前面
        等于白做。main() 里因此调了两次。
    */
    CMPOE = 0;
    CMPO_S = 0;

    gpio_mode_set(P4, GPIO_ModePin_1, GPIO_Mode_Out_PP);
    gpio_mode_set(P4, GPIO_ModePin_1, GPIO_Mode_Out_FAST);
    P4_ST_ENABLE(GPIO_ModePin_1);
    P4_DIGIT_IN_ENABLE(GPIO_ModePin_1);
    led_pin_write(0);                 /* 上电先灭 */
}

/* 忙等 ms 级延时。分片成 5ms 并每片喂狗。
 *
 * ⚠⚠ 必须喂看门狗。delayMicros() 是 `while (!T3IF);` 纯空转，
 *   **一次狗都不喂**；而看门狗超时只有约 9.8ms（IWDG_Init 预分频 5）。
 *   boot_led_flash(5) 约 1.1s、boot_led_heartbeat() 250ms，两者都在
 *   IWDG_Init() 之后（main.c 1732 行开狗，flash(5) 在 1811 行），
 *   不喂狗就是必被复位 —— 表现成「闪到第 5 下就断掉重来」。
 *   分片到 5ms 再喂，是为了让喂狗间隔远小于超时。 */
static void led_delay_ms(uint16_t ms)
{
    while (ms >= 5) {
        delayMicros(5000UL);
        RELOAD_WATCHDOG_COUNTER();
        ms = (uint16_t)(ms - 5);
    }
    if (ms) {
        delayMicros((uint32_t)ms * 1000UL);
        RELOAD_WATCHDOG_COUNTER();
    }
}

/* 闪 n 次。这是「读到哪一步」的唯一信息载体，刻意做得慢到肉眼数得清。 */
void boot_led_flash(uint8_t count)
{
    uint8_t i;

    for (i = 0; i < count; i++) {
        led_pin_write(1);
        led_delay_ms(FLASH_ON_MS);
        led_pin_write(0);
        led_delay_ms(FLASH_OFF_MS);
    }
    if (count) {
        led_delay_ms(GROUP_GAP_MS);
    }
}

/* 主循环存活心跳。单次约 HEARTBEAT_ON_MS，由调用方按 1Hz 节流。 */
void boot_led_heartbeat(void)
{
    led_pin_write(1);
    led_delay_ms(HEARTBEAT_ON_MS);
    led_pin_write(0);
    led_delay_ms(HEARTBEAT_OFF_MS);
}

#endif /* ESC_BOOT_LED */
