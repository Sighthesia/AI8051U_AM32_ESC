/*
 * uart_bringup.c —— 最小串口自检固件（ESC_UART_BRINGUP=1 或 ESC_UART_SOFT_TEST!=0 时启用）
 *
 * 为什么单独做一个镜像：
 *   2026-10-03 之前调试控制台用的是 P3.0/P3.1 上的**软件 UART**（TMR3 逐位
 *   移位 + INT4 起始边沿，19200），一次要排掉 TMR3、INT4、TM3PS 扩展 SFR、
 *   中断优先级、波特率标定五个变量，任何一个错了都表现为「主机收不到」。
 *   本文件全部绕开：
 *
 *   1. 用**硬件 UART1**，不是 TMR3 手动移位。SDK 的引脚表
 *      （libraries/zf_driver/zf_driver_uart.h 的 uart_pin_enum）证实
 *      P3.0/P3.1 就是 UART1 的原生映射 S1_S = 0b00，而且**只有 UART1**
 *      能落在这两个脚上 —— UART2/3/4 分别在 P1.2/P1.3、P0.0/P0.1、P0.2/P0.3。
 *   2. 波特率发生器仍是 TMR2，与飞控镜像同一条路径、同一个公式。
 *   3. 收发都是**轮询**，不开放 ES 中断，因此不与换相链、20kHz 循环
 *      争寄存器组，也不依赖任何中断优先级配置。
 *
 * ⚠⚠ **和 uart.c 的关系（2026-10-03 之后）**：
 *   调试控制台已经迁到 UART1 的 P1.6/P1.7（115200），而本文件把 UART1 用
 *   `S1_S = 0b00` 挪到 P3.0/P3.1、波特率也是 19200 —— 与 uart.c **直接冲突**。
 *   所以 targets.h 用 #error 把 ESC_UART_BRINGUP / ESC_UART_SOFT_TEST 与
 *   ESC_DEBUG_UART_ENABLE / ESC_BRINGUP_LED 隔开，两者不能同时编。
 *   ⚠ 本镜像**不删**：它是「P3.0/P3.1 上的 UART1 通路本身是好的」这条历史
 *     证据，也是排查 P1.6/P1.7 那侧问题时唯一的对照组。
 *   ⚠ 本镜像里**不能**调 debug_uart.c 的任何函数 —— 那些函数现在转发给
 *     uart.c 的 UART1（P1.6/P1.7、TX 环 + TI 中断），而这里 ES=0 且 UART1 被
 *     挪到了另一组脚上，调过去只会「发得出去但主机在 P3.1 上什么都收不到」。
 *     所以本文件自带一套全轮询收发，两个镜像各自独立。
 *
 * ⚠ 代价（刻意接受）：本镜像**不初始化任何电机外设**，也不接收 KISS
 *   油门帧，所以它只能验串口，不能飞、不能解锁、不能转电机。
 *   验完就换回正常镜像。
 *
 * 抄的寄存器写法来自 app/Mcu/8051u/Src/uart.c 的 UART1_Init()，
 * 默认改动是 P_SW1 的 S1_S 从 0b10（P1.6/P1.7）换成 0b00（P3.0/P3.1）。
 * ESC_UART_BRINGUP_P1=1 时反过来直接验证 P1.6/P1.7，使用 115200。
 */
#include "uart_bringup.h"
#include "targets.h"
#include "version.h"       /* VERSION_MAJOR / VERSION_MINOR */
#include "peripherals.h"  /* RELOAD_WATCHDOG_COUNTER() */

#if ESC_UART_BRINGUP || ESC_UART_SOFT_TEST

/* BRT = 65536 - (FOSC/baud + 2)/4，和 uart.c 里 UART1_Init() 同一条公式。 */
#if ESC_UART_BRINGUP_P1
#define UART_BT_BAUD     115200UL
#else
#define UART_BT_BAUD     19200UL
#endif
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
        RELOAD_WATCHDOG_COUNTER();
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

#if ESC_UART_BRINGUP_P1
    /* S1_S=10：UART1 RX/TX = P1.6/P1.7。 */
    P_SW1 = (uint8_t)((P_SW1 & 0x3F) | 0x80);
#else
    /* S1_S=00：UART1 RX/TX = P3.0/P3.1。 */
    P_SW1 = (uint8_t)(P_SW1 & 0x3F);
#endif

    SCON = 0x50;                 /* 模式 0 = 8N1，REN=1。默认不开 ES：全部轮询。 */

    /* ⚠ 必须显式关 ES。ESC_UART_BRINGUP=1 时它本来就是复位值 0；级别 2 的
     *   ESC_UART_SOFT_TEST 里 uart.c 的 UART1_Init() 已经开过 ES，此时若还
     *   开着，UART1 的 ISR 会把 RI/TI 抢走（收进 KISS 的 RX 环、发到那个
     *   我们根本不查的 TX 环），本文件的轮询就永远等不到字节。 */
    ES = 0;

    AUXR |= 0x01;                /* S1BRT = 1 → TMR2 做波特率发生器 */
    T2_CT = 0;
    AUXR |= 0x04;                /* T2x12 = 1 → 1T 模式 */
    T2H  = (uint8_t)(UART_BT_BRT >> 8);
    T2L  = (uint8_t)(UART_BT_BRT & 0xFF);
    T2R  = 1;

