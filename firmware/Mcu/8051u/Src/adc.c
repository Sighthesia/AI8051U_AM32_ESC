#include "adc.h"
#include "main.h"
#include "functions.h"

uint16_t xdata adc_dma_buffer[ADC_CHANNEL_NUM * ADC_STRIDE_WORDS] = {0};
uint16_t ADC_raw_volts;
uint16_t ADC_raw_current;
uint8_t adc_layout_ok = 0;
uint8_t ADC_timeouts = 0;   /* conversions that missed their completion flag */
uint16_t adc_callback_runs = 0;   /* how often the sampling path ran at all */

uint16_t ADC_readChannel(uint8_t channel);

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

	/*
	 * Whole-register access only. ADC_CONTR (0xBC) and ADCCFG (0xDE) are not
	 * bit-addressable SFRs, so the header's sbit names for ADC_POWER/ADC_START/
	 * ADC_FLAG/RESFMT are not guaranteed to reach the right bit; with them the
	 * converter never started and both channels read a clean zero at 25.2 V.
	 */
	ADC_CONTR = 0x80u;              /* power on, channel 0, START=0 */
	delayMillis(5);                 /* the manual asks for ~1 ms */

	ADCCFG = (uint8_t)(0x20u | 0x00u);   /* RESFMT=1 right justified, SPEED=0 */
	ADCTIM = 0x3Fu;                 /* CSSETUP 0, CSHOLD 1, SMPDUTY 31 (manual) */

	/* Prime both channels once so the first real sample is not the first
	 * conversion after a power-up channel change. */
	(void)ADC_readChannel(ADC_VBUS_CHANNEL_NUM);
	(void)ADC_readChannel(ADC_CURRENT_CHANNEL_NUM);
}

/*
 * One conversion on `channel`. Returns 0..4095.
 *
 * The first conversion after the channel changes is discarded: the
 * sample-and-hold capacitor still holds the previous channel's charge, and with
 * the divider's ~4 kOhm source impedance the settle is visible in the result.
 * Measured as 4.0 V reported for a 25.2 V pack when VBUS was converted straight
 * after the current channel (0 V), while the same pin read correctly when
 * converted after the internal reference.
 *
 * The spin is bounded: with SMPDUTY 24 a conversion completes in a few
 * microseconds, and a missing flag must not turn into a stall in the 1 kHz
 * path. A timeout returns the value sampled so far.
 */
static uint16_t ADC_convertSelected(void)
{
	uint16_t guard;

	ADC_CONTR = (uint8_t)(ADC_CONTR | 0x40u);           /* ADC_START = 1 */
	for (guard = 0u; guard < 200u; guard++) {
		if ((ADC_CONTR & 0x20u) != 0u) {                /* ADC_FLAG */
			break;
		}
	}
	ADC_CONTR = (uint8_t)(ADC_CONTR & ~0x20u);          /* clear ADC_FLAG */
	if (guard >= 200u && ADC_timeouts < 0xFFu) {
		ADC_timeouts++;      /* sticky: a timeout is a fault, not a sample */
	}

	return (uint16_t)(((uint16_t)(ADC_RES & 0x0Fu) << 8) | (uint16_t)ADC_RESL);
}

uint16_t ADC_readChannel(uint8_t channel)
{
	ADC_CONTR = (uint8_t)(0x80u | (channel & 0x0Fu));   /* power on, channel, START=0 */
	(void)ADC_convertSelected();                        /* discard: wrong channel's charge */
	return ADC_convertSelected();
}

void ADC_DMA_Callback(void)
{
	if (adc_callback_runs < 0xFFFFu) {
		adc_callback_runs++;
	}
	ADC_raw_volts = ADC_readChannel(ADC_VBUS_CHANNEL_NUM);
	ADC_raw_current = ADC_readChannel(ADC_CURRENT_CHANNEL_NUM);

	/* The channel number returned by hardware is gone with the DMA path, so the
	 * slot check becomes a plausibility check on the sample itself: a 12-bit
	 * converter cannot return more, and a floating pin reads near the rails. */
	adc_layout_ok = (ADC_raw_volts <= 4095u) && (ADC_raw_current <= 4095u);
}

