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
        if ((uint8_t)(type & 0x3Fu) == ESCBUS_TYPE_PROV_DISCOVER) {
            rx->frames_prov_bad_crc++;
        }
        return ESCBUS_ERR_CRC;
    }

    src = (uint8_t)((node >> 4) & 0x0Fu);
    dst = (uint8_t)(node & 0x0Fu);

    /* 版本位：TYPE 的高 2 位。不匹配说明对端是别的协议版本。 */
    if (((type >> ESCBUS_VERSION_SHIFT) & 0x03u) != ESCBUS_VERSION) {
        return ESCBUS_ERR_VERSION;
    }

    if (self_addr == ESCBUS_SELF_UNASSIGNED) {
        /*
         * 没有身份的节点（文档 §6.5）。它还没有单播地址，所以只有一类帧
         * 可能是给它的：飞控发的广播配发帧。
         *
         * 这里不能用 self_addr == 0 来表达这件事：0 是飞控自己的地址，
         * 飞控侧接收必须继续收 dst=0 的帧。回环仍然要识别，只是地址
         * 换成了节点侧发帧用的 0x0E。
         */
        if (src == ESCBUS_ADDR_UNASSIGNED) {
            rx->frames_self++;
            return ESCBUS_ERR_SELF;
        }
        if (src != ESCBUS_ADDR_FC || dst != ESCBUS_ADDR_BROADCAST) {
            return ESCBUS_ERR_ADDRESS;
        }
    } else {
        /* R30 回环：自己发的帧。静默丢弃，不计入任何错误统计。 */
        if (src == self_addr) {
            rx->frames_self++;
            return ESCBUS_ERR_SELF;
        }

        /* 地址过滤：广播或本机。其它一律丢弃，且不得驱动 TX。 */
        if (dst != ESCBUS_ADDR_BROADCAST && dst != self_addr) {
            return ESCBUS_ERR_ADDRESS;
        }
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
        {
            const escbus_status_t status = escbus_finish(rx, frame, self_addr);
            if (status != ESCBUS_OK
                && (uint8_t)(rx->header[0] & 0x3Fu)
                   == ESCBUS_TYPE_PROV_DISCOVER) {
                rx->frames_prov_bad_crc++;
            }
            return status;
        }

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

/* --------------------------------------------------------------------------
 * 维护 / 更新通道（文档 §6.4）
 *
 * 这一节只做结构校验：长度、node 范围、chunk_len 与 LEN 是否一致、状态码
 * 是否已知。token/nonce/UID 的语义判定在 escupdate_session_accept() 里，
 * 不在这里重复——否则两层各有一套规则，改一处就会不一致。
 *
 * 关于 CRC 字节序：与帧其余部分一致，高字节先发。ACK 的编码函数是这一层
 * 唯一向上提供字节的函数，所以这里必须与 escbus_finish() 的读取顺序一致；
 * 两侧宿主测试都用生成器向量断言这一点。
 * -------------------------------------------------------------------------- */
static uint16_t escbus_maint_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8));
}

static uint32_t escbus_maint_le24(const uint8_t *p)
{
    return (uint32_t)((uint32_t)p[0]
                      | ((uint32_t)p[1] << 8)
                      | ((uint32_t)p[2] << 16));
}

static uint32_t escbus_maint_le32(const uint8_t *p)
{
    return (uint32_t)((uint32_t)p[0]
                      | ((uint32_t)p[1] << 8)
                      | ((uint32_t)p[2] << 16)
                      | ((uint32_t)p[3] << 24));
}

static uint8_t escbus_maint_node_valid(uint8_t node)
{
    return (uint8_t)(node >= ESCBUS_ADDR_FIRST_NODE &&
                     node <= ESCBUS_ADDR_LAST_NODE);
}

uint8_t escbus_maint_is_type(uint8_t type)
{
    return (uint8_t)(type >= ESCBUS_TYPE_MAINT_LOCK &&
                     type <= ESCBUS_TYPE_MAINT_ACK);
}

