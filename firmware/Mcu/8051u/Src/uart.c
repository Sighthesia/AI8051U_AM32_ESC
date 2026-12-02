#include "stdio.h"
#include "uart.h"
#if ESC_BUS_EXTERNAL_RX
/*
 * 零中断硬件 DMA 串口收发（DMA_UR1R + DMA_UR1T）：
 *   - 之前 500 kbaud 下 UART1 逐字节中断每 22 us 抢占一次 CPU（高于 20 kHz
 *     TMR4），即使优先级低于 TMR0/CMP 也会持续挤占起转与闭环时间窗。
 *   - 改为完全关闭串口中断（ES = 0，UR1RIE = 0，UR1TIE = 0）：
 *     1) RX：DMA_UR1R 硬件自动把 P1.6 收到的字节搬进 256 字节 XDATA 缓冲，
 *        前台通过轮询 DMA_UR1R_DONE 读取新增字节；达到块末（UR1RIF=1）时
 *        消费完剩余字节后原地重装。
 *     2) TX：DMA_UR1T 硬件自动将 22 字节 TEL 从 XDATA 发往 P1.7（开漏），
 *        前台在 DMA_UR1T_STA.UR1TIF 置位后立即将 P1.7 放回高阻输入。
 *   - 整个 500 kbaud 收发过程 CPU 零中断抢占，彻底消除对换相与 BEMF 采样的干扰。
 */
#define ESCBUS_DMA_RX_SIZE   256u
#define ESCBUS_TX_BUF_SIZE   32u
/* P1.7 = CN3.1，经 BAT54 与飞控共用：只能开漏拉低，不能推挽驱动。 */
#define ESCBUS_TX_PIN_MASK   0x80u

static uint8_t xdata escbusDmaRxBuf[ESCBUS_DMA_RX_SIZE];
static uint16_t escbusDmaRxReadPos;
static uint8_t xdata escbusTxBuf[ESCBUS_TX_BUF_SIZE];
static uint8_t escbusTxActive;

static void escbusDmaRxArm(void)
{
    uint16_t addr;
    addr = (uint16_t)escbusDmaRxBuf;
    DMA_UR1R_CR = 0x00u;
    DMA_UR1R_CFG = 0x00u;       /* UR1RIE = 0: zero interrupts, lowest bus prio */
    DMA_UR1R_STA = 0x00u;
    DMA_UR1R_AMTH = (uint8_t)((ESCBUS_DMA_RX_SIZE - 1u) >> 8);
    DMA_UR1R_AMT = (uint8_t)((ESCBUS_DMA_RX_SIZE - 1u) & 0xFFu);
    DMA_UR1R_DONEH = 0x00u;
    DMA_UR1R_DONE = 0x00u;
    DMA_UR1R_RXAH = (uint8_t)(addr >> 8);
    DMA_UR1R_RXAL = (uint8_t)(addr & 0xFFu);
    escbusDmaRxReadPos = 0u;
    DMA_UR1R_CR = 0xA1u;        /* ENUR1R | TRIG | CLRFIFO */
}

static uint16_t escbusDmaRxDoneCount(void)
{
    uint8_t hi1;
    uint8_t lo;
    uint8_t hi2;
    hi1 = DMA_UR1R_DONEH;
    lo = DMA_UR1R_DONE;
    hi2 = DMA_UR1R_DONEH;
    if (hi1 != hi2) {
        lo = DMA_UR1R_DONE;
        hi1 = hi2;
    }
    return (uint16_t)(((uint16_t)hi1 << 8) | lo);
}

void escbusUartRxStart(void)
{
    ES = 0;
    RI = 0;
    TI = 0;
    escbusTxActive = 0u;
    DMA_UR1T_CR = 0x00u;
    DMA_UR1T_CFG = 0x00u;       /* UR1TIE = 0: zero interrupts */
    DMA_UR1T_STA = 0x00u;
    DMA_UR1_ITVH = 0x00u;
    DMA_UR1_ITVL = 0x00u;
    escbusDmaRxArm();
}

