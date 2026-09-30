/*
 * esc_node.h —— 本颗 MCU 是哪一路电机（target B）
 *
 * 一块板上有两颗 AI8051U（U1 / U5），各驱动一台电机，共用同一条飞控
 * 油门总线。两颗片子跑的是同一份固件，靠这个宏区分自己是 A 路还是 B 路：
 * 飞控下发的 KISS 帧里 eRPM 是 4 个电机各一个字节，两颗各取各的，
 * 不会互相抢油门。
 *
 * 选这个 target 的理由见 app/target/A/esc_node.h 的头注释。
 * 本目录必须排在 `<IncludePath>` 的**第一位**，否则会选到 A 的头。
 */
#ifndef INC_ESC_NODE_H_
#define INC_ESC_NODE_H_

/* 2 = B 路（电机 B） */
#define ESC_NODE_ADDRESS  2

#endif /* INC_ESC_NODE_H_ */
