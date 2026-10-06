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
