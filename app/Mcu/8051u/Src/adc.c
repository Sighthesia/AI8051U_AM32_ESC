/*
 * adc.c —— 电流（P0.6 / ADC14）与母线电压（P1.0 / ADC0）采样
 *
 * 蓝本：docs/ref/Icey7122_AM32_AI8051U/.../Mcu/8051u/Src/adc.c
 * 参考：Seekfree AI8051U SDK `zf_driver_adc.c`（软件启动 + 等待完成标志）、
 *       docs/ref/AI8051U_BLDC_Project 的电池采样例程
 * 寄存器依据：手册 §21（ADC）、§13.5.17（ADC 中断范例）
 *
 * ⚠⚠ 采样方式：**软件启动**，不是 PWM 触发。
 *
 * 原实现用 `ADC_CONTR.ADC_EPWMT = 1`（PWM 实时触发，以 CR2.MMS=010 的 TRGO
 * 作触发源）并靠中断轮换通道 —— 实测**一次转换都没有发生**：
 * `ADC_raw_volts` 永远是初值 0xFFFF、`@1 status` 的 `v=0`、`actual_current`
 * 恒 0 → **电流限制完全失效** → 一带载就过流（2026-10-14 定位）。
 * ⚠ 而 `ADC_EPWMT` 在仓库内所有参考工程（Seekfree SDK、AI8051U BLDC 例程、
 * Icey7122）里**只出现在头文件的位定义中，从无代码使用** —— 该路径没有先例。
 *
 * 现改为 SDK/例程验证过的做法：**软件启动 + 完成中断取结果**，节拍由 20kHz
 * 循环给（`ADC_StartNextConversion()` 每 tick 调一次，两通道交替 → 每通道
 * ≈10kHz，对 1kHz 电流环绰绰有余）。
 */
#include "targets.h"
#if !ESC_MINIMAL_ENGINE
#include "adc.h"
#include "main.h"
#include "targets.h"

/* ⚠⚠ volatile 是**必需**的，不是风格问题：这里是 ADC 中断（向量 5）
 * 唯一的存储，写者是中断、读者是 AM32 移植层 1kHz 分支（battery_voltage /
 * 限流）。缺了 volatile，C251 可以在读路径里把读数缓存进寄存器跨过整个
 * 分支，限流就会作用在过期采样上。 */
/* 0xFFFF marks "no completed voltage conversion yet"; a real ADC sample is 12-bit. */
volatile uint16_t ADC_raw_volts   = 0xFFFFU;
volatile uint16_t ADC_raw_current = 0;

static volatile uint8_t adc_next_channel = CURRENT_ADC_CHANNEL;  /* 下一次要转的 */
static volatile uint8_t adc_pending_channel = 0xFFU;             /* 正在转的；0xFF=空闲 */
static volatile uint8_t adc_wait_ticks = 0;                      /* 卡住兜底 */

/* 由 20kHz 循环每 tick 调一次。上一次转换未完成就先等；等太久（约 5ms）就
 * 重起一次，避免一次丢中断把 ADC 永久卡死。 */
void ADC_StartNextConversion(void)
{
    uint8_t channel;

    if (adc_pending_channel != 0xFFU) {
        if (adc_wait_ticks < 100U) {
            adc_wait_ticks++;
            return;
        }
    }
    channel = adc_next_channel;
    adc_next_channel = (channel == CURRENT_ADC_CHANNEL) ?
                       VOLTAGE_ADC_CHANNEL : CURRENT_ADC_CHANNEL;
    adc_pending_channel = channel;
    adc_wait_ticks = 0;
    /* b7 ADC_POWER + b6 ADC_START（软件启动）+ 通道号；清掉完成标志。 */
    ADC_CONTR = (unsigned char)(0x80 | 0x40 | channel);
}

void ADC_Init(void)
{
#if (ESC_DEBUG_UART_ENABLE || ESC_POWER_BRINGUP_ENABLE) && !ESC_TMP_PROD_CONSOLE
    /* Service images have no PWM trigger and do not need ADC interrupts. */
    ADC_CONTR = 0x00;
    EADC = 0;
    return;
#else
    /* 引脚已在 GPIO_Init() 里配成模拟输入（P0.6 / P1.0 高阻 + 关数字输入）。
     * 手册 §21.1.1 特别要求这两点，务必保持。 */

    /* 手册 §21.1.1 ADC_CONTR：只上电，b6 ADC_START 与 b4 ADC_EPWMT 都不置。
     * 转换由 ADC_StartNextConversion() 逐次软件启动。 */
    ADC_CONTR = 0x80;
    halDelayMs(2);                   /* 开 ADC 电源后约 1ms 内部电源才稳定 */

    /* 手册 §21.1.2 ADCCFG：b5 RESFMT = 1 → 结果右对齐
     *   ADC_RES[3:0] = D11..D8，ADC_RESL[7:0] = D7..D0
     * b3:b0 SPEED = 15 → F_ADC = SYSclk/2/16 = 1.5MHz（见手册 §21.3.1
     * 建议 12 位不高于 800kHz，48MHz 下达不到，噪声靠 AM32 侧滑动窗口压）。
     * ⚠⚠ RESFMT 必须显式置 1，否则 12 位结果是左对齐，下面的读取假设全错。 */
    ADCCFG = 0x20 | 0x10 | 0x0F;

    /* 手册 §21.1.4 ADCTIM：CSSETUP=0，CSHOLD=01(2)，SMPDUTY=01111(16)
     * → 0x2F。一次 12 位转换约 21µs（48MHz 下的估算，待示波器核对）。 */
    ADCTIM = 0x2F;

    EADC  = 1;      /* IE[5]，使能 ADC 中断（向量 5） */
    /* 优先级位对写作 (PADCH, PADC)，2 级 = (0,1)。ADC 与 UART1 同级
     * → 互不抢占（见 stc8051u_it.c 的分配表）。显式写 PADCH=0，不依赖
     *   复位值。 */
    PADC  = 1;
    PADCH = 0;

    ADC_FLAG = 0;
    adc_pending_channel = 0xFFU;
    adc_next_channel = CURRENT_ADC_CHANNEL;
    adc_wait_ticks = 0;
#endif
}

/* 由 stc8051u_it.c 的 ADC_IRQHandler（向量 5）调用。
 *
 * 手册 §13.5.17 的范例：进中断先 ADC_FLAG = 0 清标志，再读
 * ADC_RES/ADC_RESL。启动与通道选择由 ADC_StartNextConversion() 负责。 */
void ADC_IRQHandler_body(void)
{
    /* ⚠⚠ sample 必须是 uint16_t。12 位结果需要 12 位，写成 uint8_t 会把
     *   D11..D8 整段截掉（D11..D8 全丢，读数约实际值 1/16）。 */
    uint16_t sample;

    ADC_FLAG = 0;

    sample = (uint16_t)((((uint8_t)ADC_RES) & 0x0F) << 8);
    sample = (uint16_t)(sample | (uint16_t)ADC_RESL);

    if (adc_pending_channel == VOLTAGE_ADC_CHANNEL) {
        ADC_raw_volts = sample;
    } else if (adc_pending_channel == CURRENT_ADC_CHANNEL) {
        ADC_raw_current = sample;
    }
    adc_pending_channel = 0xFFU;      /* 空闲，等下一个 tick 再起 */
    adc_wait_ticks = 0;
}
#endif /* !ESC_MINIMAL_ENGINE */
