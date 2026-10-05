/*
 * adc.c —— 电流（P0.6 / ADC14）与母线电压（P1.0 / ADC0）采样
 *
 * 蓝本：docs/ref/Icey7122_AM32_AI8051U/.../Mcu/8051u/Src/adc.c
 * 寄存器依据：手册 §21（ADC）与 §27.9.6（PWMA_TRGO 触发 ADC）
 *
 * 归属：代理 A（硬件层）。
 */
#include "adc.h"
#include "main.h"
#include "targets.h"
#include "peripherals.h"

/* ⚠⚠ volatile 是**必需**的，不是风格问题：这里是 ADC 中断（向量 5）
 * 唯一的存储，写者是中断、读者是 main() 的 1kHz 分支（battery_voltage /
 * 限流）。缺了 volatile，C251 可以在 main() 里把读数缓存进寄存器跨过整个
 * 分支，限流就会作用在过期采样上。
 * 契约见 app/Mcu/8051u/Inc/adc.h 与 tools/verify-isr-shared-state.py。 */
volatile uint16_t ADC_raw_volts    = 0;
volatile uint16_t ADC_raw_current  = 0;
/* ⚠⚠ 初值必须是 **1**，不是 0。
 *
 * adc_channel_index 的语义是「本次中断要写进哪个变量」：0→ADC_raw_volts，
 * 1→ADC_raw_current。而 ADC_Init() 装进 ADC_CONTR 的**首个**通道是
 * ADC_CHANNEL_CURRENT（电流）。初值若为 0，则第 1 拍（电流）会被当成电压
 * 写进 ADC_raw_volts，第 2 拍（仍是电流）才写进 ADC_raw_current，
 * **头两拍 battery_voltage 拿到的是电流通道的值**；第 3 拍起才对齐。
 *
 * 初值设 1：第 1 拍（电流）→ ADC_raw_current，第 2 拍（电压）→
 * ADC_raw_volts，从第一拍起就对齐。
 *
 * ⚠ 但**索引与通道的对应必须始终成立**：每次写 ADC_CONTR 换通道时，
 *   都要保证下次中断里 index 与「本次转完的通道」匹配。
 *   若两者错位，battery_voltage 会长期读到另一个通道 —— 而母线电压与
 *   电流通道的电压范围差好几倍，这种错位**不会有任何编译或运行时报错**。 */
volatile uint8_t adc_channel_index = 1;

/* 原始寄存器快照，供调试串口诊断直接读出「硬件到底返回了什么」。
 * 有了它就不必再从 battery_voltage 反推：左对齐时 ADC_RESL 的低 4 位
 * 恒为 0、右对齐时 ADC_RES 的高 4 位恒为 0，一眼可辨。 */
volatile uint8_t adc_dbg_res_hi = 0xFF;
volatile uint8_t adc_dbg_res_lo = 0xFF;
volatile uint8_t adc_dbg_cfgfmt = 0xFF;

void ADC_Init(void)
{
    /* 引脚已在 GPIO_Init() 里配成 GPIO_Mode_AIN（P0.6 / P1.0 高阻 + 关数字输入）。
     * 手册 §21.1.1 特别要求这两点，务必保持。 */

    /* 手册 §21.1.1 ADC_CONTR：
     *   b7 ADC_POWER = 1  上电 ADC 电源
     *   b6 ADC_START       软件启动（硬件触发时不用）
     *   b5 ADC_FLAG        转换完成标志，必须软件清
     *   b4 ADC_EPWMT = 1   PWM 实时触发
     *   b3:b0 ADC_CHS      通道选择
     * ⚠ 手册同处要求：开 ADC 电源后要等约 1ms 内部电源稳定才能工作。 */
    ADC_CONTR = (unsigned char)(0x80 | 0x10 | ADC_CHANNEL_CURRENT);
    halDelayMs(2);

    /* 手册 §21.1.2 ADCCFG：b5 RESFMT = 1 → 结果右对齐
     *   ADC_RES[3:0] = D11..D8，ADC_RESL[7:0] = D7..D0
     * b3:b0 SPEED = 15 → F_ADC = SYSclk/2/16 = 20MHz/16 = **1.25MHz**
     *
     * ⚠⚠ 手册 §21.3.1 建议 12 位 ADC 速度不高于 800kHz。这颗芯片在 40MHz
     *   下做不到：F_ADC = SYSclk/2/(SPEED+1)，SPEED 最大 15，
     *   最低就是 40e6/2/16 = 1.25MHz。要压到 800kHz 需要 SYSclk ≤ 25.6MHz。
     *   这是**芯片 + 40MHz 时钟的硬限制**，不是配置错误。
     *   缓解办法：靠 AM32 自己的多采样平均（main.c 的 readings[50] 滑动窗口
     *   + 1kHz PID 读取）压噪声，本工程不再叠加硬件平均。 */
    /* ⚠⚠⚠ RESFMT（ADCCFG bit5 = 0x20）决定 12 位结果怎么摆：
     *   0 = **左对齐** → ADC_RES = T>>4（高 8 位），ADC_RESL = (T&0xF)<<4
     *   1 = **右对齐** → ADC_RES 低 4 位 = D11..D8，ADC_RESL = D7..D0
     * 本工程按**右对齐**读（见 ADC_IRQHandler_body），所以必须显式置 1。
     *
     * 原先写的是 `ADCCFG = 0x10 | 0x0F` = 0x1F，**bit5 = 0**，
     * 与下面读取代码的假设正好相反。参考工程同样是右对齐：
     *   docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/adc.c:15
     *       RESFMT = 1;   //RESFMT(1):RIGHT-JUSTIFIED
     */
    ADCCFG = 0x20 | 0x10 | 0x0F;

    /* 手册 §21.1.4 ADCTIM：b7 CSSETUP=0，b6:b5 CSHOLD=01(2)，b4:b0 SMPDUTY=01111(16)
     * → 0x2F。手册要求 SMPDUTY ≥ 0b01010(10)，本值取 16。
     * 一次 12 位转换 = 2*(SPEED+1)*[(CSSETUP+1)+(CSHOLD+1)+(SMPDUTY+1)+12]
     *                = 2*16*(1+2+16+12) = 992 个 SYSclk = **24.8µs**
     * 一个 PWM 周期是 41.7µs，所以每个周期只能转一次 —— 于是两个通道轮换，
     * 每通道 12kHz，对 1kHz 的电流环绰绰有余。
     *
     * 采样时刻：ADC_EPWMT 触发点 = 更新事件（计数器溢出回绕，见 PWMA_Init
     * 里 CR2.MMS=010）。回绕瞬间 CNT 归 0，OCnREF 变高、高边刚开通，
     * 再经 (CSSETUP+SMPDUTY) = 17 个 ADC 时钟 ≈ 13.6µs 才真正取样，
     * 即 PWM 周期开始后约 15µs 处。占空比低于约 64% 时这个取样点落在
     * 高边导通区间内，对 50mV/A 的 INA180 读数是有效的。
     * 若实测电流波形不对，第一个要试的就是把占空比上限压到 60% 以下。 */
    ADCTIM = 0x2F;

    EADC  = 1;      /* IE[5]，使能 ADC 中断（向量 5） */
    /* 优先级位对写作 (PADCH, PADC)，语义与其它源一致：
     *   00 → 0 级   01 → 1 级   10 → **2 级**   11 → 3 级
     * 所以 `PADC=1, PADCH=0` = 2 级。
     * ⚠ 早先这里只写 PADC、注释还写「PADC 只有 1 位」—— **ADC 是有两级位的**
     *   （`PADCH = IPH^5`，见 stc8051u_32bit.h:244），只是恰好与 ADC 同组的
     *   UART1 都在 2 级才没出事。**显式写 PADCH=0**，别让这个级别依赖复位值 ——
     *   ADC 与 UART1 共用寄存器组 1，两者同级才互不抢占（见 stc8051u_it.c）。 */
    PADC  = 1;
    PADCH = 0;

    ADC_FLAG = 0;
}

