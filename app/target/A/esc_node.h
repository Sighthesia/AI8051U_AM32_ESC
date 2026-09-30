/*
 * esc_node.h —— 本颗 MCU 是哪一路电机（target A）
 *
 * 一块板上有两颗 AI8051U（U1 / U5），各驱动一台电机，共用同一条飞控
 * 油门总线。两颗片子跑的是同一份固件，靠这个宏区分自己是 A 路还是 B 路：
 * 飞控下发的 KISS 帧里 eRPM 是 4 个电机各一个字节，两颗各取各的，
 * 不会互相抢油门。
 *
 * ⚠ 这个值**按 target 分，不在编译命令行里给**。C251 的命令行不接受
 *    `-D` 形式的宏定义（试过 `INTVECTOR(0x0000) ESC_NODE_ADDRESS=2`，
 *    报 UNKNOWN CONTROL），所以改成「每个 target 一个 include 目录」：
 *
 *      app/target/A/esc_node.h   <- AM32   （节点 1）→ AM32_AI8051U.hex
 *      app/target/B/esc_node.h   <- AM32_B （节点 2）→ AM32_AI8051U_b.hex
 *
 *    `.uvproj` 里两个 target 的 `<IncludePath>` 首项不同，靠这个顺序选中。
 *    加第三路就照 `app/target/` 再建一个目录并在工程里加一个 target。
 *
 * ⚠ 烧错片子的后果是**两台电机抢同一个油门**，不是编译错误。
 *    烧之前确认 hex 文件名对（见 tools/flash-app.sh 的输出）。
 */
#ifndef INC_ESC_NODE_H_
#define INC_ESC_NODE_H_

/* 1 = A 路（电机 A），2 = B 路（电机 B） */
#define ESC_NODE_ADDRESS  1

#endif /* INC_ESC_NODE_H_ */
