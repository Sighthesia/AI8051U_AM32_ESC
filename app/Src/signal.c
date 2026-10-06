#include "signal.h"
volatile uint8_t inputSet=0;
static uint8_t signal_seen=0;
void signalSetInput(uint16_t input_us)
{
    if(input_us==0U) newinput=0;
    else if(input_us<1000U) newinput=1000U;
    else if(input_us>2000U) newinput=2000U;
    else newinput=input_us;
    inputSet=1; signal_seen=1; signaltimeout=0;
}
void signalResetTimeout(void) { signaltimeout=0; signal_seen=1; }
void signalTimeoutTick(void) { if(signal_seen) signaltimeout++; else signaltimeout=0; }
void detectInput(void) { inputSet=1; }
