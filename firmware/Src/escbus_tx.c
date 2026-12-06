/*
 * escbus_tx.c
 *
 * ESC Bus v1 发送端：TEL 帧组装 + 分段发送。
 *
 * 发送模型的要点（详见 escbus_tx.h 的注释）：
 *   - 每次主环 tick 只写 1 个字节到 SBUF
 *   - 推进由主环做
 *   - 一帧 22 字节跨 22 个 tick（1.1 ms），飞控侧不介意这个延迟
 *
 * 时序逻辑与硬件写分开：escbus_tx_next() 是纯函数（可宿主机测试），
 * escbus_tx_tick() 只是"查 TI、清 TI、写 SBUF"五行包装。这样分段发送
 * 的状态迁移能被测试覆盖，而不需要在 gcc 里伪造 SBUF/TI。
 */

#include "escbus_tx.h"

#if ESC_BUS_ENABLED || defined(ESCBUS_HOST_TEST)

/* --------------------------------------------------------------------------
 * 小端写入
 *
 * 手工拼字节而不是 memcpy 结构体：结构体布局随编译器变，线格式不能变。
 * -------------------------------------------------------------------------- */
static uint8_t put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    return 2u;
}

/*
 * TEL 载荷编码（文档 §4.3）：
 *
 *   0  2  status
 *   2  1  state
 *   3  2  erpm
 *   5  2  current
 *   7  2  voltage
 *   9  1  temp
 *  10  1  duty
 *  11 2  consumed
 *  13  1  last_seq
 */
uint8_t escbus_encode_tel(const escbus_tel_t *tel, uint8_t *payload)
{
    uint8_t i = 0u;

    i = (uint8_t)(i + put_u16(payload + i, tel->status));
    payload[i] = tel->state;
    i++;
    i = (uint8_t)(i + put_u16(payload + i, tel->erpm));
    i = (uint8_t)(i + put_u16(payload + i, tel->current));
    i = (uint8_t)(i + put_u16(payload + i, tel->voltage));
    payload[i] = (uint8_t)tel->temp;
    i++;
    payload[i] = tel->duty;
    i++;
    i = (uint8_t)(i + put_u16(payload + i, tel->consumed));
    payload[i] = tel->last_seq;
    i++;

    return (uint8_t)(i == ESCBUS_TEL_PAYLOAD_LEN ? 1u : 0u);
}

void escbus_tx_reset(escbus_tx_t *tx)
{
    uint8_t i;

    for (i = 0; i < ESCBUS_TEL_FRAME_LEN; i++) {
        tx->buf[i] = 0u;
    }
    tx->len = 0u;
    tx->pos = 0u;
    tx->active = 0u;
    tx->seq = 0u;
    tx->done_count_hi = 0u;
    tx->done_count_lo = 0u;
    tx->wait_ticks = 0u;
    tx->stalled = 0u;
}

/*
 * 组装完整帧。帧结构（文档 §3）：
 *
 *   B5 EB | (ver<<6)|TYPE | (src<<4)|dst | seq | LEN | payload | CRC16
 *
 * CRC 覆盖 TYPE..PAYLOAD，不含 SYNC。
 *
 * ctrl_seq 写进载荷的 last_seq（文档 §4.3）：飞控靠它判断本节点落后了
 * 几个超帧，所以它必须是"刚收到的那个 CTRL 的 SEQ"，不是 TEL 自己的序号。
 */
