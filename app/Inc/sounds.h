#ifndef AM32_SOUNDS_H
#define AM32_SOUNDS_H
#include "main.h"
void playStartupTune(void); void playInputTune(void); void playDefaultTone(void); void playChangedTone(void); void playInputTune2(void); void playBeaconTune3(void); void setVolume(uint8_t volume);
#if !ESC_DEBUG_UART_ENABLE
void playStartupTuneWithPowerStageWindow(void);
#endif
#endif
