/*
 * peripherals.c
 *
 *  Created on: 2024年12月2日
 *      Author: 17263
 */
#include "peripherals.h"
#include "direct_app.h"
#include "kiss_telemetry.h"
#include "targets.h"
#include "functions.h"
#include "adc.h"
#include "ushot.h"
#include "servo.h"

void initCorePeripherals(void) {

	configSystemClock();

	GPIO_Init();
#ifdef AI8051U_DIRECT_APP
	directAppReassertSafePins();
#endif
	CMP_Init();
	UART1_Init();

	PWMA_Init();
	TMR0_Init();
	TMR1_Init();
	TMR3_Init();
	TMR4_Init();
	TMR11_Init();
	UN_PWMB_Init();
	/* Direct App: UN_UART_Init()/ADC_Init() start RX/ADC DMA.  The Keil map
	 * has not confirmed that the XDATA DMA target addresses fit the 16-bit
	 * DMA address field, so these DMA paths stay disabled for Direct App.
	 * Other (reference) targets keep the original behaviour. */
#ifndef AI8051U_DIRECT_APP
	UN_UART_Init();
	ADC_Init();
#endif
	EXIT3_Init();

#ifndef AI8051U_DIRECT_APP
#ifdef USE_SERIAL_TELEMETRY
	telem_UART_Init();
#endif
#endif
}

/*
 * Reset entry initialisation.
 *
 * This build is a Direct App: it is entered by the chip reset vector, there is
 * no bootloader that jumped here, so nothing has to be restored and no
 * RSTFLAG bit has to be written (the bootloader used RSTFLAG to tell itself
 * apart from an application entry).
 */
void initAfterReset(void) {
	CKCON = 0x00;
	WTST = 0;
	P_SW2 = 0x80;

	/* IAP and EEPROM timing.  Valid for CPU_FREQUENCY_MHZ, which must match the
	 * real system clock (see README blocker B2). */
	IAP_TPS = CPU_FREQUENCY_MHZ;
}

/*
 * System clock: internal high precision IRC (HIRC) at exactly 40 MHz.
 *
 * The previous implementation started the PLL and selected it as the
 * high-speed peripheral clock, but never programmed IRTRIM/IRCBAND/CLKDIV, so
 * the CPU frequency was whatever STC-ISP had downloaded.  CPU_FREQUENCY_MHZ is
 * used for PWM, UART1, TMR3 and IAP_TPS, therefore the clock has to be
 * deterministic (README blocker B2).
 *
 * Every AI8051U carries factory trim values for its IRC:
 *   CHIPID18 = IRTRIM for 40 MHz, CHIPID24 = VRTRIM for the 44 MHz band.
 * 40 MHz lies in the 44 MHz band, so IRCBAND.SEL is set to 11.  The register
 * sequence is the one from the STC8051U manual section 9.4.1: temporarily
 * divide SYSCLK by 4, load IRTRIM/VRTRIM, switch the band, then restore /1.
 *
 * The PLL and the USB 48 MHz IRC are switched off.  HSCLK therefore comes from
 * MCLK (CLKSEL.HSIOCK=0), and DMAIR=0x3E makes the TFPU use SYSCLK.  DMAIR=0x3F
 * would select HSCLK, which used to be the PLL.
 */
void configSystemClock(void){
	__disable_irq();

	P_SW2 |= 0x80;		/* EAXFR: allow access to CLKSEL/CLKDIV/... */

	/* Run from HIRC before its band is changed and keep HSCLK on MCLK:
	 * MCKSEL=00 (HIRC), MCK2SEL=00, HSIOCK=0, CKMS=0. */
	CLKSEL = 0x00;

	/* HIRC-only clock tree: no PLL, no USB 48 MHz IRC. */
	USBCLK = 0x00;		/* ENCKM=0: PLL disabled */
	IRC48MCR = 0x00;	/* ENIRC48M=0: 48 MHz IRC disabled */

	HIRCCR = 0x80;		/* ENHIRC=1 */
	while (!(HIRCCR & 0x01));	/* wait for HIRCST */

	/* Factory calibration for 40 MHz.  CLKDIV=/4 keeps the core safe while
	 * the band changes. */
	CLKDIV = 0x04;
	IRTRIM = CHIPID18;			/* 40 MHz IRC trim, 44 MHz band */
	VRTRIM = CHIPID24;			/* VRTRIM of the 44 MHz band */
	IRCBAND = (IRCBAND & 0x3C) | 0x03;	/* USBCKS=00, SEL=11: 44 MHz band */
	CLKDIV = 0x00;				/* SYSCLK = MCLK/1 */

	HSCLKDIV = 0x00;	/* high-speed peripherals run at SYSCLK */
	TFPU_CLKDIV = 0x00;	/* TFPU runs at SYSCLK (see DMAIR) */
	DMAIR = 0x3E;		/* TFPU clock source = system clock */

	/* Optional B2 test output on P4.7 (unconnected on this board).  MCLKOCR=0
	 * disables the output; production builds must keep it off. */
	MCLKOCR = DIRECT_APP_MCLK_OUTPUT_DIV & 0x7F;

	__enable_irq();
}

