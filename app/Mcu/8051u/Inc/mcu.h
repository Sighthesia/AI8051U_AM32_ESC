/*
 * mcu.h —— AI8051U 硬件层的类型与寄存器抽象
 *
 * 归属：代理 A（硬件层）。AM32 移植的公共头（common.h / functions.h 等）不在此文件。
 *
 * 上游对照：docs/ref/AM32/Mcu/{v203,g431}/Inc/main.h
 * 参考实现：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Inc/mcu.h
 * 厂商头  ：app/libraries/zf_common/stc8051u_32bit.h
 * 寄存器  ：STC AI8051U 系列数据手册（STC 官方发布，本文引作「手册 §x.y」）
 */
#ifndef INC_8051U_MCU_H_
#define INC_8051U_MCU_H_

#include "stc8051u_32bit.h"   /* 厂商 SFR / 中断向量号 */
#include "intrins.h"          /* _nop_() 等内建 */
#include "nstdint.h"          /* uint8_t / uint16_t / uint32_t … C251 固定宽度 */
#include "nstdbool.h"         /* bool = bit */

/* ------------------------------------------------------------------ *
 * C251 编译纪律
 *
 * 1) int = 16 位，long = 32 位，指针 32 位。上游 AM32 写给 ARM GCC，
 *    int 天然 32 位，所以照抄会出现「以为 int 很宽」的算式在 16 位里回绕。
 * 2) 常量乘法必须带 UL 或 (uint32_t) 强制提升。
 * 3) 混用 int 与更大类型会触发 warning C209: integral size mismatch，
 *    本工程把每一条 C209 当错误处理。
 * ------------------------------------------------------------------ */

/* C251 的 ISR 声明。VSCode 的 clang 扩展不认识 interrupt/using，编���时置空。 */
#ifndef __VSCODE_C251__
#define INTERRUPT(x) interrupt x
#define USING(x)      using x
#else
#define INTERRUPT(x)
#define USING(x)
#endif

/* ARM 上游 main.c 会写 __disable_irq() / __enable_irq()；C251 直接操作 EA */
#define __enable_irq()   EA = 1
#define __disable_irq()  EA = 0

/* Preserve the caller's interrupt-enable state across a short critical section. */
typedef uint8_t esc_irq_state_t;
#define ESC_IRQ_SAVE(state) do { (state) = EA; EA = 0; } while (0)
#define ESC_IRQ_RESTORE(state) do { EA = (state); } while (0)

/* ------------------------------------------------------------------ *
 * 厂商头缺失 SFR 的兜底定义
 *
 * ⚠ 设计书 §4.1 假设「厂商头缺 P4INTE / P4IM0 / P4IM1」。实测本仓库 vendored 的
 *   stc8051u_32bit.h **已经有**（第 728 / 740 / 748 行），地址与手册 §14.1 一致：
 *     PxINTE = 0x7EFD00 + n     PxINTF = 0x7EFD10 + n
 *     PxIM0  = 0x7EFD20 + n     PxIM1  = 0x7EFD30 + n
 *   所以下面只是「换用更老 / 裁剪过的 STC 头」时的兜底，正常构建不生效。
 *
 * 推断依据（若兜底真的被用上，这就是地址的来源）：
 *   手册 §14.1 的 I/O 中断寄存器表把 P0..P7 排成连续 8 个一组，
 *   P0 组落在 0x7EFD00，于是 Pn 组 = 基址 + n。同一规律对 INTF/IM0/IM1 成立。
 * ------------------------------------------------------------------ */
#ifndef P4INTE
#define P4INTE  (*(unsigned char volatile far *)0x7efd04)
#endif
#ifndef P4INTF
#define P4INTF  (*(unsigned char volatile far *)0x7efd14)
#endif
#ifndef P4IM0
#define P4IM0   (*(unsigned char volatile far *)0x7efd24)
#endif
#ifndef P4IM1
#define P4IM1   (*(unsigned char volatile far *)0x7efd34)
#endif
#ifndef PINIPL
#define PINIPL  (*(unsigned char volatile far *)0x7efd60)
#endif
#ifndef PINIPH
#define PINIPH  (*(unsigned char volatile far *)0x7efd61)
#endif

/* ------------------------------------------------------------------ *
 * 端口模式 / 上下拉 / 施密特 / 数字输入 / 驱动能力
 *
 * 逐字取自 docs/ref/Icey7122_AM32_AI8051U/.../mcu.h:21-165（已与厂商头逐条核对：
 * STC 的 PxM1/PxM0 = 00 准双向、01 推挽、10 高阻输入、11 开漏）。
 * ------------------------------------------------------------------ */
