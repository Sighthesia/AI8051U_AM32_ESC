#include "sounds.h"
#include "functions.h"
#include "peripherals.h"
#include "phaseouts.h"
#include "eeprom.h"
static uint8_t beep_volume;
void setVolume(uint8_t v) { beep_volume=(v>11U?11U:v)*3U; }
static void tone(uint16_t prescale,uint16_t ms,uint8_t phase) { SET_AUTO_RELOAD_PWM((uint16_t)PWM_AUTORELOAD); SET_PRESCALER_PWM(prescale); SET_DUTY_CYCLE_ALL(beep_volume); comStep(phase); delayMillis(ms); allOff(); SET_PRESCALER_PWM(0); }
void playStartupTune(void) { __disable_irq(); tone(55,200,3); tone(40,200,5); tone(25,200,6); SET_AUTO_RELOAD_PWM((uint16_t)PWM_AUTORELOAD); __enable_irq(); }
void playInputTune(void) { __disable_irq(); tone(80,100,3); tone(70,100,3); tone(40,100,3); __enable_irq(); }
void playInputTune2(void) { __disable_irq(); tone(60,75,1); tone(80,75,1); tone(90,75,1); __enable_irq(); }
void playDefaultTone(void) { tone(50,150,2); tone(30,150,2); }
void playChangedTone(void) { tone(40,150,2); tone(80,150,2); }
void playBeaconTune3(void) { uint8_t i; __disable_irq(); for(i=0;i<60;i+=2) { tone((uint16_t)(10U+i),10,(uint8_t)(i/20U+1U)); } __enable_irq(); }
#if !ESC_DEBUG_UART_ENABLE
/* 与 allOff() 相同的 PWM/换相清零，但不碰 ENABLE：专供上电蜂鸣窗口在
 * 三段音之间静音（tone() 段尾调 allOff()，而本工程 allOff() 会关 ENABLE，
 * 直接复用会让第一段音后就失声）。绝不替代 allOff() 的安全语义；
 * 全工程只有 startupTuneKeepEnable() 调它（门禁锁住）。 */
static void beepSilenceKeepEnable(void)
{
    PWM_TypeDef *PWMA = PWMA_ADDRESS;
    DISABLE_COM_TIMER_INT();
    TF0 = 0;
    SET_DUTY_CYCLE_ALL(0);
    PWMA->CCER1 = 0x00;
    PWMA->CCER2 = 0x00;
    PWMA->EGR = 0x20;
}
/* 与 playStartupTune() 相同的三段时序（55/40/25 prescale 各 200ms，
 * 相位 3/5/6，参考 docs/ref/AM32/Src/main.c:1893），唯一区别是段间静音用
 * beepSilenceKeepEnable() 而不是 allOff()，功率级在三段音期间保持使能。
 * 每段拆成 1ms 小片是为了在 PWM 蜂鸣期间监测 nFAULT，避免把 DRV8320
 * 故障继续推进到下一段。 */
static bit startupFaultConfirmed(void)
{
    uint8_t low_count;

    low_count=0U;
    while(low_count<3U) {
        if(driverFaultPresent()) low_count++;
        else return 0;
        delayMillis(1U);
    }
    return 1;
}

static bit startupToneKeepEnable(uint16_t prescale, uint8_t phase)
{
    uint16_t elapsed_ms;

    SET_PRESCALER_PWM(prescale);
    SET_DUTY_CYCLE_ALL(beep_volume);
    comStep(phase);
    for(elapsed_ms=0U; elapsed_ms<200U; elapsed_ms++) {
        delayMillis(1U);
        if(startupFaultConfirmed()) {
            beepSilenceKeepEnable();
            SET_PRESCALER_PWM(0);
            return 0;
        }
    }
    beepSilenceKeepEnable(); SET_PRESCALER_PWM(0);
    return 1;
}

/* 上游 playStartupTune() 同样在三段音期间关中断；这里额外等待 TI
 * DRV8320 的唤醒时间。TI DRV832x datasheet (SLVSDJ3D), tWAKE 最大 1ms；
 * 采用 2ms 裕量，避免 ENABLE 刚拉高就给 PWM 导致 CPUV/GDF 保护。 */
static bit startupTuneKeepEnable(void)
{
    __disable_irq();
    delayMillis(2U);
    if(driverFaultPresent()) {
        __enable_irq();
        return 0;
    }
    SET_AUTO_RELOAD_PWM((uint16_t)PWM_AUTORELOAD);
    if(!startupToneKeepEnable(55U, 3U) ||
       !startupToneKeepEnable(40U, 5U) ||
       !startupToneKeepEnable(25U, 6U)) {
        __enable_irq();
        return 0;
    }
    SET_AUTO_RELOAD_PWM((uint16_t)PWM_AUTORELOAD);
    __enable_irq();
    return 1;
}
/* 上电三音窗口（用户确认的安全启动蜂鸣）。production 默认
 * ESC_POWER_STAGE_ENABLE=0，功率级关着时相线无驱动、启动音物理不可听；
 * 本窗口只在 nFAULT 为高时临时使能 DRV8320，播完上游三音启动音
 *（参考 docs/ref/AM32/Src/main.c:1893）就 allOff + 关闭 ENABLE，
 * 回到默认关断状态等待正常解锁。只允许短暂蜂鸣：不碰 running/armed，
 * 不调 startMotor，不启动电机；nFAULT 低则整窗跳过；使能失败也保证关断；
 * 不锁存（escSetPowerStageEnable 本来就不锁存）。service 镜像是 UART-only，
 * 此函数在 service 下不编译，main() 的 service 分支也不调用。 */
void playStartupTuneWithPowerStageWindow(void)
{
    if(driverFaultPresent()) {
        allOff();
        escSetPowerStageEnable(0);
        return;
    }
    if(!escSetPowerStageEnable(1)) {
        allOff();
        escSetPowerStageEnable(0);
        return;
    }
    (void)startupTuneKeepEnable();
    allOff();
    escSetPowerStageEnable(0);
}
#endif