uint8_t escbus_maint_is_request(uint8_t type)
{
    return (uint8_t)(type >= ESCBUS_MAINT_FIRST_REQUEST &&
                     type <= ESCBUS_MAINT_LAST_REQUEST);
}

uint8_t escbus_maint_status_is_failure(uint8_t status)
{
    return (uint8_t)((status & ESCBUS_MAINT_STATUS_FAILURE_FLAG) ? 1u : 0u);
}

uint8_t escbus_maint_status_is_success_for(uint8_t request, uint8_t status)
{
    switch (request) {
    case ESCBUS_TYPE_MAINT_VERIFY:
        return (uint8_t)(status == ESCBUS_MAINT_STATUS_VERIFIED ? 1u : 0u);
    case ESCBUS_TYPE_MAINT_RUN:
        return (uint8_t)(status == ESCBUS_MAINT_STATUS_COMMITTED ? 1u : 0u);
    case ESCBUS_TYPE_MAINT_LOCK:
    case ESCBUS_TYPE_MAINT_HELLO:
    case ESCBUS_TYPE_MAINT_ENTER:
    case ESCBUS_TYPE_MAINT_ERASE:
    case ESCBUS_TYPE_MAINT_DATA:
    case ESCBUS_TYPE_MAINT_ABORT:
    case ESCBUS_TYPE_MAINT_EXIT:
        return (uint8_t)(status == ESCBUS_MAINT_STATUS_ACCEPTED ? 1u : 0u);
    default:
        return 0u;
    }
}

uint8_t escbus_maint_status_known(uint8_t status)
{
    if (status <= ESCBUS_MAINT_STATUS_COMMITTED) {
        return 1u;
    }
    return (uint8_t)(status >= ESCBUS_MAINT_ERR_KIND &&
                     status <= ESCBUS_MAINT_ERR_DECLARATION);
}

uint8_t escbus_maint_request_for_me(uint8_t type, uint8_t src, uint8_t dst,
                                    uint8_t self_addr)
{
    if (escbus_maint_is_request(type) == 0u) {
        return 0u;
    }
    if (src != ESCBUS_ADDR_FC) {
        return 0u;
    }
    if (escbus_maint_node_valid(self_addr) == 0u) {
        return 0u;
    }
    if (dst != self_addr) {
        return 0u;
    }
    return 1u;
}

uint8_t escbus_maint_decode_lock(const uint8_t *payload, uint8_t len, uint8_t *node)
{
    if (len != ESCBUS_MAINT_LOCK_LEN) {
        return 0u;
    }
    if (escbus_maint_node_valid(payload[0]) == 0u) {
        return 0u;
    }
    *node = payload[0];
    return 1u;
}

uint8_t escbus_maint_decode_hello(const uint8_t *payload, uint8_t len,
                                  escbus_maint_hello_t *out)
{
    uint8_t i;
    uint8_t any;

    if (len != ESCBUS_MAINT_HELLO_LEN) {
        return 0u;
    }
    if (escbus_maint_node_valid(payload[0]) == 0u) {
        return 0u;
    }
    /* 全 0 UID 不可能对应任何设备；它只会是未初始化数据。 */
    any = 0u;
    for (i = 0u; i < 7u; i++) {
        out->uid[i] = payload[1u + i];
        any = (uint8_t)(any | out->uid[i]);
    }
    if (any == 0u) {
        return 0u;
    }
    out->node = payload[0];
    return 1u;
}

uint8_t escbus_maint_decode_enter(const uint8_t *payload, uint8_t len,
                                  escbus_maint_enter_t *out)
{
    uint8_t i;
    uint8_t any;

    if (len != ESCBUS_MAINT_ENTER_LEN) {
        return 0u;
    }
    if (escbus_maint_node_valid(payload[0]) == 0u) {
        return 0u;
    }
    any = 0u;
    for (i = 0u; i < 7u; i++) {
        out->uid[i] = payload[1u + i];
        any = (uint8_t)(any | out->uid[i]);
    }
    if (any == 0u) {
        return 0u;
    }
    out->node = payload[0];
    out->nonce = escbus_maint_le16(&payload[8]);
    return 1u;
}

