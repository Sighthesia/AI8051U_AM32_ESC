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

	/* 0xFFFF = 无限循环扫描（手册 33.4.4）：DMA 连续扫描两个通道，缓冲里
	 * 始终是最新一次扫描的结果，所以没有谁需要再触发一次。有限次模式
	 * (AMT=0, 1 次) 需要有人在每次扫描后调用 Activate_ADC_DMA()，本移植
	 * 里那个调用点已经没有了 —— 这正是电压/电流恒为 0 的一半原因。 */
	DMA_ADC_AMT = 0xFF;
	DMA_ADC_AMTH = 0xFF;

	DMA_ADC_ITVH = 0x00;
	DMA_ADC_ITVL = 0x00;    //设置ADC速度

	DMA_ADC_CFG = 0x00;       //DMA INTERRUPT DISABLE 最低优先级，数据最低优先级

	/* The DMA address field is 16 bit and refers to the internal extended data
	 * area (01:xxxx), i.e. the xdata bank - the same rule the ESC Bus TEL
	 * sender follows. adc_dma_buffer is xdata, so its low 16 bits address it,
	 * and verify_direct_app.py checks that it still sits in that bank.
	 *
	 * Off unless DIRECT_APP_ADC_ENABLE=1: a bench image wants voltage and
	 * current, a flight-image candidate must not guess at a sensor nobody has
	 * calibrated. */
#if DIRECT_APP_ADC_ENABLE
	DMA_ADC_CR = 0x80;      //DMA_ADC ENABLE
	DMA_ADC_CR |= 0x40;      //start the cyclic scan
#endif
}

/*
 * One channel's average, read in the byte order the DMA writes it.
 *
 * Manual 33.4.10: each channel block ends with the channel number, the
 * remainder of the averaging, then the average itself as a HIGH byte followed
 * by a LOW byte. Reading the buffer as a uint16_t therefore swaps every value -
 * measured on the bench as a stopped motor reporting hundreds of amps and a
 * pack reporting 4 V. Swap at the arithmetic level instead of casting the
 * pointer, so the xdata space of the buffer is never in question.
 */
static uint16_t adcAverageOf(uint16_t word_index)
{
	const uint16_t raw = adc_dma_buffer[word_index];

	return (uint16_t)(((raw & 0x00FFu) << 8) | ((raw & 0xFF00u) >> 8));
}

void ADC_DMA_Callback(void)
{
	uint8_t voltage_slot;
	uint8_t current_slot;
	uint16_t volts;
	uint16_t amps;

	volts = adcAverageOf(ADC_CH_AVG_WORD(VOLTAGE_ADC_INDEX));
	amps = adcAverageOf(ADC_CH_AVG_WORD(CURRENT_ADC_INDEX));

	/* 12-bit ADC: anything wider is a mis-ordered read, not a measurement. Keep
	 * the previous value rather than feeding garbage into the voltage cut-off
	 * and the current limit. */
	if (volts <= 4095u) {
		ADC_raw_volts = volts;
	}
	if (amps <= 4095u) {
		ADC_raw_current = amps;
	}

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