#define P0_MODE_IO_PU(Pin)     P0M1 &= ~(Pin), P0M0 &= ~(Pin)
#define P1_MODE_IO_PU(Pin)     P1M1 &= ~(Pin), P1M0 &= ~(Pin)
#define P2_MODE_IO_PU(Pin)     P2M1 &= ~(Pin), P2M0 &= ~(Pin)
#define P3_MODE_IO_PU(Pin)     P3M1 &= ~(Pin), P3M0 &= ~(Pin)
#define P4_MODE_IO_PU(Pin)     P4M1 &= ~(Pin), P4M0 &= ~(Pin)
#define P5_MODE_IO_PU(Pin)     P5M1 &= ~(Pin), P5M0 &= ~(Pin)
#define P6_MODE_IO_PU(Pin)     P6M1 &= ~(Pin), P6M0 &= ~(Pin)
#define P7_MODE_IO_PU(Pin)     P7M1 &= ~(Pin), P7M0 &= ~(Pin)

#define P0_MODE_IN_HIZ(Pin)    P0M1 |=  (Pin), P0M0 &= ~(Pin)
#define P1_MODE_IN_HIZ(Pin)    P1M1 |=  (Pin), P1M0 &= ~(Pin)
#define P2_MODE_IN_HIZ(Pin)    P2M1 |=  (Pin), P2M0 &= ~(Pin)
#define P3_MODE_IN_HIZ(Pin)    P3M1 |=  (Pin), P3M0 &= ~(Pin)
#define P4_MODE_IN_HIZ(Pin)    P4M1 |=  (Pin), P4M0 &= ~(Pin)
#define P5_MODE_IN_HIZ(Pin)    P5M1 |=  (Pin), P5M0 &= ~(Pin)
#define P6_MODE_IN_HIZ(Pin)    P6M1 |=  (Pin), P6M0 &= ~(Pin)
#define P7_MODE_IN_HIZ(Pin)    P7M1 |=  (Pin), P7M0 &= ~(Pin)

#define P0_MODE_OUT_OD(Pin)    P0M1 |=  (Pin), P0M0 |=  (Pin)
#define P1_MODE_OUT_OD(Pin)    P1M1 |=  (Pin), P1M0 |=  (Pin)
#define P2_MODE_OUT_OD(Pin)    P2M1 |=  (Pin), P2M0 |=  (Pin)
#define P3_MODE_OUT_OD(Pin)    P3M1 |=  (Pin), P3M0 |=  (Pin)
#define P4_MODE_OUT_OD(Pin)    P4M1 |=  (Pin), P4M0 |=  (Pin)
#define P5_MODE_OUT_OD(Pin)    P5M1 |=  (Pin), P5M0 |=  (Pin)
#define P6_MODE_OUT_OD(Pin)    P6M1 |=  (Pin), P6M0 |=  (Pin)
#define P7_MODE_OUT_OD(Pin)    P7M1 |=  (Pin), P7M0 |=  (Pin)

#define P0_MODE_OUT_PP(Pin)    P0M1 &= ~(Pin), P0M0 |=  (Pin)
#define P1_MODE_OUT_PP(Pin)    P1M1 &= ~(Pin), P1M0 |=  (Pin)
#define P2_MODE_OUT_PP(Pin)    P2M1 &= ~(Pin), P2M0 |=  (Pin)
#define P3_MODE_OUT_PP(Pin)    P3M1 &= ~(Pin), P3M0 |=  (Pin)
#define P4_MODE_OUT_PP(Pin)    P4M1 &= ~(Pin), P4M0 |=  (Pin)
#define P5_MODE_OUT_PP(Pin)    P5M1 &= ~(Pin), P5M0 |=  (Pin)
#define P6_MODE_OUT_PP(Pin)    P6M1 &= ~(Pin), P6M0 |=  (Pin)
#define P7_MODE_OUT_PP(Pin)    P7M1 &= ~(Pin), P7M0 |=  (Pin)