void GPIO_Init(void) {
	/* GPIO Ports Clock Enable */
	gpio_mode_set(P0,GPIO_ModePin_All,GPIO_Mode_IN_REST);
	gpio_mode_set(P1,GPIO_ModePin_All,GPIO_Mode_IN_REST);
	gpio_mode_set(P2,GPIO_ModePin_All,GPIO_Mode_IN_REST);
	gpio_mode_set(P3,GPIO_ModePin_All,GPIO_Mode_IN_REST);
	gpio_mode_set(P4,GPIO_ModePin_All,GPIO_Mode_IN_REST);

	gpio_mode_set(P0,GPIO_ModePin_All,GPIO_Mode_Out_REST);
	gpio_mode_set(P1,GPIO_ModePin_All,GPIO_Mode_Out_REST);
	gpio_mode_set(P2,GPIO_ModePin_All,GPIO_Mode_Out_REST);
	gpio_mode_set(P3,GPIO_ModePin_All,GPIO_Mode_Out_REST);
	gpio_mode_set(P4,GPIO_ModePin_All,GPIO_Mode_Out_REST);

}


void CMP_Init(void)
{
	/*
	 * Comparator initialisation as used by the reference port.
	 *
	 * NOTE (B1, open): CMPEXCFG (below) selects CMP- = P4.4.  Manual section
	 * 19.0 says the 48 pin packages have no P4.4 pin (USB UCAP takes it) and
	 * that CMP- can then only be the internal 1.19V reference, but the pin
	 * table for this very package lists P4.4, P4.5 and CMP- on one and the
	 * same pin (pin 30), and the shipping SeekFree AI8051U34K ESC uses that
	 * pin as CMP- (see firmware/DirectApp/README.md section 6, B1).
	 *
	 * This board wires its virtual neutral network to pin 30 and the
	 * comparator output to P4.1 (LED1), so the question is exactly whether
	 * CMP- is bonded there.  It is decided on the bench by the
	 * DIRECT_APP_B1_PROBE build (see Inc/direct_app.h), not by this comment.
	 * Until that verdict, the Direct App keeps the comparator and its
	 * interrupt disabled (see directAppSafeOutputs()).  The code is kept so
	 * that the block is visible when B1 gets resolved.
	 */
	gpio_mode_set(P4,GPIO_ModePin_1,GPIO_Mode_Out_PP);
	gpio_mode_set(P4,GPIO_ModePin_1,GPIO_Mode_Out_FAST);
	gpio_mode_set(P4,GPIO_ModePin_4 | GPIO_ModePin_5 | GPIO_ModePin_6,GPIO_Mode_AIN);
	gpio_mode_set(P5,GPIO_ModePin_1 | GPIO_ModePin_0 ,GPIO_Mode_AIN);

	CMPCR1 = 0;
	NIE = PIE = 0;
#ifdef AI8051U_DIRECT_APP
	/* Direct App / blocker B1: keep the comparator disabled from the first
	 * instruction of initialisation.  directAppSafeOutputs() runs only after
	 * initCorePeripherals(), so CMP_Init must not arm CMPEN/CMPOE or the P4.2
	 * comparator interrupt here. */
	CMPEN = 0;
	CMPOE = 0;
#else
	CMPEN = CMPOE = 1;
#endif
	CMPCR2 = 41;			//improtant
	DISFLT = 0;
    // CMPCR2 &= ~(DISFLT);

	CMPO_S = 1;
#ifdef AI8051U_DIRECT_APP
	P4INTE &= ~0x02;
#else
	P4INTE |= 0x02;
#endif
	P4IM1 =  0x00;
	P4IM0 =  0x00;

	CMPEXCFG = 0x00;

	PINIPH = 0x10;
	PINIPL = 0x10;
}