uint8_t escbus_maint_decode_erase(const uint8_t *payload, uint8_t len,
                                  escbus_maint_erase_t *out)
{
    if (len != ESCBUS_MAINT_ERASE_LEN) {
        return 0u;
    }
    out->token = escbus_maint_le16(&payload[0]);
    out->image_length = escbus_maint_le16(&payload[2]);
    out->image_crc32 = escbus_maint_le32(&payload[4]);
    out->target_origin = escbus_maint_le32(&payload[8]);
    out->image_abi = escbus_maint_le16(&payload[12]);
    return 1u;
}

uint8_t escbus_maint_decode_data(const uint8_t *payload, uint8_t len,
                                 escbus_maint_data_t *out)
{
    uint8_t i;
    uint8_t chunk_len;

    if (len < ESCBUS_MAINT_DATA_HEADER_LEN) {
        return 0u;
    }
    chunk_len = payload[7];
    if (chunk_len == 0u || chunk_len > ESCBUS_MAINT_DATA_MAX_CHUNK) {
        return 0u;
    }
    /* LEN 与 chunk_len 必须一致，否则同一帧有两种读法。 */
    if ((uint8_t)(ESCBUS_MAINT_DATA_HEADER_LEN + chunk_len) != len) {
        return 0u;
    }
    out->token = escbus_maint_le16(&payload[0]);
    out->sequence = escbus_maint_le16(&payload[2]);
    out->offset = escbus_maint_le24(&payload[4]);
    out->chunk_len = chunk_len;
    for (i = 0u; i < chunk_len; i++) {
        out->chunk[i] = payload[ESCBUS_MAINT_DATA_HEADER_LEN + i];
    }
    return 1u;
}

uint8_t escbus_maint_decode_token(const uint8_t *payload, uint8_t len,
                                  uint16_t *token)
{
    if (len != ESCBUS_MAINT_TOKEN_LEN) {
        return 0u;
    }
    *token = escbus_maint_le16(payload);
    return 1u;
}

uint8_t escbus_maint_decode_empty(const uint8_t *payload, uint8_t len)
{
    (void)payload;
    return (uint8_t)(len == ESCBUS_MAINT_EMPTY_LEN ? 1u : 0u);
}

uint8_t escbus_maint_decode_ack(const uint8_t *payload, uint8_t len,
                                escbus_maint_ack_t *out)
{
    uint8_t i;

    if (len != ESCBUS_MAINT_ACK_LEN) {
        return 0u;
    }
    if (escbus_maint_is_request(payload[0]) == 0u) {
        return 0u;
    }
    /* 未知状态码整帧拒绝：不能靠“小于 0x10 即成功”去猜一个将来新增的状态。 */
    if (escbus_maint_status_known(payload[1]) == 0u) {
        return 0u;
    }
    if (escbus_maint_node_valid(payload[2]) == 0u) {
        return 0u;
    }
    out->request = payload[0];
    out->status = payload[1];
    out->node = payload[2];
    out->request_seq = payload[3];
    out->series = payload[4];
    out->token = escbus_maint_le16(&payload[5]);
    for (i = 0u; i < 7u; i++) {
        out->uid[i] = payload[7u + i];
    }
    return 1u;
}

/* 1 = uid 全 0。 */
static uint8_t escbus_maint_uid_zero(const uint8_t uid[7])
{
    uint8_t i;
    uint8_t any;

    any = 0u;
    for (i = 0u; i < 7u; i++) {
        any = (uint8_t)(any | uid[i]);
    }
    return (uint8_t)(any == 0u ? 1u : 0u);
}

