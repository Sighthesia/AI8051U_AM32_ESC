/*
 * nstdint.h —— C251 固定宽度整型
 *
 * 为什么需要它：C251 的 `int` 是 **16 位**，`long` 才是 32 位，
 * 指针也是 32 位。上游 AM32 写给 ARM GCC，`int` 天然是 32 位，
 * 于是代码里大量出现 `1000U * 1000U`、`(raw * 5000 / 4095)` 这类
 * 「以为 int 很宽」的算式。照抄到 C251 上会在 16 位里回绕成
 * 完全错误的值（曾经把 PWM ARR 算成 65535、PWM 频率掉到 610Hz）。
 *
 * 移植纪律（贯穿 app/Src 与 app/Mcu）：
 *   1. 一切宽度敏感处显式写 uint32_t / int32_t，不靠 int 提升。
 *   2. 常量乘法带 UL / (uint32_t) 强制提升。
 *   3. 上游若用了 int64_t，本工程不提供 —— 2.21 的控制路径用不到。
 */
#ifndef INC_NSTDINT_H_
#define INC_NSTDINT_H_

typedef unsigned char  uint8_t;
typedef unsigned int   uint16_t;   /* int = 16 位 */
typedef unsigned long  uint32_t;   /* long = 32 位 */
typedef signed char    int8_t;
typedef signed int     int16_t;
typedef signed long    int32_t;

#endif /* INC_NSTDINT_H_ */
