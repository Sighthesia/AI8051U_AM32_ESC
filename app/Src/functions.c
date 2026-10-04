/*
 * functions.c —— 通用小函数
 *
 * 上游蓝本：docs/ref/AM32/Src/functions.c
 * 归属：代理 B（AM32 源移植层）。
 *
 * map() 与两个 CRC 函数**逐字照抄**，唯一改动是形参名字（data → buf）
 * 和 int → int32_t（见 functions.h 的说明）。map 内部的 `const long`
 * 在 C251 上本来就是 32 位，与 ARM 一致，不需要任何额外处理。
 *
 * get_timer_us16() 那一段 `#if defined(STMICRO)/GIGADEVICES/ARTERY/NXP/WCH
 * #else #error unsupported MCU #endif` 整段删除（设计书 §5.2.1）：
 * 上游靠一个「没人用的自由运行 µs 计时器」实现 delayMicros。本板
 * T0=换相定时器、T1=换相间隔、T2=UART 波特率、T4=20kHz 主循环，
 * T3 的模式位在厂商头里没有出处（TMOD 高 4 位是 T1），所以**不占用任何
 * 定时器**，delayMicros 改成软件忙等。
 */
#include "functions.h"
#include "peripherals.h"
#include "targets.h"
#include "nstdint.h"
#include "common.h"   /* 必须最后：里面有对 targets.h 的 #undef */

/* ------------------------------------------------------------------ *
 * map —— 上游 docs/ref/AM32/Src/functions.c:22-40，逐字照抄
 * ------------------------------------------------------------------ */
long map(long x, long in_min, long in_max, long out_min, long out_max)
{
    if (x >= in_max) {
        return out_max;
    }
    if (x <= in_min) {
        return out_min;
    }
    if (in_min > in_max) {
        return map(x, in_max, in_min, out_max, out_min);
    }
    if (out_min == out_max) {
        return out_min;
    }
    {
        const long in_mid  = (in_min + in_max) >> 1;
        const long out_mid = (out_min + out_max) >> 1;

        if (in_min == in_mid) {
            return out_mid;
        }
        if (x <= in_mid) {
            return map(x, in_min, in_mid, out_min, out_mid);
        } else {
            return map(x, in_mid + 1, in_max, out_mid, out_max);
        }
    }
}

/* ------------------------------------------------------------------ *
 * getAbsDif —— 上游 docs/ref/AM32/Src/functions.c:42-49，
 * 函数体逐字照抄；形参 int → int32_t（ARM 上 int 是 32 位）
 * ------------------------------------------------------------------ */
uint32_t getAbsDif(int32_t number1, int32_t number2)
{
    int32_t result = number1 - number2;

    if (result < 0) {
        result = -result;
    }
    return (uint32_t)result;
}

/* ------------------------------------------------------------------ *
 * delayMicros —— 纯软件忙等
 *
 * 为什么不用定时器：
 *   T0/T1/T2/T4 全部被硬件层占用（换相 / 换相间隔 / 波特率 / 20kHz），
 *   T3 的模式位在本芯片上没有可靠出处：厂商头 stc8051u_32bit.h 把 TMOD
 *   的高 4 位命名为 T1_GATE/T1_CT/T1_M1/T1_M0，而 T4T3M 只有
 *   T3R/T3_CT/T3x12/T3CLKO，没有 T3 的 M1:M0 —— 也就是说 T3 到底是
 *   几号模式取决于一个我们查不到的位。上一轮移植正因为 T3 没配置好，
 *   `while(!T3IF)` 死等，整个引导 LED 卡死（见 git 6442e54）。
 *   宁可慢一点也不碰未知寄存器。
 *
 * 标定：DELAY_MICROS_PER_TICK 是「一个内层轮次折合多少微秒」。
 * 40MHz 1T 下 1µs = 40 个时钟，一个 16 位 DEC/JNZ 轮次大约 8 个时钟，
 * 所以估算值取 3（≈24 时钟，偏高估 → 延时偏长，偏保守）。
 * **上板后必须用示波器量一个已知长度**（例如 delayMillis(100)），
 * 按 实际µs/轮 改这一个常数，契约 AC-02 要求误差 < 5%。
 * ------------------------------------------------------------------ */
#ifndef DELAY_MICROS_PER_TICK
#define DELAY_MICROS_PER_TICK  3U
#endif

