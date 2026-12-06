#ifndef ADC_H
#define ADC_H

#include "mcu.h"
#include "targets.h"

/* DMA_ADC conversions per channel, set through DMA_ADC_CFG2.CVTIMESEL
 * (Ai8051U manual 33.4.7: 0b1101 = 64 conversions, averaged by hardware). */
#define ADC_TRANS_NUM  64
#define ADC_CHANNEL_NUM 2

/*
 * DMA_ADC buffer layout (Ai8051U manual 33.4.10).
 *
 * Every enabled channel consumes (2 * n + 4) bytes with n = ADC_TRANS_NUM,
 * channels are stored in ascending channel number order:
 *
 *   +0 .. 2n-1 : raw conversions, high byte first
 *   +2n        : ADC channel number of this slot (1 byte)
 *   +2n+1      : average remainder (1 byte)
 *   +2n+2/+2n+3: average of the conversions, high byte / low byte
 *
 * The buffer is accessed as uint16_t[]; C251 stores multi byte values big
 * endian, which matches the DMA byte order, so the averaged value of the slot
 * "idx" is the last uint16_t word of that slot:
 *
 *   adc_dma_buffer[(idx + 1) * ADC_STRIDE_WORDS - 1]
 */
#define ADC_STRIDE_WORDS     (ADC_TRANS_NUM + 2)      /* (2n + 4) / 2 */
#define ADC_CH_AVG_WORD(idx) ((uint16_t)(((idx) + 1) * ADC_STRIDE_WORDS - 1))
#define ADC_CH_NUM_WORD(idx) ((uint16_t)((idx) * ADC_STRIDE_WORDS + ADC_TRANS_NUM))
/* The channel-number byte sits at the low half of its word: byte 2n is the
 * channel, byte 2n+1 the rounding remainder (manual 33.4.10). Reading the high
 * byte here made the layout self-check compare remainders against channel
 * numbers, so it could never pass. */
#define ADC_CH_NUM(idx)      ((uint8_t)(adc_dma_buffer[ADC_CH_NUM_WORD(idx)] & 0xFFu))

#define ADC_DMA_IRQHandler(val)				ADC_DMA_ISR(val) INTERRUPT(DMA_ADC_VECTOR)

extern uint16_t xdata adc_dma_buffer[];
extern uint16_t ADC_raw_volts;
extern uint16_t ADC_raw_current;
/* Set by ADC_DMA_Callback() when the slot/channel layout matches the target
 * mapping.  If it stays 0 the sampled values must not be trusted. */
extern uint8_t adc_layout_ok;
extern uint8_t ADC_timeouts;
extern uint16_t adc_callback_runs;

extern void ADC_Init(void);
/* One explicit conversion on `channel` (0..15), 0..4095. Exposed so diagnostic
 * builds can sweep every input instead of trusting the header's pin mapping. */
extern uint16_t ADC_readChannel(uint8_t channel);
extern void ADC_DMA_Callback(void);

#endif // !ADC_H