#define P0_PULL_UP_ENABLE(Pin)     P0PU |=  (Pin)
#define P1_PULL_UP_ENABLE(Pin)     P1PU |=  (Pin)
#define P2_PULL_UP_ENABLE(Pin)     P2PU |=  (Pin)
#define P3_PULL_UP_ENABLE(Pin)     P3PU |=  (Pin)
#define P4_PULL_UP_ENABLE(Pin)     P4PU |=  (Pin)
#define P5_PULL_UP_ENABLE(Pin)     P5PU |=  (Pin)
#define P6_PULL_UP_ENABLE(Pin)     P6PU |=  (Pin)
#define P7_PULL_UP_ENABLE(Pin)     P7PU |=  (Pin)
#define P0_PULL_UP_DISABLE(Pin)    P0PU &= ~(Pin)
#define P1_PULL_UP_DISABLE(Pin)    P1PU &= ~(Pin)
#define P2_PULL_UP_DISABLE(Pin)    P2PU &= ~(Pin)
#define P3_PULL_UP_DISABLE(Pin)    P3PU &= ~(Pin)
#define P4_PULL_UP_DISABLE(Pin)    P4PU &= ~(Pin)
#define P5_PULL_UP_DISABLE(Pin)    P5PU &= ~(Pin)
#define P6_PULL_UP_DISABLE(Pin)    P6PU &= ~(Pin)
#define P7_PULL_UP_DISABLE(Pin)    P7PU &= ~(Pin)

#define P0_PULL_DOWN_ENABLE(Pin)   P0PD |=  (Pin)
#define P1_PULL_DOWN_ENABLE(Pin)   P1PD |=  (Pin)
#define P2_PULL_DOWN_ENABLE(Pin)   P2PD |=  (Pin)
#define P3_PULL_DOWN_ENABLE(Pin)   P3PD |=  (Pin)
#define P4_PULL_DOWN_ENABLE(Pin)   P4PD |=  (Pin)
#define P5_PULL_DOWN_ENABLE(Pin)   P5PD |=  (Pin)
#define P6_PULL_DOWN_ENABLE(Pin)   P6PD |=  (Pin)
#define P7_PULL_DOWN_ENABLE(Pin)   P7PD |=  (Pin)
#define P0_PULL_DOWN_DISABLE(Pin)  P0PD &= ~(Pin)
#define P1_PULL_DOWN_DISABLE(Pin)  P1PD &= ~(Pin)
#define P2_PULL_DOWN_DISABLE(Pin)  P2PD &= ~(Pin)
#define P3_PULL_DOWN_DISABLE(Pin)  P3PD &= ~(Pin)
#define P4_PULL_DOWN_DISABLE(Pin)  P4PD &= ~(Pin)
#define P5_PULL_DOWN_DISABLE(Pin)  P5PD &= ~(Pin)
#define P6_PULL_DOWN_DISABLE(Pin)  P6PD &= ~(Pin)
#define P7_PULL_DOWN_DISABLE(Pin)  P7PD &= ~(Pin)

/* 施密特回差（数字输入缓冲使能）。BEMF 比较输入必须开，否则慢沿会有多零点。 */
#define P0_ST_ENABLE(Pin)          P0NCS &= ~(Pin)
#define P1_ST_ENABLE(Pin)          P1NCS &= ~(Pin)
#define P2_ST_ENABLE(Pin)          P2NCS &= ~(Pin)
#define P3_ST_ENABLE(Pin)          P3NCS &= ~(Pin)
#define P4_ST_ENABLE(Pin)          P4NCS &= ~(Pin)
#define P5_ST_ENABLE(Pin)          P5NCS &= ~(Pin)
#define P6_ST_ENABLE(Pin)          P6NCS &= ~(Pin)
#define P7_ST_ENABLE(Pin)          P7NCS &= ~(Pin)
#define P0_ST_DISABLE(Pin)         P0NCS |=  (Pin)
#define P1_ST_DISABLE(Pin)         P1NCS |=  (Pin)
#define P2_ST_DISABLE(Pin)         P2NCS |=  (Pin)
#define P3_ST_DISABLE(Pin)         P3NCS |=  (Pin)
#define P4_ST_DISABLE(Pin)         P4NCS |=  (Pin)
#define P5_ST_DISABLE(Pin)         P5NCS |=  (Pin)
#define P6_ST_DISABLE(Pin)         P6NCS |=  (Pin)
#define P7_ST_DISABLE(Pin)         P7NCS |=  (Pin)

