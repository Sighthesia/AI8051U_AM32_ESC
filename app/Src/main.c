/* AM32 2.21 control core. Source baseline: docs/ref/AM32/Src/main.c. */
#include "targets.h"
#if !ESC_MINIMAL_ENGINE
#include "main.h"
#include "common.h"
#include "functions.h"
#include "eeprom.h"
#include "sounds.h"
#include "signal.h"
#include "peripherals.h"
#include "phaseouts.h"
#include "commutate.h"
#include "adc.h"
#include "esc_serial.h"
#include "version.h"
#include <stdio.h>
#include <string.h>

#define AM32_SINE_SUPPORT 0
#define AM32_BEMF_THRESHOLD 2U
#define MOTOR_START_WAKE_TICKS 40U
/* 上游 PID_LOOP_DIVIDER = LOOP_FREQUENCY_HZ/1000 = 20，配 `>` 使用即 21 拍
 * 一次（约 952Hz，参考 docs/ref/AM32/Inc/targets.h:5692-5696）。此处取 19
 * 即整 20 拍/1.000ms：差 50µs、可忽略，不为复刻上游的 off-by-one 而动 PID 时基。 */
#define AM32_PID_DIVIDER 19U

volatile uint16_t newinput=0;
volatile uint16_t input=0;
volatile uint16_t adjusted_input=0;
volatile uint16_t battery_voltage=0;
volatile uint16_t duty_cycle=0;
volatile uint16_t duty_cycle_setpoint=0;
volatile uint16_t adjusted_duty_cycle=0;
volatile uint16_t last_duty_cycle=0;
volatile uint16_t max_duty_cycle_change=0;
volatile uint16_t lastzctime=0;
volatile uint16_t thiszctime=0;
volatile uint16_t waitTime=0;
volatile uint16_t advance=0;
volatile uint16_t min_bemf_counts_up=AM32_BEMF_THRESHOLD;
volatile uint16_t min_bemf_counts_down=AM32_BEMF_THRESHOLD;
volatile uint16_t ramp_count=0;
volatile uint16_t one_khz_loop_counter=0;
volatile uint16_t armed_timeout_count=0;
volatile uint16_t zero_input_count=0;
volatile uint16_t brake_countdown=0;
volatile uint16_t signaltimeout=0;
/* 解锁蜂鸣递延标志：tenKhzRoutine()（TMR4 ISR）只置位，production 主循环
 * 在 escSerialPoll() 后取走并执行 playInputTune()。蜂鸣阻塞约 300ms 且内部
 * __disable_irq()，绝不能在 ISR 上下文执行（曾导致零油门约 2 秒后给油门即
 * P4.1 熄灭、P1.7 长低、必须断电）。值 = 待播次数（上游按电芯数连播语义）。 */
volatile uint8_t input_tune_pending=0;
/* startMotor() runs from the 20kHz ISR. ENABLE wake-up must settle before
 * the first commutation; keep this state separate from AM32 running. */
volatile uint8_t motor_start_pending=0;
volatile uint8_t motor_start_wait_ticks=0;
volatile uint32_t commutation_interval=12500UL;
volatile uint32_t zero_crosses=0;
volatile uint8_t running=0;
volatile uint8_t armed=0;
volatile uint8_t cell_count=0;
volatile uint8_t step=1;
volatile uint8_t forward=1;
volatile uint8_t rising=1;
volatile uint8_t zcfound=0;
volatile uint8_t bemfcounter=0;
volatile uint8_t old_routine=1;
volatile uint8_t temp_comp_pwm=0;
volatile int16_t actual_current=0;
volatile int16_t use_current_limit_adjust=2000;
uint16_t e_rpm=0;
static uint8_t bad_count=0, filter_level=1, prop_brake_active=0;
static uint16_t smoothed_current=0, current_samples[4], current_index=0;
static uint16_t temp_advance=16, auto_advance_level=16;
static uint16_t low_cell_volt_cutoff=330;
static uint16_t polling_mode_changeover=1000, reverse_speed_threshold=1000;
static uint16_t minimum_duty_cycle=0, min_startup_duty=0, startup_max_duty_cycle=400;
static int32_t stall_protection_adjust=0;
static uint16_t stall_protect_target_interval=6500;
static uint16_t max_ramp_startup=2, max_ramp_low_rpm=6, max_ramp_high_rpm=16;
static uint8_t ramp_divider=0;
static fastPID currentPid={0,400UL,0UL,1000UL,0,0,0,0,20000,100000};
static fastPID stallPid={0,1UL,0UL,50UL,0,0,0,0,10000,50000};

#if ESC_POWER_BRINGUP_ENABLE
static uint8_t power_bringup_gate=0;
static uint8_t power_bringup_pwm=0;
static uint8_t power_bringup_cmp=0;

static void powerBringupAllOff(void)
{
    allOff();
    maskPhaseInterrupts();
    power_bringup_gate=0;
    power_bringup_pwm=0;
    power_bringup_cmp=0;
}

