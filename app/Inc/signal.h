#ifndef AM32_SIGNAL_H
#define AM32_SIGNAL_H
#include "common.h"
extern volatile uint8_t inputSet;
void detectInput(void);
void signalSetInput(uint16_t input_us);
void signalResetTimeout(void);
void signalLockout(void);
void signalTimeoutTick(void);
uint16_t signalGetInput(void);
void escSerialStopMotor(void);
#endif
