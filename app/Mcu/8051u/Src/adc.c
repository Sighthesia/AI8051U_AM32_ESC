/*
 * adc.c —— 电流（P0.6 / ADC14）与母线电压（P1.0 / ADC0）采样
 *
 * 蓝本：docs/ref/Icey7122_AM32_AI8051U/.../Mcu/8051u/Src/adc.c
 * 参考：旧工程 git 历史 e302449 的已验证本实现（本版本做了同样的
 *      时序/对齐坑注释保留，只替换了通道常量名与调试快照）
 * 寄存器依据：手册 §21（ADC）与 §27.9.6（PWMA_TRGO 触发 ADC）
 */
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

/* ⚠⚠ 初值必须是 **1**，不是 0。
 *
 * adc_channel_index 的语义是「本次中断要写进哪个变量」：0→ADC_raw_volts，
 * 1→ADC_raw_current。而 ADC_Init() 装进 ADC_CONTR 的**首个**通道是
 * CURRENT_ADC_CHANNEL（电流）。初值若为 0，则第 1 拍（电流）会被当成电压
 * 写进 ADC_raw_volts；头两拍 battery_voltage 拿到的就是电流通道的值。
 * 初值 1：第 1 拍（电流）→ ADC_raw_current，第 2 拍（电压）→
 * ADC_raw_volts，从第一拍起就对齐。 */
static volatile uint8_t adc_channel_index = 1;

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

    /* 手册 §21.1.1 ADC_CONTR：
     *   b7 ADC_POWER = 1  上电 ADC 电源
     *   b6 ADC_START       软件启动（硬件触发时不用）
     *   b5 ADC_FLAG        转换完成标志，必须软件清
     *   b4 ADC_EPWMT = 1   PWM 实时触发
     *   b3:b0 ADC_CHS      通道选择
     * 手册同处要求：开 ADC 电源后要等约 1ms 内部电源稳定才能工作。 */
    ADC_CONTR = (unsigned char)(0x80 | 0x10 | CURRENT_ADC_CHANNEL);
    halDelayMs(2);

    /* 手册 §21.1.2 ADCCFG：b5 RESFMT = 1 → 结果右对齐
     *   ADC_RES[3:0] = D11..D8，ADC_RESL[7:0] = D7..D0
     * b3:b0 SPEED = 15 → F_ADC = SYSclk/2/16 = 1.5MHz（见手册 §21.3.1
     * 建议 12 位不高于 800kHz，48MHz 下达不到，噪声靠 AM32 侧滑动窗口压）。
     * ⚠⚠ RESFMT 必须显式置 1，否则 12 位结果是左对齐，下面的读取假设全错。 */
    ADCCFG = 0x20 | 0x10 | 0x0F;

    /* 手册 §21.1.4 ADCTIM：CSSETUP=0，CSHOLD=01(2)，SMPDUTY=01111(16)
     * → 0x2F。一次 12 位转换约 21µs（48MHz 下的估算，待示波器核对），
     * 一个 PWM 周期 50µs（20kHz），
     * 所以两个通道轮换，每通道 12kHz，对 1kHz 电流环绰绰有余。 */
    ADCTIM = 0x2F;

    EADC  = 1;      /* IE[5]，使能 ADC 中断（向量 5） */
    /* 优先级位对写作 (PADCH, PADC)，2 级 = (0,1)。ADC 与 UART1 同级
     * → 互不抢占（见 stc8051u_it.c 的分配表）。显式写 PADCH=0，不依赖
     *   复位值。 */
    PADC  = 1;
    PADCH = 0;

    ADC_FLAG = 0;
#endif
}

/* 由 stc8051u_it.c 的 ADC_IRQHandler（向量 5）调用。
 *
 * 手册 §13.5.17 的范例：进中断先 ADC_FLAG = 0 清标志，再读
 * ADC_RES/ADC_RESL。两个通道轮换：转完一个就把 ADC_CHS 指向另一个，
 * EPWMT 保持 1，于是下一个 PWM 更新事件继续触发。 */
void ADC_IRQHandler_body(void)
{
    /* ⚠⚠ sample 必须是 uint16_t。12 位结果需要 12 位，写成 uint8_t 会把
     *   D11..D8 整段截掉（D11..D8 全丢，读数约实际值 1/16）。 */
    uint16_t sample;
    uint8_t next;

    ADC_FLAG = 0;

    sample = (uint16_t)((((uint8_t)ADC_RES) & 0x0F) << 8);
    sample = (uint16_t)(sample | (uint16_t)ADC_RESL);

    if (adc_channel_index) {           /* 刚转完电流 */
        ADC_raw_current = sample;
        adc_channel_index = 0;
        next = VOLTAGE_ADC_CHANNEL;
    } else {                            /* 刚转完电压 */
        ADC_raw_volts   = sample;
        adc_channel_index = 1;
        next = CURRENT_ADC_CHANNEL;
    }

    ADC_CONTR = (unsigned char)(0x80 | 0x10 | next);
}
