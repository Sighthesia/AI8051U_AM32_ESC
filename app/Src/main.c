/* AM32 2.21 control core. The only non-AM32 changes are the AI8051U HAL
 * calls, C251-width annotations, and the serial input seam. */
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

volatile uint16_t newinput=0, duty_cycle=0, lastzctime=0, thiszctime=0, waitTime=0;
volatile uint32_t commutation_interval=12500UL, zero_crosses=0;
uint16_t input=0, adjusted_input=0, battery_voltage=0, e_rpm=0;
int16_t actual_current=0;
uint8_t running=0, armed=0, cell_count=0, step=1, forward=1, rising=1, zcfound=0, bemfcounter=0;
volatile uint16_t signaltimeout=0;
volatile uint8_t temp_comp_pwm=0;
static uint8_t bad_count=0, old_routine=1, filter_level=1, prop_brake_active=0;
static uint16_t smoothed_current=0, current_samples[4], current_index=0;
static int16_t current_limit_adjust=2000;
static fastPID currentPid={0,400UL,0UL,1000UL,0,0,0,0,20000,100000};

int32_t doPidCalculations(fastPID *p,int actual,int target)
{
    p->error=(int32_t)actual-(int32_t)target;
    p->integral += p->error*(int32_t)p->Ki;
    if(p->integral>p->integral_limit)p->integral=p->integral_limit;
    if(p->integral<-p->integral_limit)p->integral=-p->integral_limit;
    p->derivative=(int32_t)p->Kd*(p->error-p->last_error); p->last_error=p->error;
    p->pid_output=p->error*(int32_t)p->Kp+p->integral+p->derivative;
    if(p->pid_output>p->output_limit)p->pid_output=p->output_limit;
    if(p->pid_output<-p->output_limit)p->pid_output=-p->output_limit;
    return p->pid_output;
}
uint16_t getSmoothedCurrent(void)
{
    smoothed_current=(uint16_t)(smoothed_current-current_samples[current_index]+ADC_raw_current);
    current_samples[current_index]=ADC_raw_current; current_index=(uint16_t)((current_index+1U)&3U);
    return (uint16_t)(smoothed_current>>2);
}
void changeCompInput(uint8_t phase) { CMPEXCFG=phase; }
void getBemfState(void)
{
    uint8_t level=(uint8_t)!getCompOutputLevel();
    if(rising) { if(level) bemfcounter++; else if(++bad_count>3) bemfcounter=0; }
    else { if(!level) bemfcounter++; else if(++bad_count>3) bemfcounter=0; }
}
void commutate(void)
{
    if(forward){ if(++step>6){step=1; old_routine=1;} rising=(uint8_t)(step&1U); }
    else { if(step--<=1){step=6; old_routine=1;} rising=(uint8_t)!(step&1U); }
    __disable_irq(); if(!prop_brake_active) comStep(step); __enable_irq();
    changeCompInput((step==1||step==4)?PHASE_C_COMP:(step==2||step==5)?PHASE_A_COMP:PHASE_B_COMP);
    bemfcounter=0; zcfound=0;
}
void PeriodElapsedCallback(void)
{
    DISABLE_COM_TIMER_INT(); commutate();
    commutation_interval=(commutation_interval+((uint32_t)(lastzctime+thiszctime)>>1))>>1;
    waitTime=(uint16_t)((commutation_interval>>1)-((commutation_interval*16UL)>>6));
    if(!old_routine) enableCompInterrupts(); if(zero_crosses<10000UL) zero_crosses++;
}
void interruptRoutine(void)
{
    uint8_t i; for(i=0;i<filter_level;i++) if(getCompOutputLevel()==rising) return;
    lastzctime=thiszctime; thiszctime=INTERVAL_TIMER_COUNT(); SET_INTERVAL_TIMER_COUNT(0);
    SET_AND_ENABLE_COM_INT((uint16_t)(waitTime+1U));
}
void startMotor(void) { if(!running){ commutate(); commutation_interval=10000UL; SET_INTERVAL_TIMER_COUNT(5000); running=1; } enableCompInterrupts(); }
void setInput(void)
{
    if(eepromBuffer.fields.bi_direction) adjusted_input=newinput;
    else adjusted_input=(newinput<1000U)?0U:(uint16_t)map(newinput,1000,2000,47,2047);
    if(adjusted_input<47U){ input=0; duty_cycle=0; if(running){running=0; old_routine=1; maskPhaseInterrupts(); allOff();} return; }
    input=adjusted_input; if(!armed) return; if(!running) startMotor();
    duty_cycle=(uint16_t)map(input,47,2047,1,2000);
}
void advanceincrement(void) { }
void zcfoundroutine(void)
{
    thiszctime=INTERVAL_TIMER_COUNT(); SET_INTERVAL_TIMER_COUNT(0);
    commutation_interval=(thiszctime+3UL*commutation_interval)/4UL;
    waitTime=(uint16_t)(commutation_interval/2UL-(16UL*commutation_interval>>6));
    while(INTERVAL_TIMER_COUNT()<waitTime && zero_crosses>=5UL) { }
    commutate(); bemfcounter=0; bad_count=0; zero_crosses++;
    if(commutation_interval<1000UL){old_routine=0;enableCompInterrupts();}
}
void tenKhzRoutine(void)
{
    RELOAD_WATCHDOG_COUNTER();
    battery_voltage=(uint16_t)(((uint32_t)ADC_raw_volts*ADC_MILLIVOLT_REF*VOLTAGE_DIVIDER)/(4095UL*10UL));
    actual_current=(int16_t)(((uint32_t)getSmoothedCurrent()*ADC_MILLIVOLT_REF)/(4095UL*MILLIVOLT_PER_AMP));
    if(!armed && adjusted_input==0) { if(++signaltimeout>LOOP_FREQUENCY_HZ/2U) armed=1; }
    if(running && eepromBuffer.fields.limits.current) {
        int32_t correction=doPidCalculations(&currentPid,actual_current,(int)eepromBuffer.fields.limits.current*2*100);
        current_limit_adjust=(int16_t)(current_limit_adjust-(correction/10000L));
        if(current_limit_adjust<1) current_limit_adjust=1;
        if(current_limit_adjust>2000) current_limit_adjust=2000;
    }
    setInput(); SET_AUTO_RELOAD_PWM((uint16_t)PWM_AUTORELOAD);
    if(duty_cycle>(uint16_t)current_limit_adjust) duty_cycle=(uint16_t)current_limit_adjust;
    SET_DUTY_CYCLE_ALL((uint16_t)(((uint32_t)duty_cycle*(uint32_t)PWM_AUTORELOAD)/2000UL));
    signaltimeout++;
}
int main(void)
{
    initAfterJump(); initCorePeripherals(); loadEEpromSettings(); setVolume(eepromBuffer.fields.beep_volume);
    temp_comp_pwm=eepromBuffer.fields.comp_pwm; if(!driverFaultPresent() && escPowerStageEnabled()) driverEnable();
    for(;;){ escSerialPoll(); }
}