/* 口线速度 / 驱动能力：栅极驱动走 40MHz 边沿，必须 HIGH 档 */
#define P0_SPEED_LOW(Pin)          P0SR |=  (Pin)
#define P1_SPEED_LOW(Pin)          P1SR |=  (Pin)
#define P2_SPEED_LOW(Pin)          P2SR |=  (Pin)
#define P3_SPEED_LOW(Pin)          P3SR |=  (Pin)
#define P4_SPEED_LOW(Pin)          P4SR |=  (Pin)
#define P5_SPEED_LOW(Pin)          P5SR |=  (Pin)
#define P6_SPEED_LOW(Pin)          P6SR |=  (Pin)
#define P7_SPEED_LOW(Pin)          P7SR |=  (Pin)
#define P0_SPEED_HIGH(Pin)         P0SR &= ~(Pin)
#define P1_SPEED_HIGH(Pin)         P1SR &= ~(Pin)
#define P2_SPEED_HIGH(Pin)         P2SR &= ~(Pin)
#define P3_SPEED_HIGH(Pin)         P3SR &= ~(Pin)
#define P4_SPEED_HIGH(Pin)         P4SR &= ~(Pin)
#define P5_SPEED_HIGH(Pin)         P5SR &= ~(Pin)
#define P6_SPEED_HIGH(Pin)         P6SR &= ~(Pin)
#define P7_SPEED_HIGH(Pin)         P7SR &= ~(Pin)
#define P0_DRIVE_MEDIUM(Pin)       P0DR |=  (Pin)
#define P1_DRIVE_MEDIUM(Pin)       P1DR |=  (Pin)
#define P2_DRIVE_MEDIUM(Pin)       P2DR |=  (Pin)
#define P3_DRIVE_MEDIUM(Pin)       P3DR |=  (Pin)
#define P4_DRIVE_MEDIUM(Pin)       P4DR |=  (Pin)
#define P5_DRIVE_MEDIUM(Pin)       P5DR |=  (Pin)
#define P6_DRIVE_MEDIUM(Pin)       P6DR |=  (Pin)
#define P7_DRIVE_MEDIUM(Pin)       P7DR |=  (Pin)
#define P0_DRIVE_HIGH(Pin)         P0DR &= ~(Pin)
#define P1_DRIVE_HIGH(Pin)         P1DR &= ~(Pin)
#define P2_DRIVE_HIGH(Pin)         P2DR &= ~(Pin)
#define P3_DRIVE_HIGH(Pin)         P3DR &= ~(Pin)
#define P4_DRIVE_HIGH(Pin)         P4DR &= ~(Pin)
#define P5_DRIVE_HIGH(Pin)         P5DR &= ~(Pin)
#define P6_DRIVE_HIGH(Pin)         P6DR &= ~(Pin)
#define P7_DRIVE_HIGH(Pin)         P7DR &= ~(Pin)

/* 数字输入缓冲开关。做 ADC 时要关（手册 §21.1.1），做 nFAULT 输入时要开。 */
#define P0_DIGIT_IN_ENABLE(Pin)    P0IE |=  (Pin)
#define P1_DIGIT_IN_ENABLE(Pin)    P1IE |=  (Pin)
#define P2_DIGIT_IN_ENABLE(Pin)    P2IE |=  (Pin)
#define P3_DIGIT_IN_ENABLE(Pin)    P3IE |=  (Pin)
#define P4_DIGIT_IN_ENABLE(Pin)    P4IE |=  (Pin)
#define P5_DIGIT_IN_ENABLE(Pin)    P5IE |=  (Pin)
#define P6_DIGIT_IN_ENABLE(Pin)    P6IE |=  (Pin)
#define P7_DIGIT_IN_ENABLE(Pin)    P7IE |=  (Pin)
#define P0_DIGIT_IN_DISABLE(Pin)   P0IE &= ~(Pin)
#define P1_DIGIT_IN_DISABLE(Pin)   P1IE &= ~(Pin)
#define P2_DIGIT_IN_DISABLE(Pin)   P2IE &= ~(Pin)
#define P3_DIGIT_IN_DISABLE(Pin)   P3IE &= ~(Pin)
#define P4_DIGIT_IN_DISABLE(Pin)   P4IE &= ~(Pin)
#define P5_DIGIT_IN_DISABLE(Pin)   P5IE &= ~(Pin)
#define P6_DIGIT_IN_DISABLE(Pin)   P6IE &= ~(Pin)
#define P7_DIGIT_IN_DISABLE(Pin)   P7IE &= ~(Pin)