uint8_t escbus_maint_encode_ack(const escbus_maint_ack_t *ack,
                                uint8_t *out, uint8_t capacity)
{
    uint8_t i;
    uint8_t success;
    uint8_t identity;

    if (capacity < ESCBUS_MAINT_ACK_LEN) {
        return 0u;
    }
    if (escbus_maint_is_request(ack->request) == 0u) {
        return 0u;
    }
    if (escbus_maint_status_known(ack->status) == 0u) {
        return 0u;
    }
    if (escbus_maint_node_valid(ack->node) == 0u) {
        return 0u;
    }

    /*
     * 字段组合校验。这一层只守编码器自己知道的规则，目的是让错误的应答
     * 根本发不出去；飞控侧仍然要逐项核对（见 escbus.h 的 ACK 说明）。
     */
    success = (uint8_t)(ack->status < ESCBUS_MAINT_STATUS_FAILURE_FLAG ? 1u : 0u);
    identity = (uint8_t)((ack->request == ESCBUS_TYPE_MAINT_HELLO ||
                          ack->request == ESCBUS_TYPE_MAINT_ENTER) ? 1u : 0u);

    /* UID 只在 HELLO/ENTER 成功时出现。 */
    if (identity != 0u && success != 0u) {
        if (escbus_maint_uid_zero(ack->uid) != 0u) {
            return 0u;
        }
    } else if (escbus_maint_uid_zero(ack->uid) == 0u) {
        return 0u;
    }

    /* ENTER 成功必须签发新的非零 token。 */
    if (ack->request == ESCBUS_TYPE_MAINT_ENTER && success != 0u &&
        ack->token == 0u) {
        return 0u;
    }

    if (ack->status == ESCBUS_MAINT_ERR_TOKEN && ack->token != 0u) {
        return 0u;
    }
    if (ack->request == ESCBUS_TYPE_MAINT_LOCK ||
        ack->request == ESCBUS_TYPE_MAINT_HELLO ||
        ack->request == ESCBUS_TYPE_MAINT_ABORT ||
        ack->request == ESCBUS_TYPE_MAINT_EXIT) {
        if (ack->token != 0u) {
            return 0u;
        }
    }
    out[0] = ack->request;
    out[1] = ack->status;
    out[2] = ack->node;
    out[3] = ack->request_seq;
    out[4] = ack->series;
    out[5] = (uint8_t)(ack->token & 0xFFu);
    out[6] = (uint8_t)(ack->token >> 8);
    for (i = 0u; i < 7u; i++) {
        out[7u + i] = ack->uid[i];
    }
    return 1u;
}

/* --------------------------------------------------------------------------
 * 节点配发通道（PROV，文档 §6.5）
 *
 * 与维护层同样的分工：这里只判“结构是否成立”（长度、范围、UID 非零、
 * 保留字节为 0、状态码已知）。谁该应答、在什么状态下应答，属于节点侧策略，
 * 分别在 bootloader_runtime.c 与 bootapp_runtime_maint.c 里。
 * -------------------------------------------------------------------------- */
uint8_t escbus_prov_is_type(uint8_t type)
{
    return (uint8_t)(type >= ESCBUS_TYPE_PROV_DISCOVER &&
                     type <= ESCBUS_TYPE_PROV_ACK);
}

uint8_t escbus_prov_is_request(uint8_t type)
{
    return (uint8_t)(type >= ESCBUS_PROV_FIRST_REQUEST &&
                     type <= ESCBUS_PROV_LAST_REQUEST);
}

uint8_t escbus_prov_status_known(uint8_t status)
{
    return (uint8_t)(status <= ESCBUS_PROV_ERR_FLASH);
}

/* 1 = uid 全 0。全 0 不可能对应任何设备，只会是未初始化数据。 */
static uint8_t escbus_prov_uid_valid(const uint8_t *uid)
{
    uint8_t i;
    uint8_t any;

    any = 0u;
    for (i = 0u; i < ESCBUS_PROV_UID_LEN; i++) {
        any = (uint8_t)(any | uid[i]);
    }
    return (uint8_t)(any != 0u ? 1u : 0u);
}

/* 0 或 1..6：ANNOUNCE 与 ACK 都要能表达“还没有地址”。 */
static uint8_t escbus_prov_address_known(uint8_t node)
{
    if (node == 0u) {
        return 1u;
    }
    return escbus_maint_node_valid(node);
}

