/*
 * targets.h —— 板级硬件常量与编译开关（阶段 1 最小集）
 *
 * 阶段 1 只钉住「骨架可链接、时基明确」需要的常量；Task 2 在这里补齐
 * PWM/ADC/比较器/ENABLE/nFAULT 的完整常量表。所有权问题（这个头里有什么）
 * 见设计书 §4.2。
 */
#ifndef INC_TARGETS_H_
#define INC_TARGETS_H_

#include "esc_node.h"   /* ESC_NODE_ADDRESS：本 target 是节点 1 还是 2 */

#define CPU_FREQUENCY_MHZ  40UL
#define ADC_MILLIVOLT_REF  5000UL
#define VOLTAGE_DIVIDER    80U
#define MILLIVOLT_PER_AMP  50U
#define BAUD_RATE          115200UL
#define LOOP_FREQUENCY_HZ  20000UL

#endif /* INC_TARGETS_H_ */