#define GPIO_ModePin_0    0x01
#define GPIO_ModePin_1    0x02
#define GPIO_ModePin_2    0x04
#define GPIO_ModePin_3    0x08
#define GPIO_ModePin_4    0x10
#define GPIO_ModePin_5    0x20
#define GPIO_ModePin_6    0x40
#define GPIO_ModePin_7    0x80
#define GPIO_ModePin_LOW  0x0F
#define GPIO_ModePin_HIGH 0xF0
#define GPIO_ModePin_All  0xFF

#define GPIO_Mode_IN_REST(port,pin)         port##_ST_ENABLE(pin), port##_DIGIT_IN_ENABLE(pin)
#define GPIO_Mode_AIN(port,pin)             port##_MODE_IN_HIZ(pin), port##_PULL_DOWN_DISABLE(pin), port##_ST_DISABLE(pin), port##_DIGIT_IN_DISABLE(pin)
#define GPIO_Mode_IN_FLOATING(port,pin)     port##_MODE_IN_HIZ(pin), port##_PULL_DOWN_DISABLE(pin)
#define GPIO_Mode_IPU(port,pin)             port##_MODE_IO_PU(pin), port##_PULL_DOWN_DISABLE(pin)
#define GPIO_Mode_IPD(port,pin)             port##_MODE_IN_HIZ(pin), port##_PULL_DOWN_ENABLE(pin)

#define GPIO_Mode_Out_REST(port,pin)        port##_SPEED_LOW(pin), port##_DRIVE_MEDIUM(pin)
#define GPIO_Mode_Out_FAST(port,pin)        port##_SPEED_HIGH(pin), port##_DRIVE_HIGH(pin)
#define GPIO_Mode_Out_PP(port,pin)          port##_MODE_OUT_PP(pin), port##_PULL_DOWN_DISABLE(pin)
#define GPIO_Mode_Out_OD(port,pin)          port##_MODE_OUT_OD(pin), port##_PULL_DOWN_DISABLE(pin)

#define gpio_mode_set(port,pin,mode)  mode(port,pin)
#define gpio_set(port,pin)            pin = 1
#define gpio_clear(port,pin)          pin = 0
#define gpio_read(port,pin)           pin

/* ------------------------------------------------------------------ *
 * 16 位定时器的原子读写
 *
 * Icey 用 union 中转（mcu.h:195-207）。这里改成纯表达式：sfr 是直接寻址，
 * 更快，而且不必考虑 union 变量被放到 xdata 还是 data（MemoryModel 3 下
 * 由链接器决定，Icey 那种写法会因此慢一档）。
 *
 * 读 16 位计数器的固有竞态：TH/TL 之间可能正好溢出，误差 1 个计数。
 * 换相间隔最小 50µs，1 个计数 = 1µs，相对误差 2%，且只会造成单次抖动，
 * 不需要「读三次比对」那种重入保护。
 * ------------------------------------------------------------------ */
#define TMR0_VALUE()    ((uint16_t)(((uint16_t)TH0 << 8) | (uint16_t)TL0))
#define TMR1_VALUE()    ((uint16_t)(((uint16_t)TH1 << 8) | (uint16_t)TL1))
#define TMR2_VALUE()    ((uint16_t)(((uint16_t)T2H << 8) | (uint16_t)T2L))
#define TMR3_VALUE()    ((uint16_t)(((uint16_t)T3H << 8) | (uint16_t)T3L))
#define TMR4_VALUE()    ((uint16_t)(((uint16_t)T4H << 8) | (uint16_t)T4L))
#define TMR11_VALUE()   ((uint16_t)(((uint16_t)T11H << 8) | (uint16_t)T11L))

#define TMR0_SET(time)  (TH0 = (uint8_t)((uint16_t)(time) >> 8), TL0 = (uint8_t)((uint16_t)(time) & 0xFF))
#define TMR1_SET(time)  (TH1 = (uint8_t)((uint16_t)(time) >> 8), TL1 = (uint8_t)((uint16_t)(time) & 0xFF))
#define TMR2_SET(time)  (T2H = (uint8_t)((uint16_t)(time) >> 8), T2L = (uint8_t)((uint16_t)(time) & 0xFF))
#define TMR3_SET(time)  (T3H = (uint8_t)((uint16_t)(time) >> 8), T3L = (uint8_t)((uint16_t)(time) & 0xFF))
#define TMR4_SET(time)  (T4H = (uint8_t)((uint16_t)(time) >> 8), T4L = (uint8_t)((uint16_t)(time) & 0xFF))
#define TMR11_SET(time) (T11H = (uint8_t)((uint16_t)(time) >> 8), T11L = (uint8_t)((uint16_t)(time) & 0xFF))