bit powerBringupHandleCommand(char *command, char *response)
{
    uint8_t step_number;
    uint8_t spin_step;
    uint16_t duty;
    uint32_t elapsed_us;
    /* Fixed-width bench-command fields (see commandBufferIsComplete()). */
    uint16_t duty_pct;
    uint16_t step_ms;
    uint16_t step_count;
    uint16_t window_ms;
    uint8_t phase_index;
    uint8_t cmp_prev;
    uint8_t cmp_now;
    uint16_t cmp_edges;
    /* Diagnostic self-check: how many low-side return phases the current CCER
     * actually enables (see escPhaseLowEnableCount()).  A valid six-step step
     * must show >= 1 (1 non-complementary, 2 complementary); 0 means no
     * two-phase current path exists. */
    uint8_t lo_enable;
    uint8_t lo_max;

    if(strcmp(command,"status")==0) {
        sprintf(response,"PB node=%u nf=%u gate=%u pwm=%u cmp=%u",
                (unsigned int)ESC_NODE_ADDRESS,
                (unsigned int)driverFaultPresent(),
                (unsigned int)escPowerStageEnabled(),
                (unsigned int)power_bringup_pwm,
                (unsigned int)power_bringup_cmp);
        return 1;
    }
    if(strcmp(command,"alloff")==0 || strcmp(command,"pwm off")==0 ||
       strcmp(command,"gate off")==0) {
        powerBringupAllOff();
        sprintf(response,"OK node=%u alloff",(unsigned int)ESC_NODE_ADDRESS);
        return 1;
    }
    if(strcmp(command,"gate on")==0) {
        powerBringupAllOff();
        if(driverFaultPresent() || !escSetPowerStageEnable(1)) {
            powerBringupAllOff();
            sprintf(response,"ERR node=%u nf=%u gate=0 rd=%u",
                    (unsigned int)ESC_NODE_ADDRESS,
                    (unsigned int)driverFaultPresent(),
                    (unsigned int)driverEnableReadback());
        } else {
            /* DRV8320 keeps nFAULT low during tWAKE.  Wait before exposing
             * gate-on success to the diagnostic PWM commands. */
            /* TMR1-based AM32 delay; board HAL delay is coarse, not a ms unit. */
            delayMillis(5UL);
            if(driverFaultPresent()) {
                powerBringupAllOff();
                sprintf(response,"ERR node=%u nf=%u gate=0 rd=%u",
                        (unsigned int)ESC_NODE_ADDRESS,
                        (unsigned int)driverFaultPresent(),
                        (unsigned int)driverEnableReadback());
                return 1;
            }
            power_bringup_gate=1;
            sprintf(response,"OK node=%u gate=1 nf=%u rd=%u",
                    (unsigned int)ESC_NODE_ADDRESS,
                    (unsigned int)driverFaultPresent(),
                    (unsigned int)driverEnableReadback());
        }
        return 1;
    }
    if(strcmp(command,"pwm test 5")==0) {
        if(!power_bringup_gate || driverFaultPresent()) {
            powerBringupAllOff();
            sprintf(response,"ERR node=%u pwm=0 nf=%u",
                    (unsigned int)ESC_NODE_ADDRESS,
                    (unsigned int)driverFaultPresent());
            return 1;
        }
        /* Use an existing AM32 phase: step 1 of the six-step sequence is
         * "A high side chopping + B low side static + C float"
         * (docs/ref/AM32/Mcu/g431/Src/phaseouts.c comStep case 1), so phaseAB()
         * must enable both CC1E and CC2NE.  The 2026-10-13 fix sets that;
         * lo= reports the register read-back so a missing low-side return path
         * shows up without a scope. */
        duty=(uint16_t)(((uint32_t)PWM_AUTORELOAD*5UL)/100UL);
        SET_AUTO_RELOAD_PWM((uint16_t)PWM_AUTORELOAD);
        SET_DUTY_CYCLE_ALL(duty);
        phaseAB();
        power_bringup_pwm=1;
        lo_enable=escPhaseLowEnableCount();
        sprintf(response,"OK node=%u pwm=1 duty=5 lo=%u",
                (unsigned int)ESC_NODE_ADDRESS,(unsigned int)lo_enable);
        return 1;
    }
    if(strcmp(command,"spin test 100")==0) {
        if(!power_bringup_gate || driverFaultPresent()) {
            powerBringupAllOff();
            sprintf(response,"ERR node=%u spin=0 nf=%u",
                    (unsigned int)ESC_NODE_ADDRESS,
                    (unsigned int)driverFaultPresent());
            return 1;
        }
        duty=(uint16_t)(((uint32_t)PWM_AUTORELOAD*5UL)/100UL);
        SET_AUTO_RELOAD_PWM((uint16_t)PWM_AUTORELOAD);
        SET_DUTY_CYCLE_ALL(duty);
        power_bringup_pwm=1;
        for(elapsed_us=0U,spin_step=1U; elapsed_us<100000U;
            elapsed_us=(uint16_t)(elapsed_us+500U)) {
            if(driverFaultPresent()) {
                powerBringupAllOff();
                sprintf(response,"ERR node=%u spin=fault",
                        (unsigned int)ESC_NODE_ADDRESS);
                return 1;
            }
            comStep((int)spin_step);
            delayMicros(500U);
            spin_step++;
            if(spin_step>6U) spin_step=1U;
        }
        powerBringupAllOff();
        sprintf(response,"OK node=%u spin=100ms",
                (unsigned int)ESC_NODE_ADDRESS);
        return 1;
    }
    if(command[0]=='d' && command[1]=='r' && command[2]=='a' &&
       command[3]=='g' && command[4]==' ') {
        /* `drag <d> <ss> <nn>` -- bounded open-loop six-step drag.
         *
         * `spin test 100` is 500us/step at 5% duty: ~33 electrical
         * revolutions in 100ms.  That is invisible on a scope and far too
         * little torque for a 5" outrunner, so "vibration, no rotation" from
         * it says nothing about the power stage or the phase order.
         *
         * This command instead holds each of the six power combinations for
         * `ss` milliseconds at `d`% duty while counting comparator output
         * transitions.  One transition per commutation interval means the
         * floating-phase BEMF path (divider -> CMP+ -> virtual neutral ->
         * CMPRES) is alive; zero transitions while the rotor turns means the
         * BEMF chain, not the power stage, is the problem.  It is a *forced*
         * drag: it never consults BEMF to advance the step, so it cannot be
         * mistaken for the AM32 startup/closed-loop path.
         *
         * Amplitude, not just speed, is what makes this valid: a 5" motor
         * spins up on a few percent duty, and the DRV8320 die temperature and
         * phase current stay bounded by the 3s ceiling below.  Keep the
         * propeller off and the supply current-limited.
         *
         * Bounded by construction: duty 1..9%, 1..50ms/step, 1..60 steps
         * => at most 3s, and every exit path (success, nFAULT, error) leaves
         * through powerBringupAllOff(). */
        duty_pct =(uint16_t)(command[5]-'0');
        step_ms  =(uint16_t)(((command[7]-'0')*10U)+(command[8]-'0'));
        step_count=(uint16_t)(((command[10]-'0')*10U)+(command[11]-'0'));
        if(duty_pct<1U || duty_pct>9U || step_ms<1U || step_ms>50U ||
           step_count<1U || step_count>60U) {
            sprintf(response,"ERR node=%u drag range",
                    (unsigned int)ESC_NODE_ADDRESS);
            return 1;
        }
        if(!power_bringup_gate || driverFaultPresent()) {
            powerBringupAllOff();
            sprintf(response,"ERR node=%u drag=0 nf=%u",
                    (unsigned int)ESC_NODE_ADDRESS,
                    (unsigned int)driverFaultPresent());
            return 1;
        }
        /* The comparator owns P4.1; leave its interrupts closed so the drag
         * delay loop, not a CMP ISR, samples CMPRES. */
        maskPhaseInterrupts();
        duty=(uint16_t)(((uint32_t)PWM_AUTORELOAD*duty_pct)/100UL);
        SET_AUTO_RELOAD_PWM((uint16_t)PWM_AUTORELOAD);
        SET_DUTY_CYCLE_ALL(duty);
        power_bringup_pwm=1;
        cmp_edges=0U;
        cmp_prev=(uint8_t)getCompOutputLevel();
        /* lo= tracks the largest number of low-side return phases any step in
         * this drag actually enabled.  A correct six-step sequence shows
         * lo >= 1 on every step: one high side chopping plus the opposite low
         * side static (lo=2 when the complementary synchronous-rectification
         * switch is on).  lo=0 means every step enabled only its high side:
         * no two-phase current path, no torque, rotor cannot move -- which is
         * exactly a "beeps but will not spin" report. */
        lo_max=0U;
        spin_step=1U;
        for(step_number=0U; step_number<step_count; step_number++) {
            comStep((int)spin_step);
            lo_enable=escPhaseLowEnableCount();
            if(lo_enable>lo_max) lo_max=lo_enable;
            for(elapsed_us=0U; elapsed_us<(uint32_t)step_ms*1000UL;
                elapsed_us+=100UL) {
                if(driverFaultPresent()) {
                    powerBringupAllOff();
                    sprintf(response,"ERR node=%u drag=fault st=%u",
                            (unsigned int)ESC_NODE_ADDRESS,
                            (unsigned int)spin_step);
                    return 1;
                }
                cmp_now=(uint8_t)getCompOutputLevel();
                if(cmp_now!=cmp_prev) { cmp_prev=cmp_now; cmp_edges++; }
                delayMicros(100UL);      /* feeds the watchdog internally */
            }
            spin_step++;
            if(spin_step>6U) spin_step=1U;
        }
        powerBringupAllOff();
        sprintf(response,"OK node=%u drag duty=%u ms=%u st=%u z=%u lo=%u nf=%u",
                (unsigned int)ESC_NODE_ADDRESS,(unsigned int)duty_pct,
                (unsigned int)step_ms,(unsigned int)step_count,
                (unsigned int)cmp_edges,(unsigned int)lo_max,
                (unsigned int)driverFaultPresent());
        return 1;
    }
    if(command[0]=='o' && command[1]=='p' && command[2]=='e' &&
       command[3]=='n' && command[4]=='l' && command[5]=='o' &&
       command[6]=='o' && command[7]=='p' && command[8]==' ') {
        /* Bounded forced commutation for scope-triggered power-stage tests.
         * This never reads BEMF and exists only in power-bringup. */
        duty_pct=(uint16_t)(command[9]-'0');
        step_ms=(uint16_t)(((command[11]-'0')*10U)+(command[12]-'0'));
        step_count=(uint16_t)(((command[14]-'0')*10U)+(command[15]-'0'));
        if(duty_pct<1U || duty_pct>9U || step_ms<1U || step_ms>50U ||
           step_count<1U || step_count>60U) {
            sprintf(response,"ERR node=%u openloop range",
                    (unsigned int)ESC_NODE_ADDRESS);
            return 1;
        }
        if(!power_bringup_gate || driverFaultPresent()) {
            powerBringupAllOff();
            sprintf(response,"ERR node=%u openloop=0 nf=%u",
                    (unsigned int)ESC_NODE_ADDRESS,
                    (unsigned int)driverFaultPresent());
            return 1;
        }
        maskPhaseInterrupts();
        duty=(uint16_t)(((uint32_t)PWM_AUTORELOAD*duty_pct)/100UL);
        SET_AUTO_RELOAD_PWM((uint16_t)PWM_AUTORELOAD);
        SET_DUTY_CYCLE_ALL(duty);
        power_bringup_pwm=1;
        spin_step=1U;
        for(step_number=0U; step_number<step_count; step_number++) {
            comStep((int)spin_step);
            for(elapsed_us=0U; elapsed_us<(uint32_t)step_ms*1000UL;
                elapsed_us+=100UL) {
                if(driverFaultPresent()) {
                    powerBringupAllOff();
                    sprintf(response,"ERR node=%u openloop=fault st=%u",
                            (unsigned int)ESC_NODE_ADDRESS,
                            (unsigned int)spin_step);
                    return 1;
                }
                delayMicros(100UL);
            }
            spin_step++;
            if(spin_step>6U) spin_step=1U;
        }
        powerBringupAllOff();
        sprintf(response,"OK node=%u openloop duty=%u ms=%u st=%u nf=%u",
                (unsigned int)ESC_NODE_ADDRESS,(unsigned int)duty_pct,
                (unsigned int)step_ms,(unsigned int)step_count,
                (unsigned int)driverFaultPresent());
        return 1;
    }
    if(command[0]=='b' && command[1]=='e' && command[2]=='m' &&
       command[3]=='f' && command[4]==' ') {
        /* `bemf <sss> <p>` -- sample one floating-phase comparator input.
         *
         * The rotor is turned by hand, or the motor is coasting after a drag.
         * A live chain shows comparator transitions on each electrical
         * half-revolution; a dead divider, a stuck CMP- path, or a
         * mis-selected CMP+ input shows none on that phase.  This is the
         * one test that separates "no BEMF reaching the comparator" from
         * "BEMF fine, startup logic wrong" without any closed loop.
         *
         * It does *not* touch the gate: with the driver disabled all six FETs
         * are off and the phase node already floats to the motor BEMF, and
         * with the gate on but PWM off the phases are equally Hi-Z.  It only
         * refuses while PWM is actually driving a phase, where the "floating"
         * phase would carry a chopped level instead of BEMF. */
        window_ms=(uint16_t)(((command[5]-'0')*100U)+
                             ((command[6]-'0')*10U)+(command[7]-'0'));
        phase_index=(uint8_t)(command[9]-'0');
        if(window_ms<1U || window_ms>500U) {
            sprintf(response,"ERR node=%u bemf range",
                    (unsigned int)ESC_NODE_ADDRESS);
            return 1;
        }
        if(power_bringup_pwm) {
            sprintf(response,"ERR node=%u bemf pwm=1",
                    (unsigned int)ESC_NODE_ADDRESS);
            return 1;
        }
        maskPhaseInterrupts();
        changeCompInput((phase_index==0U)?PHASE_A_COMP:
                        ((phase_index==1U)?PHASE_B_COMP:PHASE_C_COMP));
        cmp_edges=0U;
        cmp_prev=(uint8_t)getCompOutputLevel();
        for(elapsed_us=0U; elapsed_us<(uint32_t)window_ms*1000UL;
            elapsed_us+=100UL) {
            cmp_now=(uint8_t)getCompOutputLevel();
            if(cmp_now!=cmp_prev) { cmp_prev=cmp_now; cmp_edges++; }
            delayMicros(100UL);
        }
        sprintf(response,"OK node=%u bemf ph=%u ms=%u z=%u lvl=%u nf=%u",
                (unsigned int)ESC_NODE_ADDRESS,(unsigned int)phase_index,
                (unsigned int)window_ms,(unsigned int)cmp_edges,
                (unsigned int)cmp_prev,(unsigned int)driverFaultPresent());
        return 1;
    }
    if(command[0]=='s' && command[1]=='t' && command[2]=='e' &&
       command[3]=='p' && command[4]==' ') {
        step_number=(uint8_t)(command[5]-'0');
        if(step_number<1U || step_number>6U || command[6]!=0) {
            sprintf(response,"ERR node=%u step",(unsigned int)ESC_NODE_ADDRESS);
            return 1;
        }
        if(!power_bringup_gate || driverFaultPresent()) {
            powerBringupAllOff();
            sprintf(response,"ERR node=%u step=0 nf=%u",
                    (unsigned int)ESC_NODE_ADDRESS,
                    (unsigned int)driverFaultPresent());
            return 1;
        }
        comStep((int)step_number);
        power_bringup_pwm=1;
        /* lo= is the number of low-side return phases this step actually
         * enabled.  A correct six-step step must show lo >= 1: one high side
         * chopping and the opposite low side static (lo=2 in complementary
         * mode, where the chopping phase's own low side also conducts).
         * lo=0 means only the high side was enabled, so the phase has no
         * return path and the motor cannot produce torque. */
        lo_enable=escPhaseLowEnableCount();
        sprintf(response,"OK node=%u step=%u lo=%u",
                (unsigned int)ESC_NODE_ADDRESS,(unsigned int)step_number,
                (unsigned int)lo_enable);
        return 1;
    }
    if(strcmp(command,"cmp on")==0) {
        if(!power_bringup_gate || driverFaultPresent()) {
            powerBringupAllOff();
            sprintf(response,"ERR node=%u cmp=0 nf=%u",
                    (unsigned int)ESC_NODE_ADDRESS,
                    (unsigned int)driverFaultPresent());
        } else {
            enableCompInterrupts();
            power_bringup_cmp=1;
            sprintf(response,"OK node=%u cmp=1",
                    (unsigned int)ESC_NODE_ADDRESS);
        }
        return 1;
    }
    if(strcmp(command,"cmp off")==0) {
        maskPhaseInterrupts();
        power_bringup_cmp=0;
        sprintf(response,"OK node=%u cmp=0",
                (unsigned int)ESC_NODE_ADDRESS);
        return 1;
    }
    return 0;
}
#endif

