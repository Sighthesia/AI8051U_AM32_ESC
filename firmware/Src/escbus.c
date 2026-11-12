/*
 * escbus.c
 *
 * ESC Bus v1 接收端。协议定义见 docs/ESC_BUS_PROTOCOL.md。
 *
 * 设计要点（每条都对应文档里的一节，改代码前先看那一节）：
 *
 * 1. 重同步是「丢 1 字节再扫」，不是「丢整帧」（文档 §7.1）。噪声可以
 *    伪造一个 SYNC，按 LEN 跳会跳过真正的帧头。所以 SYNC 不匹配时
 *    只退 1 字节，把这一字节当作新帧的候选 SYNC0。
 *
 * 2. LEN > 32 直接判错，不按 LEN 跳（同上）。否则一个假 LEN=255 会让
 *    状态机等 255 字节，链路被噪声卡死。
 *
 * 3. src == 本机地址 的帧静默丢弃，不计入错误（文档 §2.3）。R30 把 A 与
 *    B 桥起来，每个节点都会收到自己发的帧，这是硬件决定的，不是故障。
 *
 * 4. 每次调用最多消费 8 字节（ESCBUS_POLL_BUDGET）。主环 50 us 一次，
 *    一帧 CTRL 16 字节 = 352 us，2 个主环周期就能收完，不会积压。
 *
 * 5. 不用 memcpy/memset。C251 的库函数行为与 gcc 不同，而且这里的数据量
 *    太小，逐字节循环更可预测。
 */

#include "escbus.h"

/*
 * 编译开关。
 *
 * ESC_BUS_ENABLED = 0 时整个协议层不进入固件（code/edata 一个字节都不占）。
 * 宿主机测试用 ESCBUS_HOST_TEST 强制打开，所以测试永远测得到这份代码。
 *
 * 为什么不无条件编译：协议层约 1.3 kB code + 0.2 kB edata，在 40K 的
 * 芯片上是 3%，而 ESC_BUS_ENABLED 默认关（帧格式待确认）。默认关就该
 * 真的不占空间，否则"关闭"只是语义上的。
 */
#if ESC_BUS_ENABLED || defined(ESCBUS_HOST_TEST)

/* --------------------------------------------------------------------------
 * CRC-16/CCITT-FALSE
 *
 * 逐位实现而不是查表：512 字节的表在 C251 上要占 code 空间，而这里每次
 * 只算 4~38 字节，逐位足够快（38 字节 x 8 位 x 约 6 条指令 ≈ 1.8k 指令
 * ≈ 45 us @40 MHz）。这个函数只在收完一帧后调用一次，不在热路径上。
 *
 * 与飞控侧的 libraries/AP_Math/crc.cpp 的 crc16_ccitt(buf, len, 0xFFFF)
 * 逐位等价；两侧都用文档 §10.1 的两个向量断言。
 *
 * 带初值的版本是给 escbus_finish() 分段续算用的：帧头与载荷在两个不同的
 * 缓冲里，不想为了算 CRC 把它们拼成一份。
 * -------------------------------------------------------------------------- */