uint8_t escbus_build_tel(escbus_tx_t *tx, const escbus_tel_t *tel,
                         uint8_t src, uint8_t ctrl_seq)
{
    uint8_t node_byte;
    uint8_t i;
    uint16_t crc;

    if (src < ESCBUS_ADDR_FIRST_NODE || src > ESCBUS_ADDR_LAST_NODE) {
        return 0u;
    }

    tx->buf[0] = ESCBUS_SYNC0;
    tx->buf[1] = ESCBUS_SYNC1;
    tx->buf[2] = (uint8_t)((ESCBUS_VERSION << ESCBUS_VERSION_SHIFT) | ESCBUS_TYPE_TEL);
    node_byte = (uint8_t)(((src & 0x0Fu) << 4) | (ESCBUS_ADDR_FC & 0x0Fu));
    tx->buf[3] = node_byte;
    tx->buf[4] = tx->seq;
    tx->buf[5] = ESCBUS_TEL_PAYLOAD_LEN;

    if (escbus_encode_tel(tel, &tx->buf[ESCBUS_HEADER_LEN]) == 0u) {
        return 0u;
    }
    /* encode 写的是 tel->last_seq 占位；真正要发的是 ctrl_seq。 */
    i = (uint8_t)(ESCBUS_HEADER_LEN + ESCBUS_TEL_PAYLOAD_LEN - 1u);
    tx->buf[i] = ctrl_seq;

    tx->len = (uint8_t)ESCBUS_TEL_FRAME_LEN;
    crc = escbus_crc16(&tx->buf[2], (uint8_t)(4u + ESCBUS_TEL_PAYLOAD_LEN));
    tx->buf[ESCBUS_HEADER_LEN + ESCBUS_TEL_PAYLOAD_LEN] = (uint8_t)((crc >> 8) & 0xFFu);
    tx->buf[ESCBUS_HEADER_LEN + ESCBUS_TEL_PAYLOAD_LEN + 1u] = (uint8_t)(crc & 0xFFu);

    tx->pos = 0u;
    tx->active = 1u;
    return tx->len;
}

uint8_t escbus_tx_busy(const escbus_tx_t *tx)
{
    return tx->active;
}

/* --------------------------------------------------------------------------
 * 纯时序推进
 *
 * can_write = 1 表示 UART 此刻能接受下一个字节（TI 已置位或尚未开始）。
 * 返回 1 并写 *out_byte 时，调用方必须把这个字节送进 SBUF。
 *
 * 状态语义：
 *   pos == 0         还没发任何字节，不等待
 *   pos >  0         上一个字节在移位，必须等 can_write
 *   pos == len       全部发完，收尾并清 active
 * -------------------------------------------------------------------------- */
uint8_t escbus_tx_next(escbus_tx_t *tx, uint8_t can_write, uint8_t *out_byte)
{
    if (tx->active == 0u) {
        return 0u;
    }
    if (tx->pos > 0u && can_write == 0u) {
        return 0u;
    }
    if (tx->pos >= tx->len) {
        tx->active = 0u;
        tx->seq++;
        tx->done_count_lo++;
        if (tx->done_count_lo == 0u) {
            tx->done_count_hi++;
        }
        return 0u;
    }
    *out_byte = tx->buf[tx->pos];
    tx->pos++;
    return 1u;
}

/* --------------------------------------------------------------------------
 * 硬件路径：UART1 TX DMA（宿主机构建不提供）
 *
 * 手册 33.6 的字段语义（已核对）：
 *   DMA_UR1T_CFG.B7     UR1TIE    中断使能；0 = 不用中断，主环轮询 STA
 *   DMA_UR1T_CFG.B3:2   UR1TIP    中断优先级
 *   DMA_UR1T_CFG.B1:0   UR1TPTY   总线访问优先级；0 = 最低，别抢换相
 *   DMA_UR1T_CR.B7      ENUR1T    功能使能
 *   DMA_UR1T_CR.B6      TRIG      写 1 启动本次发送（写 0 无效）
 *   DMA_UR1T_STA.B0     UR1TIF    发送完成后硬件置 1，软件清零
 *   DMA_UR1T_STA.B2     TXOVW     传输中又写 SBUF 导致失败
 *   DMA_UR1T_AMT(H)     总字节数 - 1
 *   DMA_UR1T_DONE(H)    已完成字节数
 *   DMA_UR1T_TXA(H/L)   源地址，只有 16 位
 *   DMA_UR1_ITV(H/L)    字节间插入的系统时钟数；0 = 紧跟 UART 节奏
 * -------------------------------------------------------------------------- */