void IWDG_Init(void) {
	WDT_CONTR &= ~0x07;
	WDT_CONTR |= 0x04;
	IDL_WDT = 1;
	EN_WDT = 1;
	CLR_WDT = 1;
}

void PWMA_Init(void)
{
	register PWM_TypeDef *PWMA = PWMA_ADDRESS;
	gpio_mode_set(P0,GPIO_ModePin_0 | GPIO_ModePin_2 | GPIO_ModePin_4 ,GPIO_Mode_Out_PP);
	gpio_mode_set(P0,GPIO_ModePin_1  | GPIO_ModePin_3 | GPIO_ModePin_5 ,GPIO_Mode_Out_PP);
	gpio_mode_set(P0,GPIO_ModePin_0 | GPIO_ModePin_2 | GPIO_ModePin_4 ,GPIO_Mode_Out_FAST);
	gpio_mode_set(P0,GPIO_ModePin_1  | GPIO_ModePin_3 | GPIO_ModePin_5 ,GPIO_Mode_Out_FAST);

	PWMA_PS = 0x55;
	PWMA_ENO = 0x00;
	PWMA_IOAUX = 0x00;
	PWMA->OISR = 0x00;
	PWMA->CR2	= 0x00;

	PWMA->ARRH    = PWM_AUTORELOAD >> 8;
	PWMA->ARRL    = PWM_AUTORELOAD & 0xFF;

	PWMA->DTR = DEAD_TIME;

	PWMA->CCER1 = 0x00;
	PWMA->CCER2 = 0x00;
	PWMA->CCMR1 = 0x00;
	PWMA->CCMR2 = 0x00;
	PWMA->CCMR3 = 0x00;

#ifdef AI8051U_DIRECT_APP
	/* Direct App: keep every output enable bit clear for the whole init.
	 * Channel configuration below is retained as register setup only; it does
	 * not turn a channel on because CCER stays 0, ENO stays 0, BKR/MOE stays 0
	 * and CR1 stays stopped. */
	PWMA->CCER1 = 0x00;
	PWMA->CCER2 = 0x00;
#else
	PWMA->CCER1 = 0x55;
	PWMA->CCER2 = 0x05;
#endif
	PWMA->CCMR1 = 0x68;
	PWMA->CCMR2 = 0x68;
	PWMA->CCMR3 = 0x68;

	/* Keep outputs disabled by default.  The Direct App may only enable them
	 * after directAppMotorEnablePermitted() is true; the channel configuration
	 * above is retained for that later, explicitly armed case. */
	PWMA->CR2 = 0x01;
	PWMA->EGR = 0x01;
#ifdef AI8051U_DIRECT_APP
	PWMA->BKR = 0x00;
	PWMA->CR1 = 0x00;
	PWMA_ENO = 0x00;
	PWMA->CCER1 = 0x00;
	PWMA->CCER2 = 0x00;
#else
	/* Preserve the original reference-target startup behavior. */
	PWMA->BKR = 0x88;
	PWMA->CR1 = 0x81;
	PWMA_ENO = 0x3F;
#endif
}

void generatePwmTimerEvent(void)
{
	register PWM_TypeDef *PWMA = PWMA_ADDRESS;
	PWMA->EGR = 0x01;
}


void SET_PRESCALER_PWM(uint16_t presc)
{
	register PWM_TypeDef *PWMA = PWMA_ADDRESS;
	PWMA->PSCRH = presc >> 8;
	PWMA->PSCRL = presc;
}

void SET_AUTO_RELOAD_PWM(uint16_t relval)
{
	register PWM_TypeDef *PWMA = PWMA_ADDRESS;
	PWMA->ARRH = relval >> 8;
	PWMA->ARRL = relval;
}

void SET_DUTY_CYCLE_ALL(uint16_t newdc)
{
	register PWM_TypeDef *PWMA = PWMA_ADDRESS;
	PWMA->CCR1H = PWMA->CCR2H = PWMA->CCR3H = newdc >> 8;
	PWMA->CCR1L = PWMA->CCR2L = PWMA->CCR3L = newdc;
}