void delayMicros(uint32_t micros)
{
    uint16_t ticks;

    while (micros >= (uint32_t)DELAY_MICROS_PER_TICK) {
        ticks = (uint16_t)(micros / (uint32_t)DELAY_MICROS_PER_TICK);
        if (ticks > 255U) {
            ticks = 255U;
        }
        micros -= (uint32_t)ticks * (uint32_t)DELAY_MICROS_PER_TICK;
        /* ⚠ 每轮末尾喂狗，不是靠 delayMillis() 每毫秒喂一次。
         *
         * 实测故障：固件每 ≈533ms 重启一次，且 NVIC_SystemReset() 的两条
         * 判据都没打出 RST 诊断行 —— 复位来自**看门狗溢出**。
         * 根因链条：
         *   1. playStartupTune() / playInputTune() 首行 __disable_irq()，
         *      分别制造 600ms / 300ms 的关中断窗口；
         *   2. 期间唯一的喂狗点是 delayMillis() 循环末尾那一句，而它每次
         *      只隔 delayMicros(1000) —— 若该函数真实耗时 ≫ 1µs×1000
         *      （DELAY_MICROS_PER_TICK 是估算值，未经示波器标定），
         *      喂狗间隔就可能超过看门狗超时；
         *   3. 更要紧的是把「每轮 255 tick」当成最小喂狗单位后，
         *      一个 delayMillis(200) 内部有 ~200 轮，轮与轮之间毫无喂狗。
         *
         * 现在每轮喂一次，喂狗间隔的上界就是单轮耗时（约 255 tick），
         * 与调用方传多大的 micros 无关 —— 这才是可预测的。
         * 注意：喂狗只是让「延时一定返回」，不会掩盖真正的死循环，
         * 因为死循环不会退出 delayMicros()，而退出后不喂就会溢出。 */
        RELOAD_WATCHDOG_COUNTER();
        while (ticks != 0U) {
            ticks--;
        }
    }
    /* 余数（0 < micros < 3µs）：跑一个最短轮次。delayMicros(1) 不会被
     * 优化掉，因为 ticks 是运行时才确定的。 */
    if (micros != 0UL) {
        ticks = 1U;
        while (ticks != 0U) {
            ticks--;
        }
    }
}

/* ------------------------------------------------------------------ *
 * delayMillis —— 上游 docs/ref/AM32/Src/functions.c:98-110
 *
 * ⚠ 比上游多了一行 RELOAD_WATCHDOG_COUNTER()，这是**必须**的：
 *   上游的看门狗（IWDG，窗口 ~85ms @170MHz）由 tenKhzRoutine 每 50µs 喂一次，
 *   所以 300ms 的阻塞延时不会出事。本板 targets.h 的 ESC_WATCHDOG_PS = 4，
 *   40MHz 下溢出时间约 157ms（ESC_WATCHDOG_PS=7，推导见 targets.h），
 *   **比 playInputTune() 的 3×100ms 还短**。tenKhzRoutine 并不喂狗
 *   （上游只在 main() 与音效里喂），而 playInputTune() / playInputTune2()
 *   / playStartupTune() 都是先 __disable_irq() 再 delayMillis()，
 *   于是在解锁流程里必然被看门狗复位。
 *   喂狗加在这里是最小侵入：任何长时间阻塞的路径都自动被覆盖，
 *   且「延时一定会返回」，不会把真正的死循环伪装成正常运行。
 * ------------------------------------------------------------------ */
void delayMillis(uint32_t millis)
{
    while (millis > 0UL) {
        delayMicros(1000UL);
        RELOAD_WATCHDOG_COUNTER();
        millis--;
    }
}

/* ------------------------------------------------------------------ *
 * CRC8 —— 上游 docs/ref/AM32/Src/functions.c:109-127，逐字照抄
 * 只把 `Buf` 改成 `buf`（C251 的标识符大小写敏感，且 Buf 无特殊含义）。
 * ------------------------------------------------------------------ */
uint8_t update_crc8(uint8_t crc, uint8_t crc_seed)
{
    uint8_t crc_u;
    uint8_t i;

    crc_u = crc;
    crc_u ^= crc_seed;
    for (i = 0; i < 8; i++) {
        crc_u = (crc_u & 0x80) ? (uint8_t)(0x7 ^ (crc_u << 1)) : (uint8_t)(crc_u << 1);
    }
    return (crc_u);
}

uint8_t get_crc8(uint8_t *buf, uint8_t bufLen)
{
    uint8_t crc = 0;
    uint8_t i;

    for (i = 0; i < bufLen; i++) {
        crc = update_crc8(buf[i], crc);
    }
    return (crc);
}