int32_t doPidCalculations(fastPID *p,int actual,int target)
{
    p->error=(int32_t)actual-(int32_t)target;
    p->integral += p->error*(int32_t)p->Ki;
    if(p->integral>p->integral_limit)p->integral=p->integral_limit;
    if(p->integral<-p->integral_limit)p->integral=-p->integral_limit;
    p->derivative=(int32_t)p->Kd*(p->error-p->last_error);
    p->last_error=p->error;
    p->pid_output=p->error*(int32_t)p->Kp+p->integral+p->derivative;
    if(p->pid_output>p->output_limit)p->pid_output=p->output_limit;
    if(p->pid_output<-p->output_limit)p->pid_output=-p->output_limit;
    return p->pid_output;
}

uint16_t getSmoothedCurrent(void)
{
    uint16_t sample;
    esc_irq_state_t irq_state;
    ESC_IRQ_SAVE(irq_state);
    sample=ADC_raw_current;
    ESC_IRQ_RESTORE(irq_state);
    smoothed_current=(uint16_t)(smoothed_current-current_samples[current_index]+sample);
    current_samples[current_index]=sample;
    current_index=(uint16_t)((current_index+1U)&3U);
    return (uint16_t)(smoothed_current>>2);
}

void changeCompInput(uint8_t phase)
{
    /* A commutation changes the floating phase. Drop any old-phase pending
     * comparator event; the closed-loop caller arms the new expected edge. */
    maskPhaseInterrupts();
    CMPIF=0;
    CMPEXCFG=phase;
}

