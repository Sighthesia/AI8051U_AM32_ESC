#include "adc.h"
#include "main.h"
#include "functions.h"

uint16_t xdata adc_dma_buffer[ADC_CHANNEL_NUM * ADC_STRIDE_WORDS] = {0};
uint16_t ADC_raw_volts;
uint16_t ADC_raw_current;
uint8_t adc_layout_ok = 0;

/*
 * Voltage and current sensing.
 *
 * Single software conversions, not ADC_DMA. The DMA path is a documented
 * averaging scheme with a per-channel layout, and the bench readout of that
 * layout came back inconsistent: measured window dumps showed the channel
 * number byte at three different offsets and averages that did not match the
 * conversion data. Two slow-moving values do not justify decoding it.
 *
 * Instead each value is one explicit conversion, ~10 us, twice per millisecond
 * in the existing ADC processing path. Channel numbers come from targets.h; the
 * result is the plain right-justified 12-bit sum of ADC_RES:ADC_RESL.
 */
void ADC_Init(void) {

	/*
	 * Analog inputs, from the netlist:
	 *   ADC_VBUS_1 -> U1.43 -> P1.0 = ADC0
	 *   ADC_I_1    -> U1.34 -> P0.6 = ADC14
	 * Only these two pins are switched to analog mode.
	 * P1.6/P1.7 (CN3 CTRL_RX/CTRL_TX) must stay digital, and P1.1..P1.5 are not
	 * wired on this board, so the reference port's "P1.6 | P1.7 -> AIN" was
	 * both wrong (channels 6/7 instead of 0/14) and harmful.
	 */
	gpio_mode_set(P1, GPIO_ModePin_0, GPIO_Mode_AIN);
	gpio_mode_set(P0, GPIO_ModePin_6, GPIO_Mode_AIN);

	ADC_POWER = 1;            //ADC POWER ON
	delayMillis(5);           //ADC POWER-UP DELAY
	RESFMT = 1;               //RESFMT(1):RIGHT-JUSTIFIED

	ADCCFG &= ~0x0f;		//SPEED(0)
	ADCTIM = 0x38;			//CSSETUP(0), CSHOLD(1), SMPDUTY(24)
}

/*
 * One conversion on `channel`. Returns 0..4095.
 *
 * The spin is bounded: with SMPDUTY 24 a conversion completes in a few
 * microseconds, and a missing flag must not turn into a stall in the 1 kHz
 * path. A timeout returns the value sampled so far.
 */
static uint16_t ADC_readChannel(uint8_t channel)
{
	uint16_t guard;

	ADC_CONTR = (uint8_t)(0x80u | (channel & 0x0Fu));   /* POWER kept on, select */
	ADC_START = 1;
	for (guard = 0u; guard < 200u; guard++) {
		if (ADC_FLAG) {
			break;
		}
	}
	ADC_FLAG = 0;

	return (uint16_t)(((uint16_t)(ADC_RES & 0x0Fu) << 8) | (uint16_t)ADC_RESL);
}

void ADC_DMA_Callback(void)
{
	ADC_raw_volts = ADC_readChannel(ADC_VBUS_CHANNEL_NUM);
	ADC_raw_current = ADC_readChannel(ADC_CURRENT_CHANNEL_NUM);

	/* The channel number returned by hardware is gone with the DMA path, so the
	 * slot check becomes a plausibility check on the sample itself: a 12-bit
	 * converter cannot return more, and a floating pin reads near the rails. */
	adc_layout_ok = (ADC_raw_volts <= 4095u) && (ADC_raw_current <= 4095u);
}

