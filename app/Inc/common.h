/*
 * common.h —— AM32 移植层公共头
 *
 * 上游蓝本：docs/ref/AM32/Inc/common.h
 * 归属：代理 B（AM32 源移植层）。
 *
 * 与上游的差异（每条都是硬件适配，不改控制律）：
 *   1. <stdint.h> → "nstdint.h"：C251 没有标准库，用本工程的固定宽度类型
 *      （nstdint.h 里 int = 16 位、long = 32 位，见其文件头注释）。
 *   2. #pragma once → include guard：C251 认 #pragma，但守卫更保险。
 *   3. `int e_com_time` → `int32_t`：上游的 int 在 ARM 上是 32 位，
 *      装的是「6 个换相间隔之和」，C251 的 int 只有 16 位会直接回绕。
 *   4. 删掉 dma_buffer / send_extended_dshot / current_EXTI_LINE /
 *      各家的 current_GPIO_PORT：分别是 DMA 接收缓冲（无输入捕获）、
 *      扩展 DShot、无 EXTI 换相、别的芯片的寄存器指针。本板都没有。
 *   5. 删掉 `#if defined(NEED_INPUT_READY) || defined(NXP)` 的 input_ready
 *      守卫：main.c 顶部无条件 #define NEED_INPUT_READY（节流走串口），
 *      所以条件恒真，留着只会让人以为它可能不存在。
 */
#ifndef INC_COMMON_H_
#define INC_COMMON_H_

#include "nstdint.h"
#include "eeprom.h"   /* eeprom.h 自己会 include targets.h */

/* ==================================================================== *
 * ⚠ 与 targets.h 的两个宏同名冲突，必须 #undef
 * ==================================================================== *
 *
 * 上游（AM32）把 TIMER1_MAX_ARR 和 VOLTAGE_DIVIDER 当成**可写变量**：
 *   · loadEEpromSettings() 会按 eeprom.pwm_frequency 改写 TIMER1_MAX_ARR
 *   · main() 的母线电压换算读 VOLTAGE_DIVIDER
 *
 * 本工程的 app/Inc/targets.h（代理 A 的文件，本层不能改）把这两个名字
 * 定义成了**宏**（`#define TIMER1_MAX_ARR TIM1_AUTORELOAD`），
 * 于是 `extern uint16_t TIMER1_MAX_ARR;` 会被预处理成
 * `extern uint16_t ((uint16_t)(40 * 1000000UL / 24000UL) - 1UL);` → C25。
 *
 * 做法：在 include targets.h 之后 #undef 掉，恢复成上游的可写变量。
 * 起始值仍然是 TIM1_AUTORELOAD，语义与宏完全一致，只是恢复了可写性。
 * 已确认 app/Mcu/** 没有任何一个 .c 引用这两个名字（只有 eeprom.c 的注释里
 * 提到 TIMER1_MAX_ARR），所以 #undef 只影响本层，不影响硬件层。
 *
 * ⚠ 代价：任何 .c 都必须让 common.h **晚于** targets.h 被包含
 *   （本层所有 .c 都把 common.h 放在 include 列表最后）。
 * ==================================================================== */
#undef TIMER1_MAX_ARR
#undef VOLTAGE_DIVIDER

extern uint16_t TIMER1_MAX_ARR;
extern uint16_t VOLTAGE_DIVIDER;

extern EEprom_t xdata eepromBuffer;   /* 与 eeprom.h / main.c 三处必须一致 */
extern uint32_t eeprom_address;
extern uint16_t dshot_frametime_high;
extern uint16_t dshot_frametime_low;
extern uint8_t buffer_padding;
extern uint16_t adjusted_input;
extern uint8_t dshotcommand;
extern uint16_t armed_count_threshold;
extern char forward;
/* ⚠⚠ running / input / signaltimeout 跨执行上下文，volatile 是必需的：
 *
 *   running       main() 写（解锁 / 停机 / 正弦启动），TMR4 的 20kHz 循环
 *                 读（`old_routine && running` 决定要不要跑 BEMF 状态机，
 *                 以及失速保护、转速环、油门归零刹车）。缺了 volatile，
 *                 20kHz 循环可能拿着「解锁前」的 running=0 而永远不进
 *                 BEMF 状态机，或者停机后仍按旧值继续跑 PID。
 *   input         main() 的 setInput() 写，TMR4 的 20kHz 循环读
 *                 （`input > 47` 门控 + 零油门刹车）。
 *   signaltimeout TMR4 的 20kHz 循环累加，而清零发生在 main() 的
 *                 escSerialPoll() → escSerialHandleFrame()。这是**反向**
 *                 的跨上下文共享：中断累加、主循环清零，没有 volatile
 *                 时累加可能被合并，主循环的清零也可能被延后到下一轮。
 *
 *   定义在 app/Src/main.c；每一处 extern 视图（app/Src/motor_test.c、
 *   app/Src/esc_serial.c、app/Mcu/8051u/Src/debug_uart.c）也必须带
 *   volatile，否则 C102。由 tools/verify-isr-shared-state.py 锁住。 */
extern volatile uint8_t running;
extern uint16_t zero_input_count;
extern volatile uint16_t signaltimeout;
extern volatile uint16_t input;
extern volatile uint16_t newinput;
extern char play_tone_flag;
extern char ic_timer_prescaler;
extern uint8_t buffersize;
extern char output_timer_prescaler;
extern volatile uint8_t compute_dshot_flag;
extern uint16_t battery_voltage;
extern int16_t actual_current;
extern uint16_t e_rpm;
extern volatile uint32_t average_interval;
extern volatile int16_t degrees_celsius;
extern volatile uint8_t temp_comp_pwm;

/* 6 个换相间隔，上游 e_com_time 的来源。C251 的 int 是 16 位，
 * 累加必须显式升到 32 位，见 main.c 里的注释。 */
extern int32_t e_com_time;
extern char EDT_ARM_ENABLE;
extern char EDT_ARMED;
extern volatile char input_ready;

/* 上游 fastPID 结构体逐字保留（docs/ref/AM32/Inc/common.h:69-80）。
 * Kp/Ki/Kd 是 uint32_t，error/integral/… 是 int32_t ——
 * 这个组合决定了 `error * Kp` 走**无符号**运算，与 ARM 上
 * (int32_t)*(uint32_t) 的结果逐位相同，所以 PID 行为不变。 */
typedef struct fastPID {
    int32_t error;
    uint32_t Kp;
    uint32_t Ki;
    uint32_t Kd;
    int32_t integral;
    int32_t derivative;
    int32_t last_error;
    int32_t pid_output;
    int32_t integral_limit;
    int32_t output_limit;
} fastPID;

/*
  input signal types（docs/ref/AM32/Inc/common.h:85-92）
  本板固定走 SERIAL_IN（default_settings[46] = 3）。
 */
enum inputType {
    AUTO_IN = 0,
    DSHOT_IN = 1,
    SERVO_IN = 2,
    SERIAL_IN = 3,
    EDTARM_IN = 4,
    DRONECAN_IN = 5,
};

#endif /* INC_COMMON_H_ */