void getBemfState(void)
{
    uint8_t current_state;
    current_state=(uint8_t)!getCompOutputLevel();
    if(rising) {
        if(current_state) { bemfcounter++; bad_count=0; }
        else if(++bad_count>3U) bemfcounter=0;
    } else {
        if(!current_state) { bemfcounter++; bad_count=0; }
        else if(++bad_count>3U) bemfcounter=0;
    }
}

void commutate(void)
{
    esc_irq_state_t irq_state;
    if(forward) {
        step++;
        if(step>6U) { step=1; }
        rising=(uint8_t)(step&1U);
    } else {
        if(step<=1U) { step=6; }
        else step--;
        rising=(uint8_t)!(step&1U);
    }
    ESC_IRQ_SAVE(irq_state);
    if(!prop_brake_active) comStep(step);
    ESC_IRQ_RESTORE(irq_state);
    changeCompInput((step==1U||step==4U)?PHASE_C_COMP:
                    ((step==2U||step==5U)?PHASE_A_COMP:PHASE_B_COMP));
    /* 上游回绕处写的是 desync_check=1（参考 docs/ref/AM32/Src/main.c:875-877、
     * 883-885），不是 old_routine=1：回绕即退回 polling 会在第一个电周期内
     * 关掉 CMP 重武装（PeriodElapsedCallback 只在 !old_routine 时重武装），
     * 闭环再也进不去。本移植暂无失步检测机理（残留风险，见报告），此处只回绕。
     * 低速回 polling（参考上游 main.c:897-901，用本移植已有的
     * commutation_interval 代替 average_interval）。 */
    if(commutation_interval>(uint32_t)polling_mode_changeover+500UL) old_routine=1;
    bemfcounter=0; zcfound=0;
}

void PeriodElapsedCallback(void)
{
    DISABLE_COM_TIMER_INT();
    commutate();
    commutation_interval=(commutation_interval+((uint32_t)(lastzctime+thiszctime)>>1))>>1;
    if(eepromBuffer.fields.auto_advance==0U)
        advance=(uint16_t)((commutation_interval*(uint32_t)temp_advance)>>6);
    else
        advance=(uint16_t)((commutation_interval*(uint32_t)auto_advance_level)>>6);
    waitTime=(uint16_t)((commutation_interval>>1)-advance);
    if(!old_routine) enableCompInterrupts();
    if(zero_crosses<10000UL) zero_crosses++;
}

void interruptRoutine(void)
{
    uint8_t i;
    esc_irq_state_t irq_state;
    for(i=0;i<filter_level;i++) {
        if(getCompOutputLevel()==rising) {
            /* A filtered edge was not the AM32 zero crossing. The ISR masked
             * both CMP edges, so re-arm this same expected edge before exit. */
            enableCompInterrupts();
            return;
        }
    }
    ESC_IRQ_SAVE(irq_state);
    maskPhaseInterrupts();
    lastzctime=thiszctime;
    thiszctime=INTERVAL_TIMER_COUNT();
    SET_INTERVAL_TIMER_COUNT(0);
    SET_AND_ENABLE_COM_INT((uint16_t)(waitTime+1U));
    ESC_IRQ_RESTORE(irq_state);
}

void startMotor(void)
{
    if(motor_start_pending) return;
    if (driverFaultPresent()) {
        running=0;
        allOff();
        SET_DUTY_CYCLE_ALL(0);
        return;
    }
    if(!running) {
        if (!escSetPowerStageEnable(1) || !escPowerStageEnabled()) {
            running=0;
            allOff();
            SET_DUTY_CYCLE_ALL(0);
            return;
        }
        /* DRV8320 tWAKE is up to 1ms. Do not start PWM/commutation in the
         * same ISR tick as ENABLE; motorStartTick() completes this later. */
        motor_start_pending=1;
        motor_start_wait_ticks=MOTOR_START_WAKE_TICKS;
        return;
    }
    enableCompInterrupts();
}

static void motorStartTick(void)
{
    if(!motor_start_pending) return;
    if(!armed || input<47U) {
        motor_start_pending=0;
        motor_start_wait_ticks=0;
        allOff();
        return;
    }
    if(motor_start_wait_ticks!=0U) {
        motor_start_wait_ticks--;
        return;
    }
    if(driverFaultPresent()) {
        motor_start_pending=0;
        armed=0;
        input=0;
        adjusted_input=0;
        inputSet=0;
        signalLockout();
        allOff();
        return;
    }
    motor_start_pending=0;
    commutate();
    commutation_interval=10000UL;
    SET_INTERVAL_TIMER_COUNT(5000);
    running=1;
    enableCompInterrupts();
}

