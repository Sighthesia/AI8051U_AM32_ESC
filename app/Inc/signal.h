/*
 * signal.h —— 输入捕获
 *
 * 上游蓝本：docs/ref/AM32/Inc/signal.h
 * 归属：代理 B（AM32 源移植层）。
 *
 * ==================================================================== *
 * 本板没有输入捕获外设（网表：P0.0-P0.5 是三相栅极驱动、P1.6/P1.7 是控制总线）
 * ==================================================================== *
 *
 * 上游 signal.c 的全部实质内容都依赖 `dma_buffer[]` —— 那是定时器输入捕获
 * 的 DMA 环形缓冲（servoPwm / dshot 都从它读边沿时刻）。本板：
 *   · dshot 整段删除（设计书 §5.2.6）
 *   · servoPwm 的输入捕获由 app/Mcu/8051u/Src/input.c 的空桩顶上，
 *     getInputPinState() 恒返回 0（油门未输入）
 *   · 节流唯一来源是控制串口，注入点见 app/Src/main.c 的 USE_ADC_INPUT 段
 *     与 app/Src/esc_serial.c
 *
 * 所以 app/Src/signal.c 只保留 common.h 里被 extern 的那一组状态变量，
 * detectInput() 变空实现。
 *
 * ⚠ `transfercomplete()` 刻意**不**在这里定义：硬件层
 *   app/Mcu/8051u/Src/input.c 已经提供了空实现（它就是那个 DMA 完成回调的
 *   位置）。两处都定义会撞重复符号。
 *
 * ⚠ servo_low_threshold / servo_high_threshold 在上游是 uint16_t（µs 标度，
 *   上游 computeServoInput 拿脉宽去比），**本板仍保留 uint16_t**，
 *   定义在 app/Src/main.c。上游 eeprom 里那四个 servo 字段才是 uint8_t
 *   （0..255 存储标度），换算在 loadEEpromSettings() 里做。
 *   节流走串口后 servo_low/high_threshold 不参与判定（setInput 的
 *   bi_direction 分支只看 servo_dead_band），保留只是为了接口完整。
 */
#ifndef INC_SIGNAL_H_
#define INC_SIGNAL_H_

#include "main.h"
#include "nstdint.h"

extern volatile char out_put;
extern volatile char inputSet;
extern char dshot;
extern volatile char servoPwm;
extern volatile char send_telemetry;
extern volatile int16_t degrees_celsius;

/* ⚠ 必须与 adc.h / adc.c 的声明逐字一致（含 volatile）：同一个对象的两处
 *   声明限定符不一致，C251 报 C102。ADC 中断写、main() 读，跨执行上下文。
 *   由 tools/verify-isr-shared-state.py 锁住。 */
extern volatile uint16_t ADC_raw_volts;
extern uint16_t servo_low_threshold;  /* anything below this point considered 0 */
extern uint16_t servo_high_threshold; /* anything above this point considered 2000 */
extern uint16_t servo_neutral;
extern uint8_t servo_dead_band;

/* 无输入捕获外设在跑，恒为空。保留是为了让照抄上游的调用点能编译。 */
void detectInput(void);

#endif /* INC_SIGNAL_H_ */
