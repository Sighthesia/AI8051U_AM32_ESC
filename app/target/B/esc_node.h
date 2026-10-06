/*
 * esc_node.h —— target B（U5，节点 2）
 *
 * 本目录必须排在 `<IncludePath>` 的**第一位**，否则会选到 target A 的头。
 * 见 app/target/A/esc_node.h 的头注释。
 */
#ifndef INC_ESC_NODE_H_
#define INC_ESC_NODE_H_

#define ESC_NODE_ADDRESS  2U
#define ESC_TARGET_NAME   "AM32_AI8051U_b"

#endif /* INC_ESC_NODE_H_ */
