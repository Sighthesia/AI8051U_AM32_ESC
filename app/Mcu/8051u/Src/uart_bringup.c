/*
 * uart_bringup.c —— 最小串口自检固件（ESC_UART_BRINGUP=1 时启用）
 *
 * 为什么单独做一个镜像：
 *   软件 UART 一次排掉 TMR3、INT4、TM3PS 扩展 SFR、中断优先级、波特率标定
 *   五个变量，任何一个错了都表现为「主机收不到」。本文件全部绕开：
 *
 *   1. 用**硬件 UART1**，不是 TMR3 手动移位。SDK 的引脚表
 *      （libraries/zf_driver/zf_driver_uart.h 的 uart_pin_enum）证实
 *      P3.0/P3.1 就是 UART1 的原生映射 S1_S = 0b00，而且**只有 UART1**
 *      能落在这两个脚上 —— UART2/3/4 分别在 P1.2/P1.3、P0.0/P0.1、P0.2/P0.3。
 *   2. 波特率发生器仍是 TMR2，与飞控镜像同一条路径、同一个公式，
 *      只是软件 UART 那套 TMR3 逐位定时整个不参与了。
 *   3. 收发都是**轮询**，不开放 ES 中断，因此不与换相链、20kHz 循环
 *      争寄存器组，也不依赖任何中断优先级配置。
 *
 * ⚠ 代价（刻意接受）：本镜像**不初始化任何电机外设**，也不接收 KISS
 *   油门帧，所以它只能验串口，不能飞、不能解锁、不能转电机。
 *   验完就换回正常镜像。
 *
 * 抄的寄存器写法来自 app/Mcu/8051u/Src/uart.c 的 UART1_Init()，
 * 唯一改动是 P_SW1 的 S1_S 从 0b10（P1.6/P1.7）换成 0b00（P3.0/P3.1）。
 */
#include "uart_bringup.h"
#include "targets.h"
#include "version.h"       /* VERSION_MAJOR / VERSION_MINOR */
#include "debug_uart.h"   /* ESC_UART_SOFT_TEST 分支用 */
#include "peripherals.h"  /* RELOAD_WATCHDOG_COUNTER() */

#if ESC_UART_BRINGUP

/* BRT = 65536 - (FOSC/baud + 2)/4，和 uart.c 里 UART1_Init() 同一条公式。
 * 40MHz / 19200 → (2083+2)/4 = 521 → BRT = 65015 = 0xFE0F，
 * 实际波特率 40e6/(4*521) = 19193.9，误差 -0.03%。 */
#define UART_BT_BAUD     19200UL
#define UART_BT_BRT      ((uint16_t)(65536UL - ((40000000UL / UART_BT_BAUD) + 2UL) / 4UL))

static void uartBringupWriteByte(uint8_t b)
{
    /* ⚠⚠ 顺序必须是「清 TI → 写 SBUF → 等 TI」。
     *
     * 8051 模式 0 里 TI 是「一帧发完」的硬件置位标志，**只有 SBUF 被写入
     * 才会启动发送**。第一版这里写成了「等 TI → 清 TI → 写 SBUF」，
     * 而 uartBringupInit() 刚把 TI 清零，于是第一个字符就永远卡在
     * while (!TI) 上，一次发送都没启动过。
     * 症状是 P3.1 停在 init 里设的空闲高电平一动不动 —— 和「硬件没接、
     * 固件没跑」长得一模一样，白查了很久。
     *
     * TI 用完不清也没关系：下一轮发之前一定会先清。 */
    TI = 0;
    SBUF = b;
    while (!TI) {
        ;
    }
}

static void uartBringupWriteText(const char *s)
{
    while (*s != '\0') {
        uartBringupWriteByte((uint8_t)*s);
        s++;
    }
}

static void uartBringupWriteVersion(void)
{
    /* volatile 阻断常量折叠：VERSION_MINOR = 21 时编译器会把
     * `if (VERSION_MINOR < 10)` 判成恒假并删掉补零分支
     * （warning C183 + C177）。见 debug_uart.c 里的同一处处理。 */
    volatile uint16_t minor;

    uartBringupWriteText("fw=");
    uartBringupWriteByte((uint8_t)('0' + (uint8_t)VERSION_MAJOR));
    uartBringupWriteText(".");
    minor = (uint16_t)VERSION_MINOR;
    if (minor < 10U) {
        uartBringupWriteText("0");
    }
    uartBringupWriteByte((uint8_t)('0' + (uint8_t)(minor / 10U)));
    uartBringupWriteByte((uint8_t)('0' + (uint8_t)(minor % 10U)));
}