static void stopMotor(void)
{
    input=0; duty_cycle_setpoint=0; duty_cycle=0;
    running=0; motor_start_pending=0; motor_start_wait_ticks=0;
    old_routine=1; zero_crosses=0;
    maskPhaseInterrupts(); allOff();
}

void escSerialStopMotor(void)
{
    stopMotor();
    signalSetInput(0U);
    signalLockout();
    armed=0U;
    inputSet=0U;
    adjusted_input=0U;
    zero_input_count=0U;
}

void setInput(void)
{
    uint16_t deadband;
    uint16_t input_snapshot;
    if(escSerialStopLatched()) {
        input=0U; adjusted_input=0U; duty_cycle_setpoint=0U;
        if(running) stopMotor();
        armed=0U; inputSet=0U;
        SET_DUTY_CYCLE_ALL(0);
        return;
    }
    deadband=(uint16_t)eepromBuffer.fields.servo.dead_band<<1;
    input_snapshot=signalGetInput();
    if(eepromBuffer.fields.bi_direction) {
        if(eepromBuffer.fields.rc_car_reverse) {
            if(input_snapshot>1000U+deadband) {
                if(forward==eepromBuffer.fields.dir_reversed) { adjusted_input=0; prop_brake_active=1; }
                if(!prop_brake_active) adjusted_input=(uint16_t)map(input_snapshot,1000L+deadband,2000L,47L,2047L);
            } else if(input_snapshot<1000U-deadband) {
                if(forward!=(uint8_t)(1U-eepromBuffer.fields.dir_reversed)) { adjusted_input=0; prop_brake_active=1; }
                if(!prop_brake_active) adjusted_input=(uint16_t)map(input_snapshot,0L,1000L-deadband,2047L,47L);
            } else { adjusted_input=0; prop_brake_active=0; }
        } else {
            if(input_snapshot>1000U+deadband) {
                if(forward==eepromBuffer.fields.dir_reversed) {
                    if(commutation_interval>(uint32_t)reverse_speed_threshold && duty_cycle<200U) { forward=(uint8_t)(1U-eepromBuffer.fields.dir_reversed); zero_crosses=0; old_routine=1; maskPhaseInterrupts(); }
                    else input_snapshot=1000U;
                }
                adjusted_input=(uint16_t)map(input_snapshot,1000L+deadband,2000L,47L,2047L);
            } else if(input_snapshot<1000U-deadband) {
                if(forward!=(uint8_t)(1U-eepromBuffer.fields.dir_reversed)) {
                    if(commutation_interval>(uint32_t)reverse_speed_threshold && duty_cycle<200U) { forward=eepromBuffer.fields.dir_reversed; zero_crosses=0; old_routine=1; maskPhaseInterrupts(); }
                    else input_snapshot=1000U;
                }
                adjusted_input=(uint16_t)map(input_snapshot,0L,1000L-deadband,2047L,47L);
            } else { adjusted_input=0; }
        }
    } else {
        /* UART 油门是舵机微秒刻度（设计书 §5.3：1000..2000），与上游
         * computeServoInput() 吃的脉宽是同一刻度
         *（参考 docs/ref/AM32/Src/signal.c:96-101）。按舵机阈值
         *（参考 docs/ref/AM32/Src/main.c:675-676：
         * low = low_threshold*2+750，high = high_threshold*2+1750）
         * 换算成 AM32 输入刻度，低于低阈值即为零油门。直接复制微秒值会让
         * 零油门停在 1000：解锁门（adjusted_input==0）永远打不开，
         * 一旦 armed 又会被当成大油门。 */
        uint16_t servo_low;
        uint16_t servo_high;
        servo_low=(uint16_t)((uint16_t)eepromBuffer.fields.servo.low_threshold*2U+750U);
        servo_high=(uint16_t)((uint16_t)eepromBuffer.fields.servo.high_threshold*2U+1750U);
        if(input_snapshot<=servo_low) adjusted_input=0;
        else if(input_snapshot>=servo_high) adjusted_input=2047;
        else {
            adjusted_input=(uint16_t)map((long)input_snapshot,(long)servo_low,(long)servo_high,47L,2047L);
            if(adjusted_input<=48U) adjusted_input=0;
        }
    }

    if(adjusted_input<47U) input=0;
#if AM32_SINE_SUPPORT
    else if(eepromBuffer.fields.use_sine_start)
        input=(adjusted_input<eepromBuffer.fields.sine_mode_changeover_thottle_level*20U)?
              (uint16_t)map(adjusted_input,30L,(long)eepromBuffer.fields.sine_mode_changeover_thottle_level*20L,47L,160L):
              (uint16_t)map(adjusted_input,(long)eepromBuffer.fields.sine_mode_changeover_thottle_level*20L,2047L,160L,2047L);
    else input=adjusted_input;
#else
    else input=adjusted_input;
#endif

    if(input<47U) {
        if(running && eepromBuffer.fields.brake_on_zero_throttle==1U) temp_comp_pwm=0;
        if(running && eepromBuffer.fields.brake_on_zero_throttle==2U) temp_comp_pwm=1;
        if(eepromBuffer.fields.brake_on_stop && !running) fullBrake();
        else if(!prop_brake_active) stopMotor();
        return;
    }
    /* ⚠⚠ 上游 setInput() 是"每收到一个输入帧"调用一次（200–500Hz），
     * 本移植把它放在 20kHz 循环里，因此这里必须**只在一次起动的入口触发
     * 一次**：否则每个 50µs tick 都会重放 allOff()+startMotor()，
     * startMotor() 会把 motor_start_wait_ticks 重置为 MOTOR_START_WAKE_TICKS，
     * 等待永远数不完 → ENABLE 以 20kHz 被反复拉高/关断（2026-10-14 实测：
     * ENABLE 高仅 60µs、DRV8320 每次都要走唤醒瞬态并拉低 nFAULT 约 1.1ms）
     * → 20kHz 环路的 nFAULT 瞬时保护清掉 armed，电机永远起不来。
     * `motor_start_pending` 正好是"本次起动已在进行中"的标记
     *（startMotor() 置位、motorStartTick() 在完成/失败时清零），
     * 用它门控即可保留上游语义又不再重复触发。 */
    if(armed && !running && !motor_start_pending) { allOff(); startMotor(); }
    if(armed) {
        duty_cycle_setpoint=(uint16_t)map(input,47L,2047L,(long)minimum_duty_cycle,2000L);
        if(zero_crosses<30UL && duty_cycle_setpoint<min_startup_duty) duty_cycle_setpoint=min_startup_duty;
        if(zero_crosses<30UL && duty_cycle_setpoint>startup_max_duty_cycle) duty_cycle_setpoint=startup_max_duty_cycle;
    }
}

void advanceincrement(void)
{
#if AM32_SINE_SUPPORT
    /* AM32 2.21 sine/gimbal body is kept behind this compile-time capability. */
    if(forward) { setPWMCompare1((uint16_t)PWM_AUTORELOAD); }
    else { setPWMCompare1(0); }
#else
    /* No sine table or gimbal output exists on this six-step board. */
    setPWMCompare1(0); setPWMCompare2(0); setPWMCompare3(0);
#endif
}