uint8_t escbus_prov_decode_discover(const uint8_t *payload, uint8_t len,
                                    escbus_prov_discover_t *out)
{
    if (payload == 0 || out == 0) {
        return 0u;
    }
    if (len != ESCBUS_PROV_DISCOVER_LEN) {
        return 0u;
    }
    if (payload[2] < ESCBUS_PROV_SLOT_MIN ||
        payload[2] > ESCBUS_PROV_SLOT_MAX) {
        return 0u;
    }
    if (payload[3] < ESCBUS_PROV_SLOT_MS_MIN ||
        payload[3] > ESCBUS_PROV_SLOT_MS_MAX) {
        return 0u;
    }
    out->seed = escbus_maint_le16(&payload[0]);
    out->slot_count = payload[2];
    out->slot_ms = payload[3];
    return 1u;
}

uint8_t escbus_prov_decode_identify(const uint8_t *payload, uint8_t len,
                                    escbus_prov_identify_t *out)
{
    uint8_t i;

    if (payload == 0 || out == 0) {
        return 0u;
    }
    if (len != ESCBUS_PROV_IDENTIFY_LEN) {
        return 0u;
    }
    if (escbus_prov_uid_valid(payload) == 0u) {
        return 0u;
    }
    if (payload[7] < ESCBUS_PROV_DURATION_MIN ||
        payload[7] > ESCBUS_PROV_DURATION_MAX) {
        return 0u;
    }
    if (payload[8] != 0u) {
        return 0u;
    }
    for (i = 0u; i < ESCBUS_PROV_UID_LEN; i++) {
        out->uid[i] = payload[i];
    }
    out->duration_100ms = payload[7];
    return 1u;
}

uint8_t escbus_prov_decode_assign(const uint8_t *payload, uint8_t len,
                                  escbus_prov_assign_t *out)
{
    uint8_t i;

    if (payload == 0 || out == 0) {
        return 0u;
    }
    if (len != ESCBUS_PROV_ASSIGN_LEN) {
        return 0u;
    }
    if (escbus_prov_uid_valid(payload) == 0u) {
        return 0u;
    }
    if (escbus_maint_node_valid(payload[7]) == 0u) {
        return 0u;
    }
    if (payload[8] != 0u) {
        return 0u;
    }
    for (i = 0u; i < ESCBUS_PROV_UID_LEN; i++) {
        out->uid[i] = payload[i];
    }
    out->new_node = payload[7];
    return 1u;
}

uint8_t escbus_prov_decode_announce(const uint8_t *payload, uint8_t len,
                                    escbus_prov_announce_t *out)
{
    uint8_t i;

    if (payload == 0 || out == 0) {
        return 0u;
    }
    if (len != ESCBUS_PROV_ANNOUNCE_LEN) {
        return 0u;
    }
    if (escbus_prov_uid_valid(payload) == 0u) {
        return 0u;
    }
    if (escbus_prov_address_known(payload[7]) == 0u) {
        return 0u;
    }
    if (payload[8] != ESCBUS_PROV_MODE_BOOTLOADER &&
        payload[8] != ESCBUS_PROV_MODE_BOOTAPP) {
        return 0u;
    }
    if (payload[9] != 0u) {
        return 0u;
    }
    for (i = 0u; i < ESCBUS_PROV_UID_LEN; i++) {
        out->uid[i] = payload[i];
    }
    out->current_node = payload[7];
    out->mode = payload[8];
    return 1u;
}

uint8_t escbus_prov_encode_announce(const escbus_prov_announce_t *announce,
                                    uint8_t *out, uint8_t capacity)
{
    uint8_t i;

    if (announce == 0 || out == 0) {
        return 0u;
    }
    if (capacity < (uint8_t)ESCBUS_PROV_ANNOUNCE_LEN) {
        return 0u;
    }
    if (escbus_prov_uid_valid(announce->uid) == 0u) {
        return 0u;
    }
    if (escbus_prov_address_known(announce->current_node) == 0u) {
        return 0u;
    }
    if (announce->mode != ESCBUS_PROV_MODE_BOOTLOADER &&
        announce->mode != ESCBUS_PROV_MODE_BOOTAPP) {
        return 0u;
    }
    for (i = 0u; i < ESCBUS_PROV_UID_LEN; i++) {
        out[i] = announce->uid[i];
    }
    out[7] = announce->current_node;
    out[8] = announce->mode;
    out[9] = 0u;
    return 1u;
}