static void uartBringupInit(void)
{
    /* GPIO_Mode_*() 会写 0x7EFE.. 扩展 SFR，EAXFR 没开时被硬件静默丢弃
     * 且**没有任何编译错误**。uartBringupRun() 虽然在 initAfterJump() 之后
     * 调用（那里已经开过），这里再显式写一次，不依赖调用顺序。 */
    EAXFR = 1;

    /* S1_S 在 P_SW1 的 b7:b6。复位值 0b00 就是 P3.0/P3.1，
     * 这里显式清零，不依赖「复位值恰好对」。 */
    P_SW1 = (uint8_t)(P_SW1 & 0x3F);

    SCON = 0x50;                 /* 模式 0 = 8N1，REN=1。不开 ES：全部轮询。 */

    AUXR |= 0x01;                /* S1BRT = 1 → TMR2 做波特率发生器 */
    T2_CT = 0;
    AUXR |= 0x04;                /* T2x12 = 1 → 1T 模式 */
    T2H  = (uint8_t)(UART_BT_BRT >> 8);
    T2L  = (uint8_t)(UART_BT_BRT & 0xFF);
    T2R  = 1;

    P3_MODE_OUT_PP(GPIO_ModePin_1);
    P3_PULL_UP_DISABLE(GPIO_ModePin_1);
    P3_SPEED_HIGH(GPIO_ModePin_1);
    P31 = 1;                     /* 空闲高 */

    P3_MODE_IN_HIZ(GPIO_ModePin_0);
    P3_PULL_UP_ENABLE(GPIO_ModePin_0);
    P3_ST_ENABLE(GPIO_ModePin_0);
    P3_DIGIT_IN_ENABLE(GPIO_ModePin_0);

    TI = 0;
    RI = 0;

    /* 1ms 心跳定时器（只做计数，不开中断）。TMR4 的 1T 配置和
     * TMR4_Init() 完全一致，那套已经在板上验过 8Hz 方波。 */
    TM4PS = (uint8_t)(CPU_FREQUENCY_MHZ - 1U);   /* 1µs/tick */
    T4T3M |= 0x20;                                /* T4x12 = 0 → 1T */
    T4T3M &= 0x7F;                                /* T4R = 0 */
    TMR4_RELOAD((uint16_t)1000U);                 /* 1000µs = 1ms */
    T4T3M |= 0x80;                                /* T4R = 1 */
    T4IF = 0;
}

void uartBringupRun(void)
{
    uint16_t ms = 0;
    uint8_t  ch;

    uartBringupInit();

    uartBringupWriteText("\r\nAM32-AI8051U uart=HW1 pins=P3.0/P3.1 baud=19200\r\n");

    for (;;) {
        while (!T4IF) {
            ;
        }
        T4IF = 0;

        if (RI) {
            RI = 0;
            ch = SBUF;
            uartBringupWriteText("RX ");
            if (ch < 0x20U || ch > 0x7EU) {
                ch = (uint8_t)'.';
            }
            uartBringupWriteByte(ch);
            uartBringupWriteText("\r\n");
        }

        ms++;
        if (ms >= 1000U) {
            ms = 0;
            uartBringupWriteText("AM32-AI8051U ");
            uartBringupWriteVersion();
            uartBringupWriteText(" uart=HW1 P3.0/P3.1\r\n");
        }
    }
}

#endif /* ESC_UART_BRINGUP */

#if ESC_UART_SOFT_TEST
/* ------------------------------------------------------------------ *
 * 软件 UART 最小环境二分测试
 *
 * 与 uartbt 镜像的差别只有一处：调试口用 debug_uart.c 的软件 UART
 * （TMR3 逐位 + INT4 起始边沿），而不是硬件 UART1。**其余全部不变** ——
 * 同样不初始化 PWM/ADC/比较器/换相定时器，同样不进 20kHz 循环，
 * 同样轮询输出。所以两者的差别就是「软件 UART vs 硬件 UART」。
 *
 * 为什么值得单独做一个镜像：完整固件里软件 UART 收不到，原因可能是
 *   (a) TMR3 通路本身坏了，或者
 *   (b) 它和 20kHz 循环 / 其它初始化互相踩了。
 * 分成这个最小环境就能一次分开：这里能收到 = (b)，这里收不到 = (a)。
 * ------------------------------------------------------------------ */
void softUartTestRun(void)
{
    uint16_t ms = 0;

    debugUartInit();

#if ESC_UART_SOFT_TEST == 1
    /* 级别 1 自己装 TMR4 的 1ms 计数：这里没有 20kHz 中断可用。
     * TMR4 与 TMR3 在同一个 T4T3M 里但占不同位（T4R=bit7 / T3R=bit3），
     * debugUartInit() 只清 bit2/bit3，不会动 T4R 和 T4x12。 */
    TM4PS = (uint8_t)(CPU_FREQUENCY_MHZ - 1U);
    T4T3M |= 0x20;
    T4T3M &= 0x7F;
    TMR4_RELOAD((uint16_t)1000U);
    T4T3M |= 0x80;
    T4IF = 0;
#endif

    /* 先打一行确定性的：这一行只需要 TMR3 通路，不需要 1Hz 计数。 */
    debugUartWriteText("SOFT begin\r\n");

    for (;;) {
        /* ⚠⚠ 看门狗必须喂。级别 2 里 initCorePeripherals() 调了 IWDG_Init()
         * （超时约 314ms），而这个循环里没有任何 AM32 主循环的代码去喂它 ——
         * 漏喂的后果是板子每 314ms 被复位一次，表现为「完全收不到」。
         * 第一版级别 2 就是栽在这里：脚手架自己的缺陷被误判成了
         * 「软件 UART 与 20kHz 循环冲突」。这个坑记在这里，别再踩。 */
        RELOAD_WATCHDOG_COUNTER();

        debugUartPoll();
        debugUartService();

#if ESC_UART_SOFT_TEST == 1
        while (!T4IF) {
            ;
        }
        T4IF = 0;
        ms++;
        if (ms >= 1000U) {
            ms = 0;
            debugUartWriteText("SOFT AM32-AI8051U soft=P3.0/P3.1\r\n");
        }
#else
        /* 级别 2 里 20kHz 中断已经提供时基，debugUartService() 会按
         * debugUartTick() 的 1Hz 分频发信标，不需要自己再数毫秒。 */
        (void)ms;
#endif
    }
}

#endif /* ESC_UART_SOFT_TEST */