static uint16_t escbus_crc_update(uint16_t crc, const uint8_t *buf, uint8_t len)
{
    uint8_t i;
    uint8_t bitnum;

    for (i = 0; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)buf[i] << 8);
        for (bitnum = 0; bitnum < 8u; bitnum++) {
            if (crc & 0x8000u) {
                crc = (uint16_t)((uint16_t)(crc << 1) ^ 0x1021u);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

uint16_t escbus_crc16(const uint8_t *buf, uint8_t len)
{
    return escbus_crc_update(0xFFFFu, buf, len);
}

/* --------------------------------------------------------------------------
 * 生命周期
 * -------------------------------------------------------------------------- */
void escbus_rx_reset(escbus_rx_t *rx)
{
    rx->state = 0u;
    rx->header_len = 0u;
    rx->payload_len = 0u;
    rx->crc_hi = 0u;
    rx->crc_lo = 0u;
    rx->frames_ok = 0u;
    rx->frames_bad_crc = 0u;
    rx->frames_bad_length = 0u;
    rx->frames_self = 0u;
    rx->bytes_dropped = 0u;
}

/* --------------------------------------------------------------------------
 * 状态机
 *
 * state 0：找 SYNC0。不是 0xB5 就丢，计数，留在 state 0。
 * state 1：找 SYNC1。是 0xEB 进 state 2；否则把这一字节当新的 SYNC0 候选
 *          （这就是「丢 1 字节再扫」），即留在 state 1 并重新比较。
 * state 2：收 type/node/seq/len 四个字节。
 * state 3：收载荷 len 个字节。
 * state 4：收 CRC 高、低字节，然后校验。
 * -------------------------------------------------------------------------- */

/*
 * 收完一帧后的统一处理：校验、地址过滤、类型检查。
 *
 * 检查顺序不可换（文档 §3.3 与 §7.1）：CRC 先于版本与地址，否则一条被
 * 噪声弄坏的帧会因为“地址看起来不对”而计入错误的统计。
 */
static escbus_status_t escbus_finish(escbus_rx_t *rx, escbus_frame_t *frame,
                                     uint8_t self_addr)
{
    uint16_t want;
    uint16_t got;
    uint8_t type;
    uint8_t node;
    uint8_t src;
    uint8_t dst;
    uint8_t len;

    type = rx->header[0];
    node = rx->header[1];
    len = rx->header[3];

    want = escbus_crc_update(0xFFFFu, rx->header, 4u);
    want = escbus_crc_update(want, rx->payload, len);
    got = (uint16_t)(((uint16_t)rx->crc_hi << 8) | (uint16_t)rx->crc_lo);

    if (want != got) {
        rx->frames_bad_crc++;
        return ESCBUS_ERR_CRC;
    }

    src = (uint8_t)((node >> 4) & 0x0Fu);
    dst = (uint8_t)(node & 0x0Fu);

    /* 版本位：TYPE 的高 2 位。不匹配说明对端是别的协议版本。 */
    if (((type >> ESCBUS_VERSION_SHIFT) & 0x03u) != ESCBUS_VERSION) {
        return ESCBUS_ERR_VERSION;
    }

    /* R30 回环：自己发的帧。静默丢弃，不计入任何错误统计。 */
    if (src == self_addr) {
        rx->frames_self++;
        return ESCBUS_ERR_SELF;
    }

    /* 地址过滤：广播或本机。其它一律丢弃，且不得驱动 TX。 */
    if (dst != ESCBUS_ADDR_BROADCAST && dst != self_addr) {
        return ESCBUS_ERR_ADDRESS;
    }

    frame->type = (uint8_t)(type & 0x3Fu);
    frame->src = src;
    frame->dst = dst;
    frame->seq = rx->header[2];
    frame->len = len;
    frame->payload = rx->payload;

    rx->frames_ok++;
    return ESCBUS_OK;
}

escbus_status_t escbus_feed(escbus_rx_t *rx, uint8_t byte,
                            escbus_frame_t *frame, uint8_t self_addr)
{
    switch (rx->state) {
    case 0u:
        if (byte == ESCBUS_SYNC0) {
            rx->state = 1u;
            return ESCBUS_IN_PROGRESS;
        }
        rx->bytes_dropped++;
        return ESCBUS_ERR_SYNC;

    case 1u:
        if (byte == ESCBUS_SYNC1) {
            rx->header_len = 0u;
            rx->state = 2u;
            return ESCBUS_IN_PROGRESS;
        }
        if (byte == ESCBUS_SYNC0) {
            /* 连着两个 0xB5：第二个才是候选 SYNC0，留在 state 1 */
            rx->bytes_dropped++;
            return ESCBUS_ERR_SYNC;
        }
        rx->bytes_dropped++;
        rx->state = 0u;
        return ESCBUS_ERR_SYNC;

    case 2u:
        rx->header[rx->header_len] = byte;
        rx->header_len++;
        if (rx->header_len < 4u) {
            return ESCBUS_IN_PROGRESS;
        }
        /* 头收齐：先判 LEN，再决定要不要收载荷 */
        if (rx->header[3] > ESCBUS_MAX_PAYLOAD) {
            rx->frames_bad_length++;
            rx->state = 0u;           /* 不按 LEN 跳，直接重新找 SYNC */
            return ESCBUS_ERR_LENGTH;
        }
        rx->payload_len = 0u;
        rx->state = (rx->header[3] == 0u) ? 4u : 3u;
        return ESCBUS_IN_PROGRESS;

    case 3u:
        rx->payload[rx->payload_len] = byte;
        rx->payload_len++;
        if (rx->payload_len >= rx->header[3]) {
            rx->state = 4u;
        }
        return ESCBUS_IN_PROGRESS;

    case 4u:
        rx->crc_hi = byte;
        rx->state = 5u;
        return ESCBUS_IN_PROGRESS;

    case 5u:
        rx->crc_lo = byte;
        rx->state = 0u;               /* 无论成败都重新找 SYNC */
        return escbus_finish(rx, frame, self_addr);

    default:
        rx->state = 0u;
        return ESCBUS_ERR_SYNC;
    }
}

uint8_t escbus_poll(escbus_rx_t *rx, const uint8_t *buf, uint8_t len,
                    uint8_t self_addr, escbus_frame_t *frame, uint8_t *got_frame)
{
    uint8_t used;
    uint8_t limit;
    escbus_status_t status;

    *got_frame = 0u;
    limit = len;
    if (limit > ESCBUS_POLL_BUDGET) {
        limit = ESCBUS_POLL_BUDGET;
    }

    for (used = 0; used < limit; used++) {
        status = escbus_feed(rx, buf[used], frame, self_addr);
        if (status == ESCBUS_OK) {
            /* 一帧有效。继续喂剩余的字节是可以的，但那样 *frame 会被
             * 下一帧覆盖；这里选择立即返回，让调用方先用掉这一帧。
             * 剩余字节留在 UART 缓冲里，下个主环周期再来。 */
            *got_frame = 1u;
            return (uint8_t)(used + 1u);
        }
    }
    return limit;
}

/* --------------------------------------------------------------------------
 * CTRL 解码（文档 §4.2）
 * -------------------------------------------------------------------------- */
uint8_t escbus_decode_ctrl(const uint8_t *payload, uint8_t len, escbus_ctrl_t *out)
{
    uint8_t i;

    if (len != ESCBUS_CTRL_PAYLOAD_LEN) {
        return 0u;
    }
    /* 保留位必须为 0。宁可整帧拒绝，也不要按未来语义猜测执行。 */
    if ((payload[6] & ESCBUS_FLAG_RESERVED) != 0u) {
        return 0u;
    }

    for (i = 0; i < ESCBUS_CTRL_SLOTS; i++) {
        out->thr[i] = payload[i];
    }
    out->flags = payload[6];
    out->poll = payload[7];

    out->armed = (uint8_t)((out->flags & ESCBUS_FLAG_ARM) ? 1u : 0u);
    out->brake = (uint8_t)((out->flags & ESCBUS_FLAG_BRAKE) ? 1u : 0u);
    out->reverse = (uint8_t)((out->flags & ESCBUS_FLAG_DIR_REV) ? 1u : 0u);
    out->throttle = 0u;

    return 1u;
}

uint8_t escbus_ctrl_for_node(escbus_ctrl_t *ctrl, uint8_t addr)
{
    if (addr < ESCBUS_ADDR_FIRST_NODE || addr > ESCBUS_ADDR_LAST_NODE) {
        ctrl->throttle = 0u;
        return 0u;
    }
    ctrl->throttle = ctrl->thr[addr - ESCBUS_ADDR_FIRST_NODE];
    return 1u;
}

/*
 * 油门字节 -> PWM 微秒。与飞控侧 AP_AM32Kiss::throttle_to_byte() 互逆：
 *
 *   FC :  byte = (clamp(pwm,1000,2000) - 1000) * 255 / 1000   四舍五入
 *   ESC:  pwm  = 1000 + byte * 1000 / 255                     整数除法
 *
 * 用 uint32_t 中间量避免 255*1000 在 16 位上溢出（65535 > 255000）。
 * 往返误差 ≤1 us，见文档 §4.2 的表。
 */
uint16_t escbus_throttle_to_us(uint8_t byte)
{
    uint32_t scaled = (uint32_t)byte * 1000u;
    return (uint16_t)(1000u + (scaled / 255u));
}

/* --------------------------------------------------------------------------
 * 紧凑 CTRL（文档 §4.2.1）
 *
 * 与 legacy 完全独立的解码路径：两者只有 CRC 函数共用。这一点是刻意的，
 * 一个节点的电机控制只能认一种格式，不能因为一段噪声字节把解释切到
 * 另一种上去。
 * -------------------------------------------------------------------------- */
void escbus_compact_rx_reset(escbus_compact_rx_t *rx)
{
    uint8_t i;

    for (i = 0; i < ESCBUS_COMPACT_FRAME_LEN; i++) {
        rx->buf[i] = 0u;
    }
    rx->used = 0u;
    rx->frames_ok = 0u;
    rx->frames_bad_crc = 0u;
    rx->frames_bad_flags = 0u;
    rx->bytes_dropped = 0u;
}

uint8_t escbus_decode_compact(const uint8_t *buf, uint8_t len,
                              escbus_compact_ctrl_t *out)
{
    uint16_t want;
    uint16_t got;
    uint8_t i;

    if (len != ESCBUS_COMPACT_FRAME_LEN) {
        return 0u;
    }
    if (buf[0] != ESCBUS_COMPACT_SYNC0 || buf[1] != ESCBUS_COMPACT_SYNC1) {
        return 0u;
    }
    /* 保留位非 0 与 CRC 错分开判定：前者是版本/配置不匹配，后者是噪声。
     * 两者都整帧丢弃，不按未来语义猜测执行。 */
    if ((buf[3] & ESCBUS_FLAG_RESERVED) != 0u) {
        return 0u;
    }

    want = escbus_crc16(&buf[2], ESCBUS_COMPACT_CRC_SPAN);
    got = (uint16_t)(((uint16_t)buf[ESCBUS_COMPACT_FRAME_LEN - 2u] << 8) |
                     (uint16_t)buf[ESCBUS_COMPACT_FRAME_LEN - 1u]);
    if (want != got) {
        return 0u;
    }

    for (i = 0; i < ESCBUS_CTRL_SLOTS; i++) {
        out->thr[i] = buf[ESCBUS_COMPACT_SLOT_OFF + i];
    }
    out->seq = buf[2];
    out->flags = buf[3];
    out->armed = (uint8_t)((out->flags & ESCBUS_FLAG_ARM) ? 1u : 0u);
    out->brake = (uint8_t)((out->flags & ESCBUS_FLAG_BRAKE) ? 1u : 0u);
    out->reverse = (uint8_t)((out->flags & ESCBUS_FLAG_DIR_REV) ? 1u : 0u);
    out->throttle = 0u;
    return 1u;
}

uint8_t escbus_compact_feed(escbus_compact_rx_t *rx, uint8_t byte,
                            escbus_compact_ctrl_t *out)
{
    uint8_t i;

    /* 窗口滑动：满了就丢最旧的一个字节，再收新的。帧长固定 12，所以每一
     * 个可能的起点都会恰好一次落到窗口首字节并被完整校验——这就是
     * “丢 1 字节再扫”（文档 §7.1），只是用固定窗口实现，不需要额外状态。 */
    if (rx->used >= ESCBUS_COMPACT_FRAME_LEN) {
        for (i = 1u; i < ESCBUS_COMPACT_FRAME_LEN; i++) {
            rx->buf[i - 1u] = rx->buf[i];
        }
        rx->used = (uint8_t)(ESCBUS_COMPACT_FRAME_LEN - 1u);
    }
    rx->buf[rx->used] = byte;
    rx->used++;

    if (rx->used < ESCBUS_COMPACT_FRAME_LEN) {
        return 0u;
    }
    /* 窗口首字节不是 SYNC 就什么也不做：下一个字节会把它挤出去。
     * 这里不计数，否则空闲总线上每个字节都算一次“丢弃”。 */
    if (rx->buf[0] != ESCBUS_COMPACT_SYNC0 || rx->buf[1] != ESCBUS_COMPACT_SYNC1) {
        return 0u;
    }

    /* 同步对上了才分类统计：保留位错与 CRC 错指向不同的故障。 */
    if ((rx->buf[3] & ESCBUS_FLAG_RESERVED) != 0u) {
        rx->frames_bad_flags++;
        rx->bytes_dropped++;
        return 0u;
    }
    if (escbus_decode_compact(rx->buf, ESCBUS_COMPACT_FRAME_LEN, out) == 0u) {
        rx->frames_bad_crc++;
        rx->bytes_dropped++;
        return 0u;
    }

    rx->frames_ok++;
    /* 收完一帧就清空：下一帧必须从新的 SYNC 开始，不能把上一帧的尾巴
     * 当候选起点，否则同一帧会被重复计入。 */
    rx->used = 0u;
    return 1u;
}

uint8_t escbus_compact_for_node(escbus_compact_ctrl_t *ctrl, uint8_t addr)
{
    if (addr < ESCBUS_ADDR_FIRST_NODE || addr > ESCBUS_ADDR_LAST_NODE) {
        ctrl->throttle = 0u;
        return 0u;
    }
    ctrl->throttle = ctrl->thr[addr - ESCBUS_ADDR_FIRST_NODE];
    return 1u;
}

#endif /* ESC_BUS_ENABLED || ESCBUS_HOST_TEST */
