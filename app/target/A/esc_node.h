/*
 * esc_node.h —— target A（U1，节点 1）
 *
 * 两颗 MCU 共用一份固件，靠本宏区分自己是节点 1 还是 2。选择方式：
 * `.uvproj` 中 AM32 / AM32_B 两条 target 的 <IncludePath> 首项分别为
 * `.\target\A` / `.\target\B`，靠目录顺序选中本头。
 *
 * ⚠ 烧错片子的后果是两台电机抢同一个油门，不是编译错误。
 */
#ifndef INC_ESC_NODE_H_
#define INC_ESC_NODE_H_

#define ESC_NODE_ADDRESS  1U
#define ESC_TARGET_NAME   "AM32_AI8051U"

#endif /* INC_ESC_NODE_H_ */