#ifndef ESCBUS_HOST_TEST
#define ESCBUS_UR1T_STA_IF     0x01u
#define ESCBUS_UR1T_CR_START   0xC0u   /* ENUR1T | TRIG */

void escbus_tx_dma_init(escbus_tx_t *tx)
{
    const uint16_t addr = (uint16_t)tx->buf;

    DMA_UR1T_CR = 0x00u;                        /* 先停 */
    DMA_UR1T_STA = 0x00u;                       /* 清 IF / TXOVW（写 0 之外的值才清）*/
    DMA_UR1T_CFG = 0x00u;                       /* 不开中断；总线优先级最低 */
    DMA_UR1_ITVH = 0x00u;
    DMA_UR1_ITVL = 0x00u;                       /* 不加字节间隔 */
    DMA_UR1T_TXAH = (uint8_t)(addr >> 8);
    DMA_UR1T_TXAL = (uint8_t)(addr & 0xFFu);
    DMA_UR1T_AMTH = (uint8_t)((ESCBUS_TEL_FRAME_LEN - 1u) >> 8);
    DMA_UR1T_AMT = (uint8_t)((ESCBUS_TEL_FRAME_LEN - 1u) & 0xFFu);
    DMA_UR1T_DONEH = 0x00u;
    DMA_UR1T_DONE = 0x00u;
}

uint8_t escbus_tx_start(escbus_tx_t *tx)
{
    /*
     * 这里不能判 tx->active：escbus_build_tel() 在装帧时就把 active 置 1
     * （“帧已就绪/忙”），宿主机的分段发送测试也按这个语义断言。
     * 真正的“不覆盖在发的帧”由调用方的 escbus_tx_busy()==0 保证，而
     * build→start 之间没有别的上下文能插入。
     */
    if (tx->len == 0u || tx->len > sizeof(tx->buf)) {
        return 0u;
    }
    DMA_UR1T_STA = ESCBUS_UR1T_STA_IF;          /* 清上一帧的完成标志 */
    DMA_UR1T_AMTH = 0u;
    DMA_UR1T_AMT = (uint8_t)(tx->len - 1u);
    tx->pos = tx->len;                          /* 整帧已交给硬件 */
    tx->wait_ticks = 0u;
    tx->active = 1u;
    DMA_UR1T_CR = ESCBUS_UR1T_CR_START;
    return 1u;
}

uint8_t escbus_tx_service(escbus_tx_t *tx)
{
    if (tx->active == 0u) {
        return 0u;
    }
    if ((DMA_UR1T_STA & ESCBUS_UR1T_STA_IF) != 0u) {
        DMA_UR1T_STA = ESCBUS_UR1T_STA_IF;
        tx->active = 0u;
        tx->wait_ticks = 0u;
        tx->seq++;
        tx->done_count_lo++;
        if (tx->done_count_lo == 0u) {
            tx->done_count_hi++;
        }
        return 1u;
    }
    /* 484 us 的帧等不到 3 ms，说明 DMA 根本没动：UART 被别人写了 SBUF
     * （TXOVW），或者源地址不在 16 位可寻址区。清掉 active，别让它永久
     * 压住后续 poll；计数留给 status/诊断看。 */
    if (tx->wait_ticks < 0xFFu) {
        tx->wait_ticks++;
    }
    if (tx->wait_ticks > ESCBUS_TX_STALL_TICKS) {
        DMA_UR1T_CR = 0x00u;
        DMA_UR1T_STA = ESCBUS_UR1T_STA_IF;
        tx->active = 0u;
        tx->wait_ticks = 0u;
        tx->stalled++;
    }
    return 0u;
}
#endif /* !ESCBUS_HOST_TEST */

#endif /* ESC_BUS_ENABLED || ESCBUS_HOST_TEST */
