/*
 * adc.h —— 电流 / 母线电压采样
 *
 * 契约形状对齐 docs/ref/AM32/Mcu/g431/Inc/ADC.h。
 * 参考实现：docs/ref/Icey7122_AM32_AI8051U/.../Mcu/8051u/Src/adc.c
 *
 * 归属：代理 A（硬件层）。
 */
#ifndef INC_8051U_ADC_H_
#define INC_8051U_ADC_H_

#include "main.h"
#include "targets.h"

/* ADC_CHS[3:0]（手册 §21.1.1），与 targets.h 的 *_ADC_CHANNEL 同值，
 * 这里再给一份是因为 adc.c 需要按「下一个通道」轮换。 */
#define ADC_CHANNEL_CURRENT   0x0EU   /* P0.6 = ADC14，INA180A2 × 1mΩ */
#define ADC_CHANNEL_VOLTAGE   0x00U   /* P1.0 = ADC0，33k/4.7k 分压     */

/* 采样结果。12 位右对齐（ADCCFG.RESFMT = 1），故 0..4095。
 * 由 ADC 中断（向量 5）更新，AM32 移植层在 1kHz PID 里读。
 *
 * ⚠⚠ 跨执行上下文：写者是 ADC 中断（adc.c 的 ADC_IRQHandler_body），
 *   读者是 main() 的 PROCESS_ADC_FLAG 分支（battery_voltage / 限流）。
 *   没有 volatile 时 C251 可以把它留在寄存器里跨过整个 1kHz 分支，
 *   于是限流读到的可能是几百微秒前的旧采样 —— 而这条路径决定功率级
 *   放不放行。定义与**每一处 extern 视图**（含 app/Inc/signal.h）必须一致，
 *   由 tools/verify-isr-shared-state.py 锁住。 */
extern volatile uint16_t ADC_raw_volts;
extern volatile uint16_t ADC_raw_current;

/* 本次 ADC 中断处理的是哪个通道（诊断用；0 = 电压，1 = 电流） */
extern volatile uint8_t adc_channel_index;

/* 原始 ADC 寄存器快照（调试用）。有了它就能直接判别对齐方式：
 *   右对齐 → ADC_RES 的高 4 位恒为 0，ADC_RESL 低 8 位是 D7..D0
 *   左对齐 → ADC_RESL 的低 4 位恒为 0
 * adc_dbg_cfgfmt 是 ADCCFG 回读，用来看 RESFMT(bit5) 写进去到底生效没有。 */
extern volatile uint8_t adc_dbg_res_hi;
extern volatile uint8_t adc_dbg_res_lo;
extern volatile uint8_t adc_dbg_cfgfmt;

extern void ADC_Init(void);

/* ADC 中断服务体的实体（真正的 `interrupt 5` 包装在 stc8051u_it.c）。
 * 拆成两半是因为 C251 的 interrupt 函数必须直接写在 ISR 名字上。 */
extern void ADC_IRQHandler_body(void);

/* 上游 ADC.h 里的名字，本板由 ADC 中断直接填变量，不需要回调。
 * 保留空实现是为了让照抄上游的代码能编译。 */
extern void ADC_DMA_Callback(void);
extern void Activate_ADC_DMA(void);

#endif /* INC_8051U_ADC_H_ */