#if ESC_UART_BRINGUP_P1
    P1_MODE_OUT_PP(GPIO_ModePin_7);
    P1_PULL_UP_DISABLE(GPIO_ModePin_7);
    P1_PULL_DOWN_DISABLE(GPIO_ModePin_7);
    P1_SPEED_HIGH(GPIO_ModePin_7);
    P1_DRIVE_HIGH(GPIO_ModePin_7);
    P17 = 1;                     /* 空闲高 */

    P1_MODE_IN_HIZ(GPIO_ModePin_6);
    P1_PULL_UP_DISABLE(GPIO_ModePin_6);
    P1_PULL_DOWN_DISABLE(GPIO_ModePin_6);
    P1_ST_ENABLE(GPIO_ModePin_6);
    P1_DIGIT_IN_ENABLE(GPIO_ModePin_6);
#else
    P3_MODE_OUT_PP(GPIO_ModePin_1);
    P3_PULL_UP_DISABLE(GPIO_ModePin_1);
    P3_SPEED_HIGH(GPIO_ModePin_1);
    P31 = 1;                     /* 空闲高 */

    P3_MODE_IN_HIZ(GPIO_ModePin_0);
    P3_PULL_UP_ENABLE(GPIO_ModePin_0);
    P3_ST_ENABLE(GPIO_ModePin_0);
    P3_DIGIT_IN_ENABLE(GPIO_ModePin_0);
#endif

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

/* 共用的轮询循环。每秒打一行 `prefix + 版本 + suffix`。
 * ⚠ `while (!T4IF) { }` 是 8051 等标志位的标准写法：这里读的是 sbit 标志、
 *   循环体没有任何赋值，C251 的 C183（死赋值）判不出来，实测不产生告警。
 *   真正会被优化掉的是「计数 i 只写不读」那类（见 peripherals.c 的
 *   beaconDelay 注释，那里必须用 _nop_()）。 */
static void uartBringupLoop(const char *prefix, const char *suffix)
{
    uint16_t ms = 0;
    uint8_t  ch;

    for (;;) {
        RELOAD_WATCHDOG_COUNTER();

        while (!T4IF) {
            ;
        }
        T4IF = 0;

        if (RI) {
            RI = 0;
            ch = SBUF;
#if ESC_UART_RX_PROBE
            /* Two short flashes prove that RI latched and this loop consumed
             * a byte. The fixed reply remains useful when TX is healthy. */
            escBringupPulse(2);
#endif
#if ESC_UART_RAW_RX_ACK
            uartBringupWriteText("RX\r\n");
#else
            uartBringupWriteText("RX ");
            if (ch < 0x20U || ch > 0x7EU) {
                ch = (uint8_t)'.';
            }
            uartBringupWriteByte(ch);
            uartBringupWriteText("\r\n");
#endif
        }

        ms++;
        if (ms >= 1000U) {
            ms = 0;
            uartBringupWriteText(prefix);
            uartBringupWriteVersion();
            uartBringupWriteText(suffix);
        }
    }
}

#if ESC_UART_BRINGUP
void uartBringupRun(void)
{
    uartBringupInit();

#if ESC_UART_RX_PROBE
    /* Stage 3 means the P1 UART registers and pin modes are configured. */
    escBringupBeacon(3);
#endif

#if ESC_UART_BRINGUP_P1
    uartBringupWriteText("\r\nAM32-AI8051U uart=HW1 pins=P1.6/P1.7 baud=115200\r\n");
    uartBringupLoop("AM32-AI8051U ", " uart=HW1 P1.6/P1.7\r\n");
#else
    uartBringupWriteText("\r\nAM32-AI8051U uart=HW1 pins=P3.0/P3.1 baud=19200\r\n");
    uartBringupLoop("AM32-AI8051U ", " uart=HW1 P3.0/P3.1\r\n");
#endif
}
#endif /* ESC_UART_BRINGUP */

#if ESC_UART_SOFT_TEST
/* ------------------------------------------------------------------ *
 * 历史二分镜像的入口
 *
 * ⚠⚠ **名字和「SOFT」都是历史**：它原本跑 debug_uart.c 的软件 UART
 *   （TMR3 逐位 + INT4 起始边沿）。软件 UART 已于 2026-10-03 删除 ——
 *   手册 §13.3 + §13.4.3 说得很清楚：Timer3 没有优先级位（PS3/PS3H 是
 *   **UART3** 的），INT4 与 Timer4 都是硬件固定 0 级，于是起始边沿会被
 *   20kHz 循环压掉超过一个起始位（52µs）—— 没有任何寄存器位能修。
 *   调试控制台已改走硬件 UART1 的 P1.6/P1.7。
 *
 *   所以这里**不再调 debug_uartInit/Poll/Service**：那些函数现在转发给
 *   uart.c 的 UART1（P1.6/P1.7 + TX 环 + TI 中断），而本镜像把 UART1 挪到了
 *   P3.0/P3.1、波特率 19200、ES=0 全轮询 —— 调过去只会「发得出去但主机在
 *   P3.1 上什么都收不到」，比不调更难查。
 *
 *   改为复用本文件自带的全轮询收发。保留 SOFT 字样的横幅是为了让历史
 *   日志还能对上（那个坑记在 .skills/bisect-image-must-be-true-subset.md
 *   里：脚手架自己的缺陷会被误判成被测代码的缺陷）。
 * ------------------------------------------------------------------ */
void softUartTestRun(void)
{
    uartBringupInit();

    /* 先打一行确定性的。 */
    uartBringupWriteText("SOFT begin\r\n");

    uartBringupLoop("SOFT AM32-AI8051U soft=", " soft=P3.0/P3.1\r\n");
}
#endif /* ESC_UART_SOFT_TEST */

#endif /* ESC_UART_BRINGUP || ESC_UART_SOFT_TEST */