void zcfoundroutine(void)
{
    thiszctime=INTERVAL_TIMER_COUNT();
    SET_INTERVAL_TIMER_COUNT(0);
    commutation_interval=(thiszctime+3UL*commutation_interval)/4UL;
    advance=(uint16_t)(((uint32_t)temp_advance*commutation_interval)>>6);
    waitTime=(uint16_t)(commutation_interval/2UL-advance);
    while(INTERVAL_TIMER_COUNT()<waitTime) { if(zero_crosses<5UL) break; }
    SET_AND_ENABLE_COM_INT(waitTime);
    commutate(); bemfcounter=0; bad_count=0; zero_crosses++;
    if(eepromBuffer.fields.stall_protection || eepromBuffer.fields.rc_car_reverse) {
        if(zero_crosses>=20UL && commutation_interval<=2000UL) { old_routine=0; enableCompInterrupts(); }
    } else if(commutation_interval<(uint32_t)polling_mode_changeover) { old_routine=0; enableCompInterrupts(); }
}

void tenKhzRoutine(void)
{
    int32_t pid_result;
    uint16_t snapshot_current;
    uint16_t snapshot_volts;
    esc_irq_state_t irq_state;
    RELOAD_WATCHDOG_COUNTER();
    /* nFAULT is a live hardware level, not a latched state. While it reads
     * low with the motor running, cut PWM and disarm; recovery is automatic
     * once the pin returns high. Never halt: the debug console and the
     * control loop must stay alive through a fault. */
    if(driverFaultPresent() && running) {
        allOff();
        running=0;
        armed=0;
        input=0;
        adjusted_input=0;
        inputSet=0;
        SET_DUTY_CYCLE_ALL(0);
        signalLockout();
    }
    /* 软件启动下一次 ADC 转换（两通道交替）。原 PWM 触发（ADC_EPWMT）方案
     * 实测一次转换都不发生 → 电流限制失效，见 adc.c 头部说明。 */
    ADC_StartNextConversion();
    ESC_IRQ_SAVE(irq_state); snapshot_current=ADC_raw_current; snapshot_volts=ADC_raw_volts; ESC_IRQ_RESTORE(irq_state);
    if(snapshot_volts<=4095U)
        battery_voltage=(uint16_t)(((uint32_t)snapshot_volts*ADC_MILLIVOLT_REF*(uint32_t)VOLTAGE_DIVIDER)/(4095UL*10UL));
    else
        battery_voltage=0U;
    /* ⚠⚠ actual_current 的单位必须是**厘安**（A×100），与上游一致。
     * 依据：上游 Src/kiss_telemetry.c:19 明文注释 `// current in centiamps`，
     * 而所有下游消费者都按厘安标定 —— 电流环目标
     * `eepromBuffer.fields.limits.current*2*100`（本工程 main.c:794 原样搬来）、
     * 以及 `consumed_current += (actual_current<<16)/360`（mAh 计）。
     * 2026-10-13 查出的移植缺陷：原式
     *   raw*ADC_MILLIVOLT_REF/(4095*MILLIVOLT_PER_AMP)
     * 满量程只有 100（A = 100 安），比上游小 100 倍（48 位域的 12 位 ADC、
     * 5000mV 参考、INA180A2 50mV/A → 满量程 100A）。于是电流环永远认为
     * 「远未到限流」（error = actual - target 恒为大幅负值 → pid_output 被
     * 负向饱和 → use_current_limit_adjust 被推到 2000），
     * **电流限制完全失效**，起动时占空比可以一路爬到 100%。
     * 补上 ×100 后满量程 = 10000 厘安 = 100A，与上游同一单位。
     * 为什么能不同：上游是 16 位 ADC、3300mV 参考、另有 CURRENT_OFFSET 零点；
     * 本板是 12 位、5000mV 参考、INA180A2 50mV/A。公式形式可以不同，
     * 但**单位必须与上游一致**，否则与上游搬来的阈值/目标值不匹配。 */
    actual_current=(int16_t)(((uint32_t)getSmoothedCurrent()*ADC_MILLIVOLT_REF*100UL)/(4095UL*(uint32_t)MILLIVOLT_PER_AMP));
    setInput();
    signalTimeoutTick();
    motorStartTick();
    duty_cycle=duty_cycle_setpoint; ramp_count++; one_khz_loop_counter++;
    if(!armed && inputSet && adjusted_input==0U) {
        /* 参考 docs/ref/AM32/Src/signal.c:175-177：上游在每次输入帧回调
         *（transfercomplete）里对零油门递增 zero_input_count；本移植没有
         * 逐帧回调，等价地在每个零油门控制周期递增。armed_timeout_count
         * 只做约 1 秒门控（参考 docs/ref/AM32/Src/main.c:1364-1365）。
         * 无信号时 inputSet 为 0，门直接关闭，不会误解锁。 */
        zero_input_count++;
        if(++armed_timeout_count>LOOP_FREQUENCY_HZ) {
            if(zero_input_count>30U) {
                armed=1;
                /* 解锁音是 input chime，不是 playStartupTune
                 *（参考 docs/ref/AM32/Src/main.c:1376-1389；
                 * playStartupTune 只在上电窗口调用，见 main() 尾部）。
                 * 但本函数跑在 TMR4 ISR 里（20kHz，硬件固定 0 级、最低），
                 * 而解锁蜂鸣阻塞约 300ms 并在内部关总中断：
                 * 在 ISR 里执行会卡死换相链与串口（零油门约 2 秒后给油门即
                 * P4.1 熄灭、P1.7 长低、必须断电）。此处只置 pending（次数
                 * 沿用上游语义：需报电芯数时连播，否则单次），production
                 * 主循环在 escSerialPoll() 后消费执行。
                 * 此处沿用已有功率级状态：production 默认关闭时本音物理静默
                 * 但语义正确，其段尾 allOff() 只会重申关闭；功率级之后由
                 * startMotor() 按需使能，不在这里动。 */
                if(cell_count==0U && eepromBuffer.fields.low_voltage_cut_off==1U) {
                    cell_count=(uint8_t)(battery_voltage/370U);
                    input_tune_pending=cell_count;
                } else {
                    input_tune_pending=1;
                }
                /* 串行输入既不是舵机 PWM 也不是 DShot，对应上游
                 * main.c:1390-1392 的 !servoPwm && !dshot 分支。 */
                eepromBuffer.fields.rc_car_reverse=0;
            } else {
                inputSet=0;
                armed_timeout_count=0;
            }
        }
    } else if(!armed && inputSet) {
        /* 非零油门：门控清零（参考上游 main.c:1398-1400），计数清零
         *（参考上游 transfercomplete，signal.c:178-180）。 */
        armed_timeout_count=0;
        zero_input_count=0;
    }
    /* 起动期 BEMF 滤波加严（参考 docs/ref/AM32/Src/main.c:1962-1973；
     * 用本移植的 AM32_BEMF_THRESHOLD 代 TARGET_MIN_BEMF_COUNTS）。 */
    if(zero_crosses<5UL) {
        if(eepromBuffer.fields.bi_direction) {
            min_bemf_counts_up=AM32_BEMF_THRESHOLD+1U;
            min_bemf_counts_down=AM32_BEMF_THRESHOLD+1U;
        } else {
            min_bemf_counts_up=AM32_BEMF_THRESHOLD*2U;
            min_bemf_counts_down=AM32_BEMF_THRESHOLD*2U;
        }
    } else {
        min_bemf_counts_up=AM32_BEMF_THRESHOLD;
        min_bemf_counts_down=AM32_BEMF_THRESHOLD;
    }
    /* 上游 main.c:1420 以 old_routine 为真作为 polling/起动模式的判据；
     * 反写成假会让起动轮询永不执行、闭环也进不去，电机转不起来。 */
    if(old_routine && running) { maskPhaseInterrupts(); getBemfState(); if(!zcfound && bemfcounter>min_bemf_counts_up) { zcfound=1; zcfoundroutine(); } }
    if(one_khz_loop_counter>AM32_PID_DIVIDER) {
        one_khz_loop_counter=0;
        if(eepromBuffer.fields.limits.current && running) {
            pid_result=doPidCalculations(&currentPid,actual_current,(int32_t)eepromBuffer.fields.limits.current*200L);
            use_current_limit_adjust=(int16_t)(use_current_limit_adjust-(pid_result/10000L));
            if(use_current_limit_adjust<1) use_current_limit_adjust=1;
            if(use_current_limit_adjust>2000) use_current_limit_adjust=2000;
        }
        if(eepromBuffer.fields.stall_protection && running) {
            stall_protection_adjust+=doPidCalculations(&stallPid,(int32_t)commutation_interval,stall_protect_target_interval);
            if(stall_protection_adjust<0) stall_protection_adjust=0;
            if(stall_protection_adjust>150L*10000L) stall_protection_adjust=150L*10000L;
        }
    }
    if(ramp_count>ramp_divider) {
        ramp_count=0;
        if(zero_crosses<150UL||last_duty_cycle<150U) max_duty_cycle_change=max_ramp_startup;
        else if(commutation_interval>500UL) max_duty_cycle_change=max_ramp_low_rpm;
        else max_duty_cycle_change=max_ramp_high_rpm;
        if(duty_cycle>last_duty_cycle+max_duty_cycle_change) duty_cycle=(uint16_t)(last_duty_cycle+max_duty_cycle_change);
        if(last_duty_cycle>duty_cycle+max_duty_cycle_change) duty_cycle=(uint16_t)(last_duty_cycle-max_duty_cycle_change);
    } else duty_cycle=last_duty_cycle;
    if(!prop_brake_active && stall_protection_adjust>0L && input>47U) duty_cycle+=(uint16_t)(stall_protection_adjust/10000L);
    if(duty_cycle>(uint16_t)use_current_limit_adjust) duty_cycle=(uint16_t)use_current_limit_adjust;
    if(running && input<47U && eepromBuffer.fields.brake_on_zero_throttle>2U) {
        if(brake_countdown==0U) brake_countdown=(uint16_t)(eepromBuffer.fields.brake_on_zero_throttle-2U);
        else if(--brake_countdown==0U) { running=0; zero_crosses=0; }
    }
    if(snapshot_volts<=4095U && eepromBuffer.fields.low_voltage_cut_off) {
        /* Below the lowest AM32 per-cell cutoff (2.5V), fail closed: this can
         * be a real collapsed pack, not an uninitialized ADC value. */
        if(battery_voltage<2500U) {
            if(running) {
                stopMotor();
                SET_DUTY_CYCLE_ALL(0);
                return;
            }
        } else {
            if(cell_count==0U) cell_count=(uint8_t)(battery_voltage/370U);
            if(running && cell_count &&
               battery_voltage<(uint16_t)((uint32_t)cell_count*low_cell_volt_cutoff)) {
                stopMotor();
                SET_DUTY_CYCLE_ALL(0);
                return;
            }
        }
    }
    if(eepromBuffer.fields.auto_advance)
        auto_advance_level=(uint16_t)map(duty_cycle,100L,2000L,13L,23L);
    SET_AUTO_RELOAD_PWM((uint16_t)PWM_AUTORELOAD);
    adjusted_duty_cycle=(uint16_t)(((uint32_t)duty_cycle*(uint32_t)PWM_AUTORELOAD)/2000UL);
    SET_DUTY_CYCLE_ALL(adjusted_duty_cycle); last_duty_cycle=duty_cycle;
    if(driverFaultPresent()) return;
    if(signaltimeout>(LOOP_FREQUENCY_HZ>>1)) {
        if(armed) {
            stopMotor(); armed=0; input=0; adjusted_input=0; inputSet=0; zero_input_count=0;
            SET_DUTY_CYCLE_ALL(0); signalLockout(); escSoftwareReset();
        } else if(signaltimeout>(LOOP_FREQUENCY_HZ<<1)) {
            stopMotor(); armed=0; input=0; adjusted_input=0; inputSet=0; zero_input_count=0;
            SET_DUTY_CYCLE_ALL(0); signalLockout(); escSoftwareReset();
        }
    }
}

