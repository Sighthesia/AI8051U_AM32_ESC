/*
 * commutate.c —— BEMF 比较器（零交叉检测）硬件层
 *
 * 参考实现：docs/ref/Icey7122_AM32_AI8051U/.../Mcu/8051u/Src/commutate.c
 * 上游蓝本  ：docs/ref/AM32/Mcu/g431/Src/comparator.c
 * 寄存器依据：手册 §19.3
 *
 * ⚠ 职责边界见 commutate.h：换相算法（commutate / interruptRoutine /
 *   PeriodElapsedCallback / getBemfState / zcfoundroutine / advanceincrement /
 *   startMotor）由 AM32 移植代理放在 app/Src/main.c，本文件只管硬件。
 *
 * 归属：代理 A（硬件层）。
 */
#include "commutate.h"
#include "main.h"
#include "targets.h"

/* 上游的 changeCompInput()（g431/Src/comparator.c:44-96）除了选相，还会重设
 * 中断线与沿。本芯片的相选择由 phaseouts.c 的相函数在做 CMPEXCFG 时一并完成，
 * 所以这里只剩「选沿」这一件事。
 *
 * 沿的选择由 rising 决定：rising = 1 等上升沿，rising = 0 等下降沿。
 * 手册 §19.3.1：PIE = 上升沿中断使能，NIE = 下降沿中断使能。
 *
 * ⚠ 切沿时必须先关掉两个使能并清 CMPIF：
 *   换相瞬间比较器输入（BEMF 脚）会短暂越过虚拟中点，
 *   若此时旧沿还开着就会立刻误触发一次，表现为「每步多一次过零」，
 *   换相间隔被压到一半。ENABLE_RISE/FALL_INTERRUPT 宏里已包含这个顺序。 */
void changeCompInput(void)
{
    if (rising) {
        ENABLE_FALL_INTERRUPT();
    } else {
        ENABLE_RISE_INTERRUPT();
    }
}
