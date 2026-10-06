/*
 * mcu.c —— 芯片级零件：PWM 寄存器组地址、16 位定时器装值、硬件层延时
 *
 * 参考实现：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/mcu.c
 * 归属：代理 A（硬件层）。
 */
#include "mcu.h"
#include "targets.h"

/* PWMA 寄存器组 0x7EFEC0..0x7EFEDF、PWMB 0x7EFEE0..0x7EFEFF（厂商头）。
 * 结构体是 32 字节且严格连续，所以一个 far 指针就够了。 */
PWM_TypeDef *PWMA_ADDRESS = ((PWM_TypeDef far *)0x7efec0);
PWM_TypeDef *PWMB_ADDRESS = ((PWM_TypeDef far *)0x7efee0);

/* 装入「距 16 位溢出还有 time 个 tick」的初值。
 * 手册 §15.2.4 / §15.2.8：模式 1（16 位不可重装载）溢出后从 0 重新计数，
 * 所以初值 = 0x10000 - time。
 * ⚠ time 必须是 32 位算式的结果，这里显式转 uint16_t 避免 C209。 */
void TMR0_RELOAD(uint16_t time)
{
    uint16_t v = (uint16_t)(0x10000UL - (uint32_t)time);
    TH0 = (uint8_t)(v >> 8);
    TL0 = (uint8_t)(v & 0xFF);
}

void TMR1_RELOAD(uint16_t time)
{
    uint16_t v = (uint16_t)(0x10000UL - (uint32_t)time);
    TH1 = (uint8_t)(v >> 8);
    TL1 = (uint8_t)(v & 0xFF);
}

void TMR2_RELOAD(uint16_t time)
{
    uint16_t v = (uint16_t)(0x10000UL - (uint32_t)time);
    T2H = (uint8_t)(v >> 8);
    T2L = (uint8_t)(v & 0xFF);
}

void TMR3_RELOAD(uint16_t time)
{
    uint16_t v = (uint16_t)(0x10000UL - (uint32_t)time);
    T3H = (uint8_t)(v >> 8);
    T3L = (uint8_t)(v & 0xFF);
}

void TMR4_RELOAD(uint16_t time)
{
    uint16_t v = (uint16_t)(0x10000UL - (uint32_t)time);
    T4H = (uint8_t)(v >> 8);
    T4L = (uint8_t)(v & 0xFF);
}

void TMR11_RELOAD(uint16_t time)
{
    uint16_t v = (uint16_t)(0x10000UL - (uint32_t)time);
    T11H = (uint8_t)(v >> 8);
    T11L = (uint8_t)(v & 0xFF);
}

/* ------------------------------------------------------------------ *
 * 硬件层内部延时
 *
 * 40MHz 1T 模式：MOV R,#imm ≈ 1 个时钟、DJNZ ≈ 2 个、MOV dptr,#… ≈ 2 个。
 * 下面的循环每轮大约 8 个时钟 → 1µs 约 5 轮。只用于
 * 「等晶振起振」「等 ADC 电源稳定」这类不要求精度的场合。
 * AC-02 的 <5% 精度由 AM32 移植层自己的延时函数负责。
 * ------------------------------------------------------------------ */
void halDelayUs(uint16_t us)
{
    uint16_t i, j;
    /* 每 200µs 一次外循环，内层 5 轮 ≈ 1µs（40MHz）。 */
    for (i = 0; i < us; i++) {
        for (j = 0; j < 5; j++) {
            _nop_();
        }
    }
}

void halDelayMs(uint16_t ms)
{
    uint16_t i;
    for (i = 0; i < ms; i++) {
        halDelayUs(200);
    }
}

/* ------------------------------------------------------------------ *
 * ⚠ 阶段 1 的临时 no-op。Task 2 把**同一个** driverDisable 定义移到
 *   board_protection.c，接上 P3.5 ENABLE 的真实 GPIO 路径。此处只保留
 *   骨架可链接、功率级不上电的行为，不初始化任何外设。
 * ------------------------------------------------------------------ */
void driverDisable(void)
{
}