uint8_t escbus_prov_decode_ack(const uint8_t *payload, uint8_t len,
                               escbus_prov_ack_t *out)
{
    uint8_t i;

    if (payload == 0 || out == 0) {
        return 0u;
    }
    if (len != ESCBUS_PROV_ACK_LEN) {
        return 0u;
    }
    /* 只有 IDENTIFY 与 ASSIGN 有应答：DISCOVER 的答案是 ANNOUNCE。 */
    if (payload[0] != ESCBUS_TYPE_PROV_IDENTIFY &&
        payload[0] != ESCBUS_TYPE_PROV_ASSIGN) {
        return 0u;
    }
    if (escbus_prov_status_known(payload[1]) == 0u) {
        return 0u;
    }
    if (escbus_prov_uid_valid(&payload[3]) == 0u) {
        return 0u;
    }
    if (escbus_prov_address_known(payload[10]) == 0u) {
        return 0u;
    }
    out->request = payload[0];
    out->status = payload[1];
    out->request_seq = payload[2];
    for (i = 0u; i < ESCBUS_PROV_UID_LEN; i++) {
        out->uid[i] = payload[3u + i];
    }
    out->assigned_node = payload[10];
    return 1u;
}

uint8_t escbus_prov_encode_ack(const escbus_prov_ack_t *ack,
                               uint8_t *out, uint8_t capacity)
{
    uint8_t i;

    if (ack == 0 || out == 0) {
        return 0u;
    }
    if (capacity < (uint8_t)ESCBUS_PROV_ACK_LEN) {
        return 0u;
    }
    if (ack->request != ESCBUS_TYPE_PROV_IDENTIFY &&
        ack->request != ESCBUS_TYPE_PROV_ASSIGN) {
        return 0u;
    }
    if (escbus_prov_status_known(ack->status) == 0u) {
        return 0u;
    }
    if (escbus_prov_uid_valid(ack->uid) == 0u) {
        return 0u;
    }
    if (escbus_prov_address_known(ack->assigned_node) == 0u) {
        return 0u;
    }
    out[0] = ack->request;
    out[1] = ack->status;
    out[2] = ack->request_seq;
    for (i = 0u; i < ESCBUS_PROV_UID_LEN; i++) {
        out[3u + i] = ack->uid[i];
    }
    out[10] = ack->assigned_node;
    return 1u;
}

uint8_t escbus_prov_slot(const uint8_t uid[ESCBUS_PROV_UID_LEN], uint16_t seed,
                         uint8_t slot_count)
{
    uint8_t buf[ESCBUS_PROV_UID_LEN + 2u];
    uint8_t i;
    uint16_t crc;

    if (uid == 0 || slot_count == 0u) {
        return 0u;
    }
    for (i = 0u; i < ESCBUS_PROV_UID_LEN; i++) {
        buf[i] = uid[i];
    }
    /* seed 的字节序：低字节在前，与帧里其余多字节字段一致。 */
    buf[ESCBUS_PROV_UID_LEN] = (uint8_t)(seed & 0xFFu);
    buf[ESCBUS_PROV_UID_LEN + 1u] = (uint8_t)(seed >> 8);
    crc = escbus_crc16(buf, (uint8_t)(ESCBUS_PROV_UID_LEN + 2u));
    return (uint8_t)(crc % (uint16_t)slot_count);
}

uint32_t escbus_prov_announce_delay_us(const uint8_t uid[ESCBUS_PROV_UID_LEN],
                                       uint16_t seed, uint8_t slot_count,
                                       uint8_t slot_ms)
{
    uint32_t slot;

    slot = (uint32_t)escbus_prov_slot(uid, seed, slot_count);
    return (uint32_t)(slot * (uint32_t)slot_ms * 1000ul + 1000ul);
}

#endif /* ESC_BUS_ENABLED || ESCBUS_HOST_TEST */