void setPWMCompare1(uint16_t compareone)
{
	register PWM_TypeDef *PWMA = PWMA_ADDRESS;
	PWMA->CCR1H = compareone >> 8;
	PWMA->CCR1L = compareone;
}

void setPWMCompare2(uint16_t comparetwo)
{
	register PWM_TypeDef *PWMA = PWMA_ADDRESS;
	PWMA->CCR2H = comparetwo >> 8;
	PWMA->CCR2L = comparetwo;
}

void setPWMCompare3(uint16_t comparethree)
{
	register PWM_TypeDef *PWMA = PWMA_ADDRESS;
	PWMA->CCR3H = comparethree >> 8;
	PWMA->CCR3L = comparethree;
}

void TMR0_Init(void)
{
	TM0PS = CPU_FREQUENCY_MHZ / 2 - 1;
	AUXR |= 0x80;
	TMOD &= 0xF0;
	TMOD |= 0x01;
	TMR0_SET(0);
	TF0 = 0;
	TR0 = 1;
#ifdef AI8051U_DIRECT_APP
	ET0 = 0;
#else
	ET0 = 1;
	PT0H = 1; PT0 = 1;
#endif
}

void TMR1_Init(void) {
	//非自动重装载模式
	TM1PS = CPU_FREQUENCY_MHZ / 2 - 1;			//设置定时器时钟预分频 ( 注意:并非所有系列都有此寄存器,详情请查看数据手册 )
	AUXR |= 0x40;			//定时器时钟1T模式
	TMOD &= 0x0F;			//设置定时器模式
	TMOD |= 0x10;			//设置定时器模式
	TMR1_SET(0);
	TF1 = 0;				//清除TF1标志
	TR1 = 1;				//定时器1开始计时
}

void TMR3_Init(void) {
	//自动重装载模式
	TM3PS = CPU_FREQUENCY_MHZ - 1;			//设置定时器时钟预分频 ( 注意:并非所有系列都有此寄存器,详情请查看数据手册 )
	T4T3M |= 0x02;			//定时器时钟1T模式
	TMR3_SET(0);
	T4T3M |= 0x08;			//定时器3开始计时
}

void TMR4_Init(void) {
	//默认最低优先级
	//自动重装载寄存器
	TM4PS = CPU_FREQUENCY_MHZ - 1;			//设置定时器时钟预分频 ( 注意:并非所有系列都有此寄存器,详情请查看数据手册 )
	T4T3M |= 0x20;			//定时器时钟1T模式
	TMR4_RELOAD(1000000 / LOOP_FREQUENCY_HZ);
	T4T3M |= 0x80;			//定时器4开始计时
#ifdef AI8051U_DIRECT_APP
	IE2 &= ~0x40;			//Direct App keeps the 20 kHz loop disabled by default
#else
	IE2 |= 0x40;
#endif

}

void TMR11_Init(void) {
	//非自动重装载模式
	T11CR &= 0xf3;			//选择时钟源 (系统时钟SYSclk)
	T11PS = 0xFF;				//设置定时器时钟预分频 ( 注意:并非所有系列都有此寄存器,详情请查看数据手册 )
	T11CR &= 0xEF;			//定时器时钟12T模式
	TMR11_SET(0);
	T11CR |= 0x80;			//定时器11开始计时
	T11CR &= 0xfd;			//禁止定时器中断
}

void EXIT3_Init(void) {
	/*
	 * INT3 is only used as a software triggered interrupt: the UART / input
	 * handlers set INT3IF and the INT3 vector runs setInput().  INT3 itself is
	 * falling edge only (manual 13.5.6), so a static pin cannot cause spurious
	 * interrupts.
	 *
	 * The reference port drove P3.7 as a push pull output high here.  On this
	 * board P3.7 (U1 pin 14) is an unused net; U1 pins 17 and 49 are GND, so
	 * the pin must stay high impedance.  Keep it as a high impedance input.
	 */
	gpio_mode_set(P3,GPIO_ModePin_7,GPIO_Mode_IN_FLOATING);
#ifdef AI8051U_DIRECT_APP
	/* Direct App has no external throttle/input path and must not start the
	 * external interrupt from this pin.  INT3IF is still set in software by
	 * the input handlers only when an input path is actually armed. */
	EX3 = 0;
#else
	EX3 = 1;
#endif
	INT3IF = 0;
}