#if ESC_P17_BRINGUP
static void p17BringupLedInit(void)
{
    P41 = 1;
    P4_MODE_OUT_PP(GPIO_ModePin_1);
    P4_SPEED_HIGH(GPIO_ModePin_1);
    P4_DRIVE_HIGH(GPIO_ModePin_1);
}

static void p17BringupFastToggle(void)
{
    /* No-delay toggle prelude: proves instruction execution even if the
     * software delay calibration or clock is wrong. On a scope P4.1 shows
     * a fast square wave; naked eye sees dim glow instead of full on. */
    uint8_t i;

    for (i = 0; i < 200; i++) {
        P41 = 0;
        P41 = 1;
    }
}

static void p17BringupFlash(uint8_t count)
{
    uint8_t i;

    for (i = 0; i < count; i++) {
        P41 = 1;                 /* LED1 is active high: P4.1 -> LED -> R25 -> GND. */
        halDelayMs(1000);        /* nominal unit; stretches with Flash waits. */
        P41 = 0;
        halDelayMs(1000);
    }
    halDelayMs(2500);
}
#endif

int main(void)
{
#if ESC_P17_BRINGUP
    /* Isolated P1.7/UART1/clock diagnostic. Runs the product
     * configSystemClock(), then reports the outcome on LED1 and P1.7:
     * fault (IRC never stable) => slow 3-blink groups, no UART;
     * ok    => 2-blink groups + polled 0x55 bytes, baud = SYSCLK/416. */
    configSystemClock();
    EA = 0;

    /* NOTE: P4.7 has no test point on this board, so the system clock
     * is measured via the UART1 baud rate on P1.7 (baud = SYSCLK/416
     * with the 48MHz-assumed reload). */

    P17 = 1;
    P1_MODE_IN_HIZ(GPIO_ModePin_6);
    P1_PULL_UP_DISABLE(GPIO_ModePin_6);
    P1_PULL_DOWN_DISABLE(GPIO_ModePin_6);
    P1_MODE_OUT_PP(GPIO_ModePin_7);
    P1_SPEED_HIGH(GPIO_ModePin_7);
    P1_DRIVE_HIGH(GPIO_ModePin_7);
    p17BringupLedInit();
    p17BringupFastToggle();

    /* Fault = IRC never stabilised: stay on the reset-default clock
     * and triple-blink forever (no UART: its baud would be wrong). */
    if (escClockFaultPending()) {
        for (;;) {
            p17BringupFlash(3);
        }
    }
    UART1_Init();
    for (;;) {
        p17BringupFlash(2);
        TI = 0;
        SBUF = 0x55;
        while (!TI) {
            ;
        }
    }
#else
#if ESC_POWER_BRINGUP_ENABLE
    /* Power bring-up owns its UART command loop and leaves the PWM/CMP HAL
     * available. It has no AM32 20kHz control loop or software heartbeat. */
#elif ESC_DEBUG_UART_ENABLE && !ESC_TMP_PROD_CONSOLE
    uint16_t service_led_tick;
    uint8_t service_led_div;
#else
    uint8_t configured_ramp;
    uint8_t pending_tunes;
    esc_irq_state_t irq_state;
#endif
    initAfterJump(); initCorePeripherals(); loadEEpromSettings();
#if ESC_POWER_BRINGUP_ENABLE
    EA = 1;
    ES = 0;
    for(;;) {
        RELOAD_WATCHDOG_COUNTER();
        uartServicePoll();
        escSerialPoll();
    }
#elif ESC_DEBUG_UART_ENABLE && !ESC_TMP_PROD_CONSOLE
    /* Service/bench/full-bringup are UART-only images. Keep P4.1 as a
     * software heartbeat so comparator output cannot mask a dead CPU. */
    P41 = 0;
    P4_MODE_OUT_PP(GPIO_ModePin_1);
    P4_SPEED_HIGH(GPIO_ModePin_1);
    P4_DRIVE_HIGH(GPIO_ModePin_1);
    ES = 0;
    service_led_tick = INTERVAL_TIMER_COUNT();
    service_led_div = 0;
    for(;;) {
        RELOAD_WATCHDOG_COUNTER();
        uartServicePoll();
        escSerialPoll();
        /* TMR1 is a 16-bit 1 us counter: 50,000 us is the largest
         * convenient visible interval without a second timer. */
        if((uint16_t)(INTERVAL_TIMER_COUNT()-service_led_tick)>=50000U) {
            service_led_tick=INTERVAL_TIMER_COUNT();
            if(++service_led_div>=10U) {
                service_led_div = 0;
                if (P41) P41 = 0;
                else P41 = 1;
            }
        }
    }
#else
    forward=eepromBuffer.fields.dir_reversed?0U:1U;
    temp_advance=(eepromBuffer.fields.advance_level<4U)?
                 (uint16_t)(eepromBuffer.fields.advance_level<<3):
                 (uint16_t)(eepromBuffer.fields.advance_level-10U);
    if(eepromBuffer.fields.advance_level>42U ||
       (eepromBuffer.fields.advance_level>3U && eepromBuffer.fields.advance_level<10U)) temp_advance=16;
    auto_advance_level=temp_advance;
    low_cell_volt_cutoff=(uint16_t)eepromBuffer.fields.low_cell_volt_cutoff+250U;
    currentPid.Kp=(uint32_t)eepromBuffer.fields.current_P*2UL;
    currentPid.Ki=(uint32_t)eepromBuffer.fields.current_I;
    currentPid.Kd=(uint32_t)eepromBuffer.fields.current_D*2UL;
    stall_protect_target_interval=(uint16_t)TARGET_STALL_PROTECTION_INTERVAL;
    if(eepromBuffer.fields.bi_direction) polling_mode_changeover=500;
    reverse_speed_threshold=(uint16_t)map((long)(eepromBuffer.fields.motor_kv*40UL+20UL),300L,3000L,1000L,500L);
    if(eepromBuffer.fields.minimum_duty_cycle>0U && eepromBuffer.fields.minimum_duty_cycle<51U)
        minimum_duty_cycle=(uint16_t)eepromBuffer.fields.minimum_duty_cycle*10U;
    min_startup_duty=minimum_duty_cycle;
    if(eepromBuffer.fields.startup_power>49U && eepromBuffer.fields.startup_power<151U)
        min_startup_duty=(uint16_t)(minimum_duty_cycle+eepromBuffer.fields.startup_power);
    startup_max_duty_cycle=(uint16_t)(minimum_duty_cycle+400U);
    if(eepromBuffer.fields.max_ramp<10U) {
        ramp_divider=9U;
        max_ramp_startup=eepromBuffer.fields.max_ramp;
        max_ramp_low_rpm=eepromBuffer.fields.max_ramp;
        max_ramp_high_rpm=eepromBuffer.fields.max_ramp;
    } else {
        configured_ramp=(uint8_t)(eepromBuffer.fields.max_ramp/10U);
        if(configured_ramp<max_ramp_startup) max_ramp_startup=configured_ramp;
        if(configured_ramp<max_ramp_low_rpm) max_ramp_low_rpm=configured_ramp;
        if(configured_ramp<max_ramp_high_rpm) max_ramp_high_rpm=configured_ramp;
    }
    temp_comp_pwm=eepromBuffer.fields.comp_pwm;
    setVolume(eepromBuffer.fields.beep_volume);
    /* 安全启动蜂鸣窗口：nFAULT 高时临时使能 DRV8320，播放上游三音启动音，
     * 随后 allOff + 关闭 ENABLE，回到默认关断状态等待正常解锁。
     * 只允许短暂蜂鸣，不启动电机（解锁后由 startMotor() 按需使能）。
     * ESC_POWER_STAGE_ENABLE=0 的语义不变：默认不保持功率级开启。 */
    playStartupTuneWithPowerStageWindow();
    for(;;) {
        escSerialPoll();
        /* 解锁蜂鸣递延执行（置位见 tenKhzRoutine）：ISR 只置
         * input_tune_pending，这里关中断取走并清零（避免与 20kHz 中断的
         * 置位竞态造成重复播放），再开中断执行阻塞蜂鸣。蜂鸣沿用上游
         * 时序（单次约 300ms，连播时段间 100ms，参考
         * docs/ref/AM32/Src/main.c:1376-1389）；段内 delayMicros() 自带
         * 喂狗，段尾再显式喂一次。service 分支是 UART-only，不经过这里。 */
        ESC_IRQ_SAVE(irq_state);
        pending_tunes=input_tune_pending;
        input_tune_pending=0;
        ESC_IRQ_RESTORE(irq_state);
        while(pending_tunes--) {
            playInputTune();
            delayMillis(100);
            RELOAD_WATCHDOG_COUNTER();
        }
    }
#endif
#endif
}
#endif /* !ESC_MINIMAL_ENGINE */
