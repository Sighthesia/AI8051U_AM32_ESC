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
	  ================= 照官方 clock_init() 逐行对照重写 =================
	  依据：STCAI8051U_Library/Seekfree_AI8051U_Opensource_Library/libraries/
	        zf_common/zf_common_clock.c 的 clock_init()，也就是
	        Example/Coreboard_Demo/E01_led_demo（LED 闪灯例程）实际在用的那份。

	  ⚠⚠ 之前我写的是 CLKSEL = 0x0c —— 那是错的，而且是最致命的一处。
	    CLKSEL 的位域是 B3-B2 = MCK2SEL[1:0]、B1-B0 = MCKSEL[1:0]：
	      CLKSEL = 0x01 -> MCK2SEL=00, MCKSEL=01 -> 外部晶振 40MHz
	      CLKSEL = 0x0c -> MCK2SEL=11, MCKSEL=00 -> 内部 48MHz IRC
	    手册 8.6.4 那段 IRC48M 范例是「把芯片当 IRC48M 专用板子用」的写法，
	    照搬到一块装了 40MHz 晶振的板上，主时钟就被切到了一个并非本工程
	    配置路径的振荡器上。表现是 CPU 停摆或极低速，示波器上所有引脚恒定 ——
	    和「固件没跑」完全无法区分，白查了很多轮。

	  本板焊有 40MHz 晶振（X1，接 U1.15/U1.16 的 XTALO/XTALI，带 C29/C30），
	  所以必须按官方那份走外部晶振：XOSCCR=0xC0 起振、CLKDIV=0 不分频、
	  CLKSEL=0x01 选外部晶振 = 40MHz。因此 targets.h 的
	  CPU_FREQUENCY_MHZ 回到 40。

	  官方 main() 用 system_delay_ms(200) 且时序正常，反证 40MHz 就是对的
	  ——之前实测 9 秒方波（厂商例程按 40MHz 算的 0.5 秒）说明本板晶振
	  确实在 40MHz 上跑，那个 9 秒另有其因，与主时钟选择无关。
	*/
	__disable_irq();

	/* 官方顺序：先开 XFR 访问，再设等待与总线速度 */
	P_SW2 = 0x80;           // EAXFR=1，允许访问 0x7EFE.. 的扩展 SFR
	CKCON = 0x00;           // 外部数据总线最快
	WTST = 0;               // 取指不等待，CPU 全速

	/* 外部晶振 40MHz */
	XOSCCR = 0xC0;          // 启动外部晶振
	while (!(XOSCCR & 1));  // 等待稳定
	CLKDIV = 0x00;          // 不分频
	CLKSEL = 0x01;          // 选择外部晶振

	/* 官方在 clock_init 里还做了端口/ADCCFG/AUXR 的清零。这里保留端口部分，
	   GPIO_Init() 随后会把全部端口置成 IN_REST，效果等价，放在这里只是为了
	   与官方顺序一致 —— 避免在时钟刚切好、端口还是随机态的那几微秒里
	   有引脚输出毛刺。 */
	P0M0 = 0x00; P0M1 = 0x00;
	P1M0 = 0x00; P1M1 = 0x00;
	P2M0 = 0x00; P2M1 = 0x00;
	P3M0 = 0x00; P3M1 = 0x00;
	P4M0 = 0x00; P4M1 = 0x00;
	P5M0 = 0x00; P5M1 = 0x00;
	P6M0 = 0x00; P6M1 = 0x00;
	P7M0 = 0x00; P7M1 = 0x00;

	ADCCFG = 0x00;
	AUXR = 0x00;
	SCON = 0x00;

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