/* 由 stc8051u_it.c 的 ADC_IRQHandler（向量 5）调用。
 *
 * 手册 §13.5.17 的范例：进中断先 ADC_FLAG = 0 清标志，再读 ADC_RES/ADC_RESL。
 * 这里是 2 个通道轮换：转完一个就把 ADC_CHS 指向另一个，EPWMT 保持 1，
 * 于是下一个 PWM 更新事件继续触发。
 *
 * ⚠ 写 ADC_CONTR 时 ADC_EPWMT 必须仍为 1，否则后面就不再有触发。
 *   ADC_FLAG 位写 0 是「无影响」（手册 §21.1.1），所以整字节重写是安全的。 */
void ADC_IRQHandler_body(void)
{
    /* ⚠⚠ sample 必须是 uint16_t。12 位 ADC 结果需要 12 位，原先写成
     *   uint8_t → 下面 `<< 8` 得到的 0xA00 被截成 0x00，**D11..D8 全丢**，
     *   读到的只剩低 8 位（约实际值的 1/16）。
     *
     *   实测症状：母线 25.2V、引脚 3.21V（分压比 8.021 完全正确），
     *   而 battery_voltage 读成 108（即 1.08V，差 ~23 倍）。
     *   连带后果（全部是静默的）：
     *     · cell_count = battery_voltage/370 = 0 → 解锁时那串播音不执行
     *       → signaltimeout 无人清零 → 2.7 秒一次软件复位；
     *     · cell_count=0 让 `battery_voltage < cell_count * low_cell_volt_cutoff`
     *       恒不成立 → **低压保护被静默关掉**；
     *     · ADC_raw_current 同样只剩 8 位 → 电流采样全错、限流失效。
     *
     *   12 位结果右对齐：ADC_RES 低 4 位 = D11..D8，ADC_RESL 全 8 位 = D7..D0。 */
    uint16_t sample;
    uint8_t next;

    ADC_FLAG = 0;

    sample = (uint16_t)((((uint8_t)ADC_RES) & 0x0F) << 8);
    sample = (uint16_t)(sample | (uint16_t)ADC_RESL);

    adc_dbg_res_hi = (uint8_t)ADC_RES;
    adc_dbg_res_lo = (uint8_t)ADC_RESL;
    adc_dbg_cfgfmt = (uint8_t)ADCCFG;

    if (adc_channel_index) {           /* 刚转完电流 */
        ADC_raw_current = sample;
        adc_channel_index = 0;
        next = ADC_CHANNEL_VOLTAGE;
    } else {                            /* 刚转完电压 */
        ADC_raw_volts   = sample;
        adc_channel_index = 1;
        next = ADC_CHANNEL_CURRENT;
    }

    ADC_CONTR = (unsigned char)(0x80 | 0x10 | next);
}

/* 上游 ADC.h 的接口，本板由 ADC 中断直接填变量，这两个是空实现。
 * 保留是为了让照抄上游的代码能编译。 */
void ADC_DMA_Callback(void)
{
}

void Activate_ADC_DMA(void)
{
}
