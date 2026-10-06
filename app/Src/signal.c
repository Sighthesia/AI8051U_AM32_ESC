#include "signal.h"
volatile uint8_t inputSet=0;
void detectInput(void) { inputSet=1; }