uint8_t escbusUartRxOverflow(void)
{
    if ((DMA_UR1R_STA & 0x02u) != 0u) {
        escbusDmaRxArm();
        return 1u;
    }
    return 0u;
}

uint8_t escbusUartRxRead(uint8_t *byte)
{
    uint16_t done;
    uint8_t sta;

    sta = DMA_UR1R_STA;
    if ((sta & 0x01u) != 0u) {
        done = ESCBUS_DMA_RX_SIZE;
    } else {
        done = escbusDmaRxDoneCount();
        if (done > ESCBUS_DMA_RX_SIZE) {
            done = ESCBUS_DMA_RX_SIZE;
        }
    }

    if (escbusDmaRxReadPos < done) {
        *byte = escbusDmaRxBuf[escbusDmaRxReadPos];
        escbusDmaRxReadPos++;
        if (escbusDmaRxReadPos >= ESCBUS_DMA_RX_SIZE) {
            escbusDmaRxArm();
        }
        return 1u;
    }

    if ((sta & 0x01u) != 0u) {
        escbusDmaRxArm();
    }
    return 0u;
}

void escbusUartTxPoll(void)
{
    if (escbusTxActive == 0u) {
        return;
    }
    if ((DMA_UR1T_STA & 0x01u) != 0u) {
        DMA_UR1T_STA = 0x00u;
        DMA_UR1T_CR = 0x00u;
        escbusTxActive = 0u;
        /* 最后一字节已送完：释放 P1.7 回高阻输入。 */
        P1M1 |= ESCBUS_TX_PIN_MASK;
        P1M0 &= (uint8_t)~ESCBUS_TX_PIN_MASK;
        P1 |= ESCBUS_TX_PIN_MASK;
    }
}

uint8_t escbusUartTxStart(const uint8_t *buf, uint8_t len)
{
    uint8_t index;
    uint16_t addr;

    escbusUartTxPoll();
    if (escbusTxActive != 0u || buf == 0 || len == 0u
        || len > ESCBUS_TX_BUF_SIZE) {
        return 0u;
    }

    for (index = 0u; index < len; index++) {
        escbusTxBuf[index] = buf[index];
    }

    addr = (uint16_t)escbusTxBuf;
    /* 开漏：M1=1、M0=1 时仅下拉、不推挽。 */
    P1 |= ESCBUS_TX_PIN_MASK;
    P1M1 |= ESCBUS_TX_PIN_MASK;
    P1M0 |= ESCBUS_TX_PIN_MASK;

    DMA_UR1T_CR = 0x00u;
    DMA_UR1T_CFG = 0x00u;       /* UR1TIE = 0: zero interrupts */
    DMA_UR1T_STA = 0x00u;
    DMA_UR1T_AMTH = 0x00u;
    DMA_UR1T_AMT = (uint8_t)(len - 1u);
    DMA_UR1T_DONEH = 0x00u;
    DMA_UR1T_DONE = 0x00u;
    DMA_UR1T_TXAH = (uint8_t)(addr >> 8);
    DMA_UR1T_TXAL = (uint8_t)(addr & 0xFFu);
    escbusTxActive = 1u;
    DMA_UR1T_CR = 0xC0u;        /* ENUR1T | TRIG */
    return 1u;
}

uint8_t escbusUartTxBusy(void)
{
    escbusUartTxPoll();
    return escbusTxActive;
}

#if ESC_BUS_RX_DIAG
volatile uint8_t escbusDiagBytes;
#endif

/* Vector 4 stub kept for bootapp_vectors.a51 linkage; ES stays 0 in DMA mode. */
void escbusUartISR(void) INTERRUPT(UART1_VECTOR)
{
    if (RI) {
        (void)SBUF;
        RI = 0;
#if ESC_BUS_RX_DIAG
        escbusDiagBytes = 1u;
#endif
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