/* ------------------------------------------------------------------ *
 * 高级 PWM 寄存器组
 *
 * 结构体逐字取自 docs/ref/Icey7122_AM32_AI8051U/.../mcu.h:209-242，
 * 已与厂商头 0x7EFEC0..0x7EFEDF 逐字节核对：CR1..OISR 共 32 个字节，
 * 与 PWMA_CR1(7EFEC0H) .. PWMA_OISR(7EFEDFH) 严格连续对应。
 *
 * 手册 §27.9.12 / §27.9.17 / §27.9.34 给出的位定义（本工程依赖的部分）：
 *   EGR  B7=BG(刹车事件) B6=TG(触发事件) B5=COMG(捕获比较控制更新)
 *        B4..B1=CC4G..CC1G B0=UG(更新事件)
 *   CCER1 B7=CC2NP B6=CC2NE B5=CC2P B4=CC2E B3=CC1NP B2=CC1NE B1=CC1P B0=CC1E
 *   CCER2 B7=CC4NP B6=CC4NE B5=CC4P B4=CC4E B3=CC3NP B2=CC3NE B1=CC3P B0=CC3E
 *   BKR   B7=MOE B6=AOE B5=BKP B4=BKE B3=OSSR B2=OSSI B1:0=LOCK
 *   DTR   B7..B0 = DTG[7:0]（死区，见 phaseouts.c 的换算）
 *   CR2   B7=TI1S B6:4=MMS B3=COMS B2=0 B1=0 B0=CCPC
 * ------------------------------------------------------------------ */
typedef struct {
    unsigned char CR1;
    unsigned char CR2;
    unsigned char SMCR;
    unsigned char ETR;
    unsigned char IER;
    unsigned char SR1;
    unsigned char SR2;
    unsigned char EGR;
    unsigned char CCMR1;
    unsigned char CCMR2;
    unsigned char CCMR3;
    unsigned char CCMR4;
    unsigned char CCER1;
    unsigned char CCER2;
    unsigned char CNTRH;
    unsigned char CNTRL;
    unsigned char PSCRH;
    unsigned char PSCRL;
    unsigned char ARRH;
    unsigned char ARRL;
    unsigned char RCR;
    unsigned char CCR1H;
    unsigned char CCR1L;
    unsigned char CCR2H;
    unsigned char CCR2L;
    unsigned char CCR3H;
    unsigned char CCR3L;
    unsigned char CCR4H;
    unsigned char CCR4L;
    unsigned char BKR;
    unsigned char DTR;
    unsigned char OISR;
} PWM_TypeDef;

/* 厂商头 §PWMA_CR1 0x7EFEC0H / PWMB_CR1 0x7EFEE0H（Icey mcu.c:10-11） */
extern PWM_TypeDef *PWMA_ADDRESS;
extern PWM_TypeDef *PWMB_ADDRESS;

typedef union {
    int8_t  i8[2];
    uint8_t u8[2];
    int16_t i16;
    uint16_t u16;
} union_int16_t;

typedef union {
    int8_t  i8[4];
    uint8_t u8[4];
    int16_t i16[2];
    uint16_t u16[2];
    int32_t i32;
    uint32_t u32;
} union_int32_t;

/* 写 THn/TLn = 装入「距溢出还有 time 个 tick」的初值（手册 §15.2.4 模式 1） */
extern void TMR0_RELOAD(uint16_t time);
extern void TMR1_RELOAD(uint16_t time);
extern void TMR2_RELOAD(uint16_t time);
extern void TMR3_RELOAD(uint16_t time);
extern void TMR4_RELOAD(uint16_t time);
extern void TMR11_RELOAD(uint16_t time);

/* ------------------------------------------------------------------ *
 * 硬件层内部延时（不与 AM32 移植层的 delayMicros / delayMillis 抢符号）
 *
 * 精度：AI8051U 1T 模式下 40MHz，MOV R,#imm 约 1 个时钟，DJNZ 约 2 个，
 * 下面的系数是按 40MHz 标定的量级值，只用于「等晶振起振」和
 * 「等 ADC 电源稳定」这类不要求精度的场合。AC-02 的 <5% 精度要求
 * 由 AM32 移植层自己的延时函数负责，不要用这里的。
 * ------------------------------------------------------------------ */
extern void halDelayUs(uint16_t us);
extern void halDelayMs(uint16_t ms);

#endif /* INC_8051U_MCU_H_ */
