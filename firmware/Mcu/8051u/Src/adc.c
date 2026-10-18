#include "adc.h"
#include "main.h"
#include "functions.h"

uint16_t xdata adc_dma_buffer[ADC_CHANNEL_NUM * ADC_STRIDE_WORDS] = {0};
uint16_t ADC_raw_volts;
uint16_t ADC_raw_current;
uint8_t adc_layout_ok = 0;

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

	DMA_ADC_RXAH = (uint16_t)adc_dma_buffer >> 8;
	DMA_ADC_RXAL = (uint16_t)adc_dma_buffer & 0xFF;    //DMA_ADC BUFFER ADDRESS

	DMA_ADC_CFG2 = 0x0D;	//CVTIMESEL(0b1101) = 64 conversions per channel

	/* CH0 = P1.0/ADC0 (VBUS) is enabled in CHSW0, CH14 = P0.6/ADC14 (current)
	 * in CHSW1.  The DMA stores enabled channels in ascending order, so the
	 * VBUS value is scan slot VOLTAGE_ADC_INDEX and the current value is slot
	 * CURRENT_ADC_INDEX. */
	DMA_ADC_CHSW0 = (uint8_t)(VOLTAGE_ADC_CHANNEL & 0xFF);
	DMA_ADC_CHSW1 = (uint8_t)(CURRENT_ADC_CHANNEL & 0xFF);

	DMA_ADC_AMT = 0x00;
	DMA_ADC_AMTH = 0x00;    //设置ADC转换1次

	DMA_ADC_ITVH = 0x00;
	DMA_ADC_ITVL = 0x00;    //设置ADC速度

	DMA_ADC_CFG = 0x00;       //DMA INTERRUPT DISABLE 最低优先级，数据最低优先级

	/* DMA start is intentionally compiled out for AI8051U_DIRECT_APP: the
	 * XDATA buffer address has not been confirmed to fit the 16-bit DMA
	 * address field.  Reference targets keep the original start. */
#ifndef AI8051U_DIRECT_APP
	DMA_ADC_CR = 0x80;      //DMA_ADC ENABLE
	DMA_ADC_CR |= 0x40;      //DMA_ADC ENABLE
#endif
}

void ADC_DMA_Callback(void)
{
	uint8_t voltage_slot;
	uint8_t current_slot;

	ADC_raw_volts = adc_dma_buffer[ADC_CH_AVG_WORD(VOLTAGE_ADC_INDEX)];
	ADC_raw_current = adc_dma_buffer[ADC_CH_AVG_WORD(CURRENT_ADC_INDEX)];

	/* The DMA writes the channel number of every slot: use it to prove that
	 * the slot order still matches the target mapping before the values are
	 * turned into a battery voltage or a current reading. */
	voltage_slot = ADC_CH_NUM(VOLTAGE_ADC_INDEX);
	current_slot = ADC_CH_NUM(CURRENT_ADC_INDEX);
	adc_layout_ok = (voltage_slot == ADC_VBUS_CHANNEL_NUM) &&
	                (current_slot == ADC_CURRENT_CHANNEL_NUM);
}

void Activate_ADC_DMA(void)
{
	DMA_ADC_CR |= 0x40;      //DMA_ADC ENABLE
}
