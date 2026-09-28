/*
 * peripherals.c
 *
 * AI8051U 外设初始化。蓝本：docs/ref/Icey7122_AM32_AI8051U (AM32 2.18 C251 移植)
 *
 * 2.21 移植变化：网表无 DShot/PWM 输入引脚，PWMB 输入捕获与 EXIT3
 * (DShot 回读) 均不再使能；控制串口固定为 UART1 重映射到 P1.6/P1.7。
 */
#include "peripherals.h"
#include "targets.h"
#include "functions.h"
#include "adc.h"
#include "uart.h"
#if ESC_DEBUG_CONSOLE
#include "debug_uart.h"
#endif

void initCorePeripherals(void) {

	configSystemClock();

	GPIO_Init();
	CMP_Init();

	PWMA_Init();
	TMR0_Init();
	TMR1_Init();
	TMR3_Init();
	TMR4_Init();
#if ESC_DEBUG_CONSOLE
	TMR11_Init();			// 转速调试台（P3.0 RX / P3.1 TX，软件位同步）
#endif
	/* PWMB 输入捕获通道在本目标上不使用（网表无 DShot/PWM 输入引脚） */
	PWMB_IER = 0;
	PWMB_CR1 = 0;
	ADC_Init();

	/* 控制串口：广播协议专用，esc_control.c 负责收发 */
	UART1_Init();
}

void initAfterJump(void) {
	CKCON = 0x00;
	WTST = 0;
	P_SW2 = 0x80;

	IAP_TPS = CPU_FREQUENCY_MHZ;
	RSTFLAG |= 0x08;
}

void configSystemClock(void){
	/*
	  照厂商手册 8.6.4「选择内部 48M 的 IRC（IRC48M）作为系统时钟源」范例写。
	  那段范例是：
	      IRC48MCR = 0x80;  while (!(IRC48MCR & 1));
	      CLKDIV   = 0x02;  // 时钟 2 分频
	      CLKSEL   = 0x0c;  // 选择 IRC48M
	  结果 SYSclk = 48/2 = 24MHz。

	  ⚠⚠ 原实现是错的，而且错得很隐蔽：它**使能**了 IRC48M，却从来没
	    把它**选成系统时钟**，也从没写过 CLKDIV。CLKSEL 的复位值是
	    00xx,0000，即 MCK2SEL=00、MCKSEL=00 —— 查手册 8.1 的时钟选择参考表，
	    00/00 对应的是「内部高速 IRC（HIRC）」，不是 IRC48M。
	    也就是说前面那一串操作在给一个从不被使用的振荡器上电。
	    真正的主时钟一直是 HIRC，再被 CLKDIV（复位值非 0）分频。
	    结果所有按 CPU_FREQUENCY_MHZ 推算出来的东西（TMxPS 预分频、
	    UART 波特率、20kHz 主循环、debug_uart 的 T11 重装值）全部偏掉。

	  这里取 CLKDIV = 0x00（不分频），SYSclk = 48MHz，
	  因此 targets.h 的 CPU_FREQUENCY_MHZ 必须是 48。
	  若日后改用外部晶振（XOSC）或不分频以外的分频比，
	  CPU_FREQUENCY_MHZ 必须同步改，否则上面所有定时器全错。

	  ⚠ 删掉 `CLKSEL |= (1 << 6)`。HSIOCK=1 的含义是「用 PLLCLK 做高速
	    I/O 时钟源」（手册 8.3.2），而本函数从头到尾没配置过 PLL，
	    置了等于把 PWMA / TFPU 挂到一个没被使能的时钟上。
	    HSCLK 保持默认的「主时钟 MCLK」即可。
	*/
	__disable_irq();

	/* 启动内部 48MHz IRC 并等它稳定。手册要求等 bit0 置起。 */
	IRC48MCR = 0x80;
	while (!(IRC48MCR & 1));

	/* 时钟不分频 -> SYSclk = 48MHz */
	CLKDIV = 0x00;
	/* MCK2SEL=11 选 IRC48M；MCKSEL 保持 00（手册 8.6.4 用的是 0x0c，
	   低两位是 MCKSEL=00，高两位 MCK2SEL=11）。 */
	CLKSEL = 0x0c;

	/* DMAIR / HSCLKDIV 保持手册范例的初值设置 */
	DMAIR = 0x3F;
	HSCLKDIV = 0x00;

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
	gpio_mode_set(P4,GPIO_ModePin_4 | GPIO_ModePin_5 | GPIO_ModePin_6,GPIO_Mode_AIN);
	gpio_mode_set(P5,GPIO_ModePin_1 | GPIO_ModePin_0 ,GPIO_Mode_AIN);

	// Comparator output P4.1 enabled for commutation indication (scope/LED):
	// push-pull + fast output for clean edges, keep digital input/ST enabled
	// so the same pin feeds the P4.1 edge interrupt for zero-cross detection.
	gpio_mode_set(P4,GPIO_ModePin_1,GPIO_Mode_Out_PP);
	gpio_mode_set(P4,GPIO_ModePin_1,GPIO_Mode_Out_FAST);
	P4_ST_ENABLE(GPIO_ModePin_1);
	P4_DIGIT_IN_ENABLE(GPIO_ModePin_1);

	CMPCR1 = 0;
	NIE = PIE = 0;
	CMPEN = CMPOE = 1;
	CMPCR2 = 41;			//improtant
	DISFLT = 0;
	INVCMPO = 0;			// non-inverted output for commutation indication
    // CMPCR2 &= ~(DISFLT);

	CMPO_S = 1;				// route comparator output to P4.1
	P4INTE |= 0x02;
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
	PWMA->CR2 	= 0x00;

	PWMA->ARRH    = PWM_AUTORELOAD >> 8;
	PWMA->ARRL    = PWM_AUTORELOAD & 0xFF;

	PWMA->DTR = DEAD_TIME;

	PWMA->CCER1 = 0x00;
	PWMA->CCER2 = 0x00;
	PWMA->CCMR1 = 0x00;
	PWMA->CCMR2 = 0x00;
	PWMA->CCMR3 = 0x00;

	PWMA->CCER1 = 0x55;
	PWMA->CCER2 = 0x05;
	PWMA->CCMR1 = 0x68;
	PWMA->CCMR2 = 0x68;
	PWMA->CCMR3 = 0x68;

	PWMA->BKR = 0x88;
	PWMA->CR1 = 0x81; //| 0x20;
	PWMA->CR2 = 0x01; 
	PWMA->EGR = 0x01;
	PWMA_ENO = 0x3F;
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
	ET0 = 1;
	PT0H = 1; PT0 = 1;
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
	IE2 |= 0x40;			//使能定时器4中断

}

void TMR11_Init(void) {
	debug_uart_init();
}

