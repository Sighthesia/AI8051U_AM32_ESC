#include "stdio.h"
#include "uart.h"
#if ESC_BUS_EXTERNAL_RX
#include "escbus_ring.h"
static escbus_ring_t xdata escbusUartRing;

void escbusUartRxStart(void)
{
    ES = 0;
    escbus_ring_reset(&escbusUartRing);
    RI = TI = 0;
    /* UART may preempt the 20 kHz timer, keeping byte service below 22 us. */
    PS = 1;
    PSH = 0;
    ES = 1;
}

uint8_t escbusUartRxOverflow(void)
{
    uint8_t overflow;
    ES = 0;
    overflow = escbusUartRing.overflow;
    if (overflow) {
        escbus_ring_reset(&escbusUartRing);
    }
    ES = 1;
    return overflow;
}

uint8_t escbusUartRxRead(uint8_t *byte)
{
    return escbus_ring_pop(&escbusUartRing, byte);
}

#if ESC_BUS_RX_DIAG
/* Bench diagnostic: proves the ISR itself runs.  One byte is enough; the main
 * loop turns this into a lamp rate.  ESC_BUS_RX_DIAG is never set in a release
 * build. */
volatile uint8_t escbusDiagBytes;
#endif

void escbusUartISR(void) INTERRUPT(UART1_VECTOR)
{
    uint8_t byte;
    if (RI) {
        byte = SBUF;
        RI = 0;
#if ESC_BUS_RX_DIAG
        escbusDiagBytes = 1u;
#endif
        escbus_ring_push(&escbusUartRing, byte);
    }
    if (TI) {
        TI = 0;
    }
}
#endif


void UART1_Init(void)
{
	SCON = 0xD0;		//9位数据,可变波特率
	AUXR |= 0x01;		//串口1选择定时器2为波特率发生器
	AUXR |= 0x04;		//定时器时钟1T模式
	T2L = BAUD_RATE_RELOAD;			//设置定时初始值
	T2H = BAUD_RATE_RELOAD >> 8;			//设置定时初始值
	AUXR |= 0x10;		//定时器2开始计时
	USARTCR2 = 0x06;	//启动校验位，奇校验
#if ESC_BUS_EXTERNAL_RX
    /* S1_S=10 selects P1.6 RX / P1.7 TX on the CN3 control bus.  The two
     * receive routes share the mapping and differ only in frame format:
     *   P1.6  ordinary UART receive, 8-O-1 (USARTCR2 stays 0x06, no HDSEL)
     *   P1.7  HDSEL receive on TXD (USARTCR2 = 0x0E); the manual does not name
     *         HDSEL's receive pin, so that route stays an unproven experiment
     * Neither route drives P1.7: the netlist ties it to CN3.1 through a BAT54
     * diode shared with the flight controller, so driving it fights the other
     * MCU.  Both pins are released as high-impedance inputs. */
    ES = 0;
    P_SW1 = (P_SW1 & 0x3Fu) | 0x80u;
    P1M0 &= ~0xC0u;
    P1M1 |= 0xC0u;
    P1 |= 0xC0u;
#if ESC_BUS_P17_RX_EXPERIMENT
    USARTCR2 = 0x0Eu;
#endif
#endif
}

#pragma FUNCTIONS (static)
char putchar(char c)
{
#if !ESC_BUS_EXTERNAL_RX
	SBUF = c;
	while (!TI);
	TI = 0;
#endif
	return c;
}
