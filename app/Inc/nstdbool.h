/*
 * nstdbool.h —— C251 没有内建 bool
 *
 * 用 `bit` 而不是 unsigned char：C251 的 `bit` 类型变量会被分配到
 * 位寻址存储区（bit segment），寻址是 1 个时钟周期而不是 3 个，
 * 对 20kHz 中断里的布尔量密集代码有实际意义。
 * 不把它做成宏（#define true 1）是为了让声明出来的变量仍然是 1 位。
 *
 * ⚠ 适用范围限制：该 bool **仅用于本板核心固件的标志量**（中断/主循环里
 *   的 0/1 状态位）。它不适合用在结构体成员、数组元素或指针目标上 ——
 *   `bit` 无法做成员寻址与间接访问。本移植最终不编译 SITL/DroneCAN，
 *   AM32 核心文件当前也没有结构体/数组 bool 依赖；若后续任何代码把 bool
 *   用进这些语境，必须改为显式 `uint8_t`。
 */
#ifndef INC_NSTDBOOL_H_
#define INC_NSTDBOOL_H_

typedef bit bool;

#define true  1
#define false 0

#endif /* INC_NSTDBOOL_H_ */
