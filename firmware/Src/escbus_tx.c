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
 * 硬件包装（宿主机构建不提供）
 *
 * TI 是"上一个字节发完"的标志，必须软件清零（手册 17.3.6）。不清就会
 * 永远停在第一个字节之后。这里在读到 TI=1 的同一个 tick 里清掉，并立刻
 * 写下一个字节——22 us 的字节时间对 50 us 的 tick，正常情况每 tick 一个。
 *
 * 若将来把波特率降到 115200（1 字节 87 us > 50 us），本函数自动退化成
 * 每两个 tick 写一个字节，一帧跨 44 个 tick = 2.2 ms。仍然正确。
 * -------------------------------------------------------------------------- */
#ifndef ESCBUS_HOST_TEST
uint8_t escbus_tx_tick(escbus_tx_t *tx)
{
    uint8_t can_write;
    uint8_t byte;

    if (tx->active == 0u) {
        return 0u;
    }

    if (tx->pos == 0u) {
        can_write = 1u;         /* 起始：不需要等 */
        TI = 0;                 /* 清掉可能残留的标志，避免误判 */
    } else if (TI != 0) {
        can_write = 1u;
        TI = 0;                 /* 确认上一个字节已发完 */
    } else {
        can_write = 0u;
    }

    if (escbus_tx_next(tx, can_write, &byte) == 0u) {
        return 0u;
    }
    SBUF = byte;
    return 1u;
}

/*
 * 外部接收路径（P1.6）专用：字节完成标志来自 UART ISR，而不是本函数
 * 自己去查 TI。ISR 必须清 TI，否则中断会立即重入；所以“能写下一个字节”
 * 这件事只能由 ISR 置位、这里消费。
 *
 * 首字节（pos == 0）不需要等标志。
 */
uint8_t escbus_tx_tick_ready(escbus_tx_t *tx, uint8_t byte_ready)
{
    uint8_t can_write;
    uint8_t out_byte;

    if (tx->active == 0u) {
        return 0u;
    }
    can_write = (tx->pos == 0u) ? 1u : (byte_ready != 0u ? 1u : 0u);
    if (escbus_tx_next(tx, can_write, &out_byte) == 0u) {
        return 0u;
    }
    SBUF = out_byte;
    return 1u;
}
#endif /* !ESCBUS_HOST_TEST */

#endif /* ESC_BUS_ENABLED || ESCBUS_HOST_TEST */
