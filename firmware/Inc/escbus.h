/*
 * escbus.h
 *
 * ESC Bus v1 的接收端实现，见 docs/ESC_BUS_PROTOCOL.md。
 *
 * 本文件只做四件事：把字节流切回帧、校验、把 CTRL 帧解码成油门与状态，
 * 以及维护/更新通道的载荷编解码（文档 §6.4）。它不碰硬件、不碰 UART、
 * 不碰 IAP、不碰电机——这样同一份代码能在 Keil C251 和宿主机 gcc 上各
 * 编译一次，测试才能真正跑到产品代码。
 *
 * C251 约束（不是风格偏好）：
 *   - C90：变量必须在块首声明，不能有 // 注释之外的 C99 语法
 *   - 没有 <stdint.h>：uint8_t 等由 mcu.h / nstdint.h 提供
 *   - 没有 <string.h> 的 memcpy 保证：只用逐字节循环
 *   - 没有 <stdbool.h>：bool 是 nstdbool.h 里的 bit
 * 因此本文件不使用 memset/memcpy，也不在声明中初始化数组。
 */

#ifndef ESCBUS_H
#define ESCBUS_H

#ifdef ESCBUS_HOST_TEST
/* 宿主机测试用真正的 stdint，避免 bit 类型与 8051 sbit 语义冲突。
 * 测试侧不需要 ESC_BUS_ENABLED（ESCBUS_HOST_TEST 已经强制打开协议层），
 * 但为了让 #if ESC_BUS_ENABLED 在两边都能求值，这里给一个默认值。 */
#include <stdint.h>
#ifndef ESC_BUS_ENABLED
#define ESC_BUS_ENABLED 1
#endif
#else
#include "mcu.h"
#include "targets.h"     /* ESC_BUS_ENABLED：escbus.c 靠它决定是否编译进来 */
#endif

/* ---- 线格式常量（与文档 §3 一一对应） ---- */
#define ESCBUS_SYNC0            0xB5u
#define ESCBUS_SYNC1            0xEBu
#define ESCBUS_VERSION          1u
#define ESCBUS_VERSION_SHIFT    6u
#define ESCBUS_HEADER_LEN       6u   /* sync(2) type(1) node(1) seq(1) len(1) */
#define ESCBUS_CRC_LEN          2u
#define ESCBUS_MAX_PAYLOAD      32u
#define ESCBUS_MAX_FRAME        (ESCBUS_HEADER_LEN + ESCBUS_MAX_PAYLOAD + ESCBUS_CRC_LEN)

/* ---- 消息类型 ---- */
#define ESCBUS_TYPE_CTRL        0x01u
#define ESCBUS_TYPE_TEL         0x02u
#define ESCBUS_TYPE_PARAM_REQ   0x03u
#define ESCBUS_TYPE_PARAM_RSP   0x04u
#define ESCBUS_TYPE_NODE_CMD    0x05u
#define ESCBUS_TYPE_NODE_INFO   0x06u
#define ESCBUS_TYPE_NODE_ACK    0x07u

/* ---- 地址 ---- */
#define ESCBUS_ADDR_FC          0x00u
#define ESCBUS_ADDR_BROADCAST   0x0Fu
#define ESCBUS_ADDR_FIRST_NODE  0x01u
#define ESCBUS_ADDR_LAST_NODE   0x06u
/*
 * Source address a node uses while it has no identity yet (local_node == 0,
 * document §6.5).  It is not a node address: the flight controller never
 * targets it, and a node that owns it accepts only the broadcast provisioning
 * frames.
 */
#define ESCBUS_ADDR_UNASSIGNED  0x0Eu

/*
 * `self_addr` value for a receiver that has no unicast address (local_node 0).
 *
 * 0 cannot mean this: 0 is the flight controller's own address, and the FC-side
 * receiver (self_addr == ESCBUS_ADDR_FC) must keep accepting frames addressed
 * to it.  An unassigned node therefore calls escbus_feed() with this sentinel,
 * which is never a valid 4-bit address:
 *
 *   - accept only a broadcast (dst == 0x0F) from the flight controller
 *     (src == 0x00), which is how PROV_DISCOVER / _IDENTIFY / _ASSIGN arrive;
 *   - drop a frame whose src is ESCBUS_ADDR_UNASSIGNED (0x0E): that is this
 *     node's own ANNOUNCE or PROV_ACK coming back over the R30 loop;
 *   - drop every unicast, whatever its source or destination.
 */
#define ESCBUS_SELF_UNASSIGNED  0xFFu

/* ---- CTRL 载荷（文档 §4.2） ---- */
#define ESCBUS_CTRL_SLOTS       6u
#define ESCBUS_CTRL_PAYLOAD_LEN 8u

/*
 * 紧凑 CTRL（文档 §4.2.1）：SYNC2 SEQ FLAGS THR6 CRC2，固定 12 字节。
 *
 * 没有 node/len/poll 字段：紧凑帧只用于广播，接收方从不回传。
 * SYNC 用 0xB5 0xEC，与 legacy 的 0xB5 0xEB 不同，两个格式不能互解。
 */
#define ESCBUS_COMPACT_SYNC0      0xB5u
#define ESCBUS_COMPACT_SYNC1      0xECu
#define ESCBUS_COMPACT_FRAME_LEN  12u
#define ESCBUS_COMPACT_CRC_SPAN   8u   /* SEQ..THR[5]，不含 SYNC */
#define ESCBUS_COMPACT_SLOT_OFF   4u   /* THR[0] 在帧内的偏移 */

/* CTRL.flags */
#define ESCBUS_FLAG_ARM         0x01u
#define ESCBUS_FLAG_BRAKE       0x02u
#define ESCBUS_FLAG_DIR_REV     0x04u
#define ESCBUS_FLAG_RESERVED    0xF8u  /* 必须为 0，否则整帧拒绝 */

/*
 * 解析结果。
 *
 * 注意 ESCBUS_ERR_SELF 单独成一类：R30 把 A 与 B 桥起来（文档 §2.3），
 * 所以每个节点都会收到自己发出的帧。它必须被丢弃，且**不计入任何错误
 * 统计**，否则链路看起来永远有 1/7 的坏帧率。
 */
typedef enum escbus_status {
    ESCBUS_OK = 0,          /* 刚好凑齐一帧且通过全部校验 */
    ESCBUS_IN_PROGRESS,     /* 帧还没收完，不是错误 */
    ESCBUS_ERR_SYNC,        /* 同步字节不匹配，已丢弃 1 字节 */
    ESCBUS_ERR_VERSION,     /* 版本位不是 1 */
    ESCBUS_ERR_LENGTH,      /* LEN > 32 */
    ESCBUS_ERR_CRC,         /* CRC-16 不匹配 */
    ESCBUS_ERR_SELF,        /* src == 本机地址（R30 回环），静默丢弃 */
    ESCBUS_ERR_ADDRESS,     /* dst 既不是本机也不是广播 */
    ESCBUS_ERR_TYPE,        /* 未知 TYPE */
    ESCBUS_ERR_RESERVED     /* 保留位非 0 */
} escbus_status_t;

/*
 * 接收状态机。
 *
 * 一次 escbus_poll() 最多消费 ESCBUS_POLL_BUDGET 个字节，保证 20 kHz 主环
 * 的每次调用有上界。一帧 CTRL 是 16 字节，8-O-1 下 352 us = 7 个主环周期，
 * 按 8 字节预算 2 个周期收完。
 */
#define ESCBUS_POLL_BUDGET      8u

typedef struct escbus_rx {
    /* 0=找 SYNC0  1=找 SYNC1  2=收 4 字节头  3=收载荷  4=收 CRC 高  5=收 CRC 低 */
    uint8_t  state;
    uint8_t  header[4];     /* type/node/seq/len，即去掉 SYNC 的帧头 */
    uint8_t  header_len;
    uint8_t  payload[ESCBUS_MAX_PAYLOAD];
    uint8_t  payload_len;
    uint8_t  crc_hi;
    uint8_t  crc_lo;

    /* 统计。只做计数，不做判断，便于串口读出后判断链路质量。 */
    uint16_t frames_ok;
    uint16_t frames_bad_crc;
    uint16_t frames_bad_length;
    /* Complete headers whose TYPE was PROV_DISCOVER, counted before the CRC and
     * before any session decision.  It answers "did the request frame reach the
     * node at all", which a CRC counter cannot when the frame is framed but the
     * payload-length or CRC then rejects it. */
    uint16_t frames_prov_hdr;
    /* PROV_DISCOVER frames whose 24-bit CRC did not match. */
    uint16_t frames_prov_bad_crc;
    uint16_t frames_self;
    uint16_t bytes_dropped;
} escbus_rx_t;

/* 解出的一帧。payload 指向 escbus_rx_t 内部的缓冲，不另行分配。 */
typedef struct escbus_frame {
    uint8_t type;
    uint8_t src;
    uint8_t dst;
    uint8_t seq;
    uint8_t len;
    uint8_t *payload;
} escbus_frame_t;

/* CTRL 帧解码结果。 */
typedef struct escbus_ctrl {
    uint8_t thr[ESCBUS_CTRL_SLOTS];  /* 节点 1..6 的油门，0..255 */
    uint8_t flags;
    uint8_t poll;                    /* 本轮要回 TEL 的节点，0 = 不轮询 */

    /* 以下由 escbus_ctrl_for_node() 填充，便于调用方直接使用 */
    uint8_t throttle;                /* 本节点的油门字节 */
    uint8_t armed;
    uint8_t brake;
    uint8_t reverse;
} escbus_ctrl_t;

/* ---- 生命周期 ---- */

/* 复位接收状态机与统计。必须在 UART 打开之前调用一次。 */
void escbus_rx_reset(escbus_rx_t *rx);

/*
 * 喂一个字节。返回 ESCBUS_OK 表示刚好凑齐一帧且通过校验，此时 *frame
 * 指向 rx 内部的载荷缓冲。其它返回值表示这一字节没有产生有效帧。
 *
 * self_addr 是接收方自己的地址：
 *   1..6                    一个已配发的节点
 *   ESCBUS_ADDR_FC (0)      飞控侧接收（测试与协议验证用）：接收广播与
 *                           dst=0，丢弃 src=0 的自身回环
 *   ESCBUS_SELF_UNASSIGNED  还没有身份的节点（local_node 0）：只收飞控发的
 *                           广播，丢弃 src=0x0E 回环与一切单播
 *
 * 注意：ESCBUS_OK 时 frame->payload 指向 rx->payload，下一次 escbus_feed()
 * 会覆盖它。调用方必须在同一个主环周期内用掉，不要缓存指针。
 */
escbus_status_t escbus_feed(escbus_rx_t *rx, uint8_t byte,
                            escbus_frame_t *frame, uint8_t self_addr);

/*
 * 从缓冲区批量喂字节，最多 ESCBUS_POLL_BUDGET 个。返回实际消费的字节数。
 * 返回 ESCBUS_OK 的帧通过 *got_frame 报告（1 = 有一帧）。
 *
 * 这是主环应该调用的唯一入口：它把“读多少”和“解析”绑在一起，
 * 调用方不需要自己管预算。
 */
uint8_t escbus_poll(escbus_rx_t *rx, const uint8_t *buf, uint8_t len,
                    uint8_t self_addr, escbus_frame_t *frame, uint8_t *got_frame);

/* ---- 解码 ---- */

/* CTRL 载荷 -> escbus_ctrl_t。返回 1 = 成功，0 = 载荷长度不对或保留位非 0。 */
uint8_t escbus_decode_ctrl(const uint8_t *payload, uint8_t len, escbus_ctrl_t *out);

/*
 * 按节点地址取本节点的油门。addr 必须是 1..6。
 * 油门字节 -> PWM 微秒：1000 + byte*1000/255（文档 §4.2），
 * 误差 ≤1 us，是飞控侧量化公式的逆运算。
 */
uint8_t escbus_ctrl_for_node(escbus_ctrl_t *ctrl, uint8_t addr);
uint16_t escbus_throttle_to_us(uint8_t byte);

/* ---- 紧凑 CTRL ---- */

/*
 * 解析结果。与 legacy 分开计数，这样“收到 legacy 帧”不会被误读成
 * “紧凑链路有帧”。
 */
typedef struct escbus_compact_rx {
    uint8_t  buf[ESCBUS_COMPACT_FRAME_LEN];
    uint8_t  used;
    uint16_t frames_ok;
    uint16_t frames_bad_crc;
    uint16_t frames_bad_flags;
    uint16_t bytes_dropped;
} escbus_compact_rx_t;

/* 解出的紧凑 CTRL。没有 poll 字段——紧凑格式不允许轮询。 */
typedef struct escbus_compact_ctrl {
    uint8_t thr[ESCBUS_CTRL_SLOTS];
    uint8_t flags;
    uint8_t seq;
    uint8_t armed;
    uint8_t brake;
    uint8_t reverse;
    uint8_t throttle;   /* 由 escbus_compact_for_node() 填本节点油门 */
} escbus_compact_ctrl_t;

void escbus_compact_rx_reset(escbus_compact_rx_t *rx);

/*
 * 喂一个字节。返回 1 = 凑齐一帧且通过全部校验，此时 *out 有效。
 *
 * 重同步是“丢 1 字节再扫”（文档 §7.1）。帧长固定 12，所以缓冲只需 12 字节：
 * 满 12 字节后每来一个字节就丢最旧的一个，窗口滑动，任何起点最终都会
 * 落到窗口首字节并被完整校验一次。载荷里出现 0xB5 0xEC 只是多一个候选
 * 起点，由 CRC 否定。
 */
uint8_t escbus_compact_feed(escbus_compact_rx_t *rx, uint8_t byte,
                            escbus_compact_ctrl_t *out);

/*
 * 直接解码一段完整的 12 字节。返回 1 = 成功。
 * 校验顺序：长度/同步 -> 保留位 -> CRC。保留位非 0 与 CRC 错分开计数，
 * 因为两者指向完全不同的故障（固件版本不匹配 vs 链路噪声）。
 */
uint8_t escbus_decode_compact(const uint8_t *buf, uint8_t len,
                              escbus_compact_ctrl_t *out);

/* 按节点地址取本节点的油门，addr 必须是 1..6。 */
uint8_t escbus_compact_for_node(escbus_compact_ctrl_t *ctrl, uint8_t addr);

/* --------------------------------------------------------------------------
 * 维护 / 更新通道（文档 §6.4）
 *
 * 与 CTRL/TEL/PARAM_REQ/PARAM_RSP/NODE_CMD/NODE_INFO/NODE_ACK 完全分开的
 * 一组 TYPE。判据只有一条：TYPE 落在 MAINT_LOCK..MAINT_ACK 之间才是维护帧，
 * CTRL 解码器只在 TYPE=CTRL 时被调用，所以维护帧不可能被当成油门。
 *
 * 线格式规则（逐条都在文档 §6.4 有对应表）：
 *   - 维护帧只能单播：请求 src=0x0、dst=1..6；应答 src=1..6、dst=0x0。
 *     没有广播维护帧，全体节点先锁死是调用方（飞控）策略，不是线格式。
 *   - 只有被寻址的节点回 MAINT_ACK；没有独立的 ERR 帧，失败也是 ACK。
 *   - 多字节字段小端，与其余帧一致；CRC-16 覆盖 TYPE..PAYLOAD，高字节先发。
 *   - 载荷总长必须 <= ESCBUS_MAX_PAYLOAD（32）。DATA 的 22 字节块上限
 *     (ESCUPDATE_MAX_CHUNK_BYTES) 加 8 字节头是 30，留 2 字节余量。
 *
 * 本层只做“结构是否成立”：长度、node 范围、chunk_len 与 LEN 是否一致、
 * 状态码是否已知。token/nonce/UID 的内容判定属于会话语义（Task 2 的
 * escupdate_session_accept），不在编解码器里重复实现。
 */
#define ESCBUS_TYPE_MAINT_LOCK     0x08u
#define ESCBUS_TYPE_MAINT_HELLO    0x09u
#define ESCBUS_TYPE_MAINT_ENTER    0x0Au
#define ESCBUS_TYPE_MAINT_ERASE    0x0Bu
#define ESCBUS_TYPE_MAINT_DATA     0x0Cu
#define ESCBUS_TYPE_MAINT_VERIFY   0x0Du
#define ESCBUS_TYPE_MAINT_RUN      0x0Eu
#define ESCBUS_TYPE_MAINT_ABORT    0x0Fu
#define ESCBUS_TYPE_MAINT_EXIT     0x10u
#define ESCBUS_TYPE_MAINT_ACK      0x11u

#define ESCBUS_MAINT_FIRST_REQUEST ESCBUS_TYPE_MAINT_LOCK
#define ESCBUS_MAINT_LAST_REQUEST  ESCBUS_TYPE_MAINT_EXIT

/* 载荷长度。DATA 是唯一变长的：8 字节头 + chunk_len 字节。 */
#define ESCBUS_MAINT_LOCK_LEN       1u
#define ESCBUS_MAINT_HELLO_LEN      8u   /* node(1) uid(7) */
#define ESCBUS_MAINT_ENTER_LEN      10u  /* node(1) uid(7) nonce(2) */
#define ESCBUS_MAINT_ERASE_LEN      14u  /* token(2) len(2) crc32(4) origin(4) abi(2) */
#define ESCBUS_MAINT_DATA_HEADER_LEN 8u  /* token(2) sequence(2) offset(3) chunk_len(1) */
#define ESCBUS_MAINT_DATA_MAX_CHUNK 22u  /* 与 ESCUPDATE_MAX_CHUNK_BYTES 相同 */
#define ESCBUS_MAINT_DATA_MAX_LEN   (ESCBUS_MAINT_DATA_HEADER_LEN + ESCBUS_MAINT_DATA_MAX_CHUNK)
#define ESCBUS_MAINT_TOKEN_LEN      2u   /* VERIFY / RUN */
#define ESCBUS_MAINT_EMPTY_LEN      0u   /* ABORT / EXIT */
#define ESCBUS_MAINT_ACK_LEN        14u  /* request status node req_seq series token(2) uid(7) */

/*
 * ACK 状态码。0x00..0x03 是单调向上的成功阶梯，>= 0x10 一律是失败：
 * 任何把“收到 ACK”当成“已刷写”的判断都必须先看这一位。
 *
 *   ACCEPTED     请求已受理；不证明擦除/写入/提交已完成
 *   CRC_MATCHED  仅 VERIFY：整幅镜像 CRC 相符，但 manifest 提交未确认
 *   VERIFIED     仅 VERIFY：CRC 相符且已提交的 manifest 回读一致
 *   COMMITTED    仅 RUN：提交已确认，允许启动应用
 */
#define ESCBUS_MAINT_STATUS_ACCEPTED     0x00u
#define ESCBUS_MAINT_STATUS_CRC_MATCHED  0x01u
#define ESCBUS_MAINT_STATUS_VERIFIED     0x02u
#define ESCBUS_MAINT_STATUS_COMMITTED    0x03u

#define ESCBUS_MAINT_ERR_KIND      0x10u  /* 未知请求 TYPE */
#define ESCBUS_MAINT_ERR_NODE      0x11u  /* dst / 载荷 node 与本机不符 */
#define ESCBUS_MAINT_ERR_UID       0x12u  /* UID 不匹配 */
#define ESCBUS_MAINT_ERR_STATE     0x13u  /* 当前状态不允许 */
#define ESCBUS_MAINT_ERR_NONCE     0x14u  /* nonce 为 0 或重复 */
#define ESCBUS_MAINT_ERR_TOKEN     0x15u  /* 会话 token 缺失/不符 */
#define ESCBUS_MAINT_ERR_SEQUENCE  0x16u  /* 块序号重复或跳号 */
#define ESCBUS_MAINT_ERR_OFFSET    0x17u  /* offset 不是下一个连续偏移 */
#define ESCBUS_MAINT_ERR_LENGTH    0x18u  /* 载荷长度或 chunk_len 非法 */
#define ESCBUS_MAINT_ERR_RANGE     0x19u  /* offset/chunk 超出应用区 */
#define ESCBUS_MAINT_ERR_CRC       0x1Au  /* VERIFY 时镜像 CRC 不符 */
#define ESCBUS_MAINT_ERR_MANIFEST  0x1Bu  /* manifest 非法或回读不符 */
#define ESCBUS_MAINT_ERR_DECLARATION 0x1Cu /* ERASE 的 origin/image ABI 与本地不符 */
#define ESCBUS_MAINT_ERR_IO        0x1Du  /* 持久化回调失败/缺失，与状态无关 */

#define ESCBUS_MAINT_STATUS_FAILURE_FLAG 0x10u

/*
 * 每个操作只接受它自己的成功状态，其余一律算“还没有成功”：
 *
 *   MAINT_VERIFY -> VERIFIED    （CRC_MATCHED 只是 CRC 相符，不是成功）
 *   MAINT_RUN    -> COMMITTED
 *   其它请求     -> ACCEPTED
 *
 * 这条规则把“收到 ACK”和“操作完成”分开：VERIFY 收到 CRC_MATCHED、RUN 收到
 * VERIFIED，都必须继续等待或中止，不能当成完成。
 */
uint8_t escbus_maint_status_is_success_for(uint8_t request, uint8_t status);

/* 1 = 维护帧 TYPE（请求或 ACK）。 */
uint8_t escbus_maint_is_type(uint8_t type);

/* 1 = 维护请求 TYPE（MAINT_LOCK..MAINT_EXIT，不含 ACK）。 */
uint8_t escbus_maint_is_request(uint8_t type);

/* 1 = 该状态码是失败（bit4 置位）。 */
uint8_t escbus_maint_status_is_failure(uint8_t status);

/* 1 = 已知状态码。未知状态码一律整帧拒绝，不按“小于 0x10 即成功”猜。 */
uint8_t escbus_maint_status_known(uint8_t status);

/*
 * 1 = 这条维护请求是发给本机的。规则同时定死三件事，缺一不可：
 *   - TYPE 是维护请求（MAINT_LOCK..MAINT_EXIT，不含 ACK）
 *   - src 是飞控（0x0）；节点之间、节点到飞控都不发请求
 *   - dst 是本机单播地址；**广播不是维护请求**，全体先锁死是飞控侧逐个
 *     单播 LOCK 并收齐 ACK 的策略，线格式不能表达成一条广播
 * self_addr 必须是 1..6；飞控侧（0）不接受维护请求。
 */
uint8_t escbus_maint_request_for_me(uint8_t type, uint8_t src, uint8_t dst,
                                    uint8_t self_addr);

/* LOCK：node 必须 1..6。 */
uint8_t escbus_maint_decode_lock(const uint8_t *payload, uint8_t len, uint8_t *node);

/* HELLO：node 1..6 + uid[7]，UID 全 0 视为非法（不可能对应任何设备）。 */
typedef struct escbus_maint_hello {
    uint8_t node;
    uint8_t uid[7];
} escbus_maint_hello_t;
uint8_t escbus_maint_decode_hello(const uint8_t *payload, uint8_t len,
                                  escbus_maint_hello_t *out);

/* ENTER：node + uid + nonce。nonce 为 0 由会话语义拒绝，不在解码器里。 */
typedef struct escbus_maint_enter {
    uint8_t  node;
    uint8_t  uid[7];
    uint16_t nonce;
} escbus_maint_enter_t;
uint8_t escbus_maint_decode_enter(const uint8_t *payload, uint8_t len,
                                  escbus_maint_enter_t *out);

/*
 * ERASE：期望镜像长度、期望镜像 CRC32、目标 origin 与 image ABI 是四个
 * 独立字段；载荷长度必须正好 14。语义层把 CRC 放在 32 位 offset 字段里
 * 传递（Task 2），线格式上它就叫 image_crc32，绝不写成地址。
 */
typedef struct escbus_maint_erase {
    uint16_t token;
    uint16_t image_length;
    uint32_t image_crc32;
    uint32_t target_origin;
    uint16_t image_abi;
} escbus_maint_erase_t;
uint8_t escbus_maint_decode_erase(const uint8_t *payload, uint8_t len,
                                  escbus_maint_erase_t *out);

/*
 * DATA：token + 块序号 + 24 位应用区偏移 + 块长度 + 块数据。
 * 偏移是应用区内的偏移（0..ESCUPDATE_MAX_IMAGE_BYTES-1），不是绝对地址；
 * 3 字节足以覆盖 0..0xA600 的应用区。
 */
typedef struct escbus_maint_data {
    uint16_t token;
    uint16_t sequence;
    uint32_t offset;      /* 24 位，取自 3 个小端字节 */
    uint8_t  chunk_len;   /* 1..ESCBUS_MAINT_DATA_MAX_CHUNK */
    uint8_t  chunk[ESCBUS_MAINT_DATA_MAX_CHUNK];
} escbus_maint_data_t;
uint8_t escbus_maint_decode_data(const uint8_t *payload, uint8_t len,
                                 escbus_maint_data_t *out);

/* VERIFY / RUN：只有 token。 */
uint8_t escbus_maint_decode_token(const uint8_t *payload, uint8_t len,
                                  uint16_t *token);

/* ABORT / EXIT：长度为 0。 */
uint8_t escbus_maint_decode_empty(const uint8_t *payload, uint8_t len);

/*
 * ACK：节点对一条维护请求的唯一应答。token 只在 ENTER 成功时有效，uid 只在
 * HELLO/ENTER 成功时有效，其余场合必须为 0；这两条由会话层填写，解码器只
 * 原样取出，不做“是否该有值”的判断。
 */
typedef struct escbus_maint_ack {
    uint8_t  request;      /* 被应答的请求 TYPE */
    uint8_t  status;       /* 状态码 */
    uint8_t  node;         /* 应答节点地址 1..6，等于帧头 src */
    uint8_t  request_seq;  /* 被应答请求帧的 SEQ，原样回显 */
    uint8_t  series;       /* DATA：块序号低字节，其余为 0 */
    uint16_t token;        /* 见下：ENTER 签发的新 token / 会话请求回显 */
    uint8_t  uid[7];       /* HELLO/ENTER 成功的节点 UID，其余全 0 */
} escbus_maint_ack_t;

/*
 * ACK 与请求的对应关系（飞控侧必须逐项核对，缺一不可）：
 *   - ack.request     == 刚发出的请求 TYPE
 *   - ack.node        == 帧头 src == 该请求的帧头 dst
 *   - frame.dst       == 0x0（飞控）
 *   - ack.request_seq == 该请求帧的 SEQ（陈旧应答在这里被拒绝）
 *   - ack.series      == DATA 的块序号低字节；其余请求必须为 0
 * 只有 escbus_maint_status_is_success_for(request, status) 为 1 才代表该操作
 * 完成；VERIFY 的 CRC_MATCHED 只是进度，必须继续等终态应答。
 *
 * token 字段按请求类型填写：
 *   - ENTER 成功：节点**新签发**的非零会话 token。发送 ENTER 时无法预知它，
 *     飞控只能从这条应答里取。
 *   - ERASE/DATA/VERIFY/RUN 的有效应答：回显现有会话 token。
 *   - LOCK/HELLO/ABORT/EXIT：0。
 *   - ERR_TOKEN：0，并且永远不算成功。
 *
 * uid 字段只在 HELLO/ENTER 成功时携带节点 UID；其余应答必须全 0。
 * 编码器会拒绝违反上述组合的 ACK，避免运行期把错误组合发上线。
 */
uint8_t escbus_maint_decode_ack(const uint8_t *payload, uint8_t len,
                                escbus_maint_ack_t *out);

/* 编码一条 ACK。capacity 必须 >= ESCBUS_MAINT_ACK_LEN。 */
uint8_t escbus_maint_encode_ack(const escbus_maint_ack_t *ack,
                                uint8_t *out, uint8_t capacity);

/* --------------------------------------------------------------------------
 * 节点配发通道（PROV，文档 §6.5）
 *
 * 这一组 TYPE 回答一个问题：**这块板上电时还不知道自己是几号节点**。
 * 单镜像之后节点地址不再是编译期常量，而是存在 0xFFFA00 的 16 字节记录里
 * （见 esc_node_config.h）。没有记录时 local_node = 0，节点用地址 0x0E 上线，
 * 只能收广播的配发帧，不能收任何单播维护帧，也永远不启动应用。
 *
 * 线格式规则（逐条对应文档 §6.5）：
 *   - 三条请求都是从飞控到广播（src=0x0、dst=0x0F）。没有单播配发帧：
 *     节点此刻可能还没有地址，单播根本无处可发。
 *   - ANNOUNCE 与 ACK 从节点发往飞控（src=节点地址或 0x0E、dst=0x0）。
 *   - 一次发现可能有很多节点同时回答，所以 ANNOUNCE 必须错开：槽位由
 *     UID 与 DISCOVER 的 seed 做 CRC-16 得出（escbus_prov_slot），延迟是
 *     slot * slot_ms * 1000 + 1000 us。
 *   - UID 全 0 非法：它不可能对应任何设备，只会是未初始化数据。
 *   - 这些判据都是"结构是否成立"；谁该应答、应答什么状态属于节点侧策略。
 * -------------------------------------------------------------------------- */
#define ESCBUS_TYPE_PROV_DISCOVER   0x12u
#define ESCBUS_TYPE_PROV_ANNOUNCE   0x13u
#define ESCBUS_TYPE_PROV_IDENTIFY   0x14u
#define ESCBUS_TYPE_PROV_ASSIGN     0x15u
#define ESCBUS_TYPE_PROV_ACK        0x16u

#define ESCBUS_PROV_FIRST_REQUEST   ESCBUS_TYPE_PROV_DISCOVER
#define ESCBUS_PROV_LAST_REQUEST    ESCBUS_TYPE_PROV_ASSIGN

/* 载荷长度。固定的，没有变长帧。 */
#define ESCBUS_PROV_DISCOVER_LEN     4u   /* seed(2) slot_count(1) slot_ms(1) */
#define ESCBUS_PROV_ANNOUNCE_LEN     10u  /* uid(7) current_node(1) mode(1) rsv(1) */
#define ESCBUS_PROV_IDENTIFY_LEN     9u   /* uid(7) duration_100ms(1) rsv(1) */
#define ESCBUS_PROV_ASSIGN_LEN       9u   /* uid(7) new_node(1) rsv(1) */
#define ESCBUS_PROV_ACK_LEN          11u  /* request(1) status(1) seq(1) uid(7) assigned(1) */

/* 范围。与生成器 tools/escbus/gen_vectors.py 同值，两侧都用向量断言。 */
#define ESCBUS_PROV_SLOT_MIN         1u
#define ESCBUS_PROV_SLOT_MAX         32u
#define ESCBUS_PROV_SLOT_MS_MIN      1u
#define ESCBUS_PROV_SLOT_MS_MAX      20u
#define ESCBUS_PROV_DURATION_MIN     1u
#define ESCBUS_PROV_DURATION_MAX     50u   /* 50 x 100 ms = 5 s */
#define ESCBUS_PROV_UID_LEN          7u

/* 节点当前跑的是哪一版（ANNOUNCE.mode）。 */
#define ESCBUS_PROV_MODE_BOOTLOADER  1u
#define ESCBUS_PROV_MODE_BOOTAPP     2u

/* ACK.status。与维护通道的 0x10 失败位无关：这是独立的一组小整数。 */
#define ESCBUS_PROV_STATUS_OK        0u
#define ESCBUS_PROV_ERR_ARG          1u
#define ESCBUS_PROV_ERR_STATE        2u
#define ESCBUS_PROV_ERR_FLASH        3u

/* 1 = PROV TYPE（DISCOVER..ACK）。 */
uint8_t escbus_prov_is_type(uint8_t type);

/* 1 = PROV 请求 TYPE（DISCOVER..ASSIGN，不含 ACK）。 */
uint8_t escbus_prov_is_request(uint8_t type);

/* 1 = 已知的 ACK.status。未知状态码整帧拒绝，不按大小猜。 */
uint8_t escbus_prov_status_known(uint8_t status);

/* DISCOVER 请求：seed + 槽位数 + 每槽毫秒数。 */
typedef struct escbus_prov_discover {
    uint16_t seed;
    uint8_t  slot_count;   /* 1..ESCBUS_PROV_SLOT_MAX */
    uint8_t  slot_ms;      /* 1..ESCBUS_PROV_SLOT_MS_MAX */
} escbus_prov_discover_t;
uint8_t escbus_prov_decode_discover(const uint8_t *payload, uint8_t len,
                                    escbus_prov_discover_t *out);

/* IDENTIFY 请求：目标 UID + 闪烁时长（100 ms 单位）。 */
typedef struct escbus_prov_identify {
    uint8_t uid[ESCBUS_PROV_UID_LEN];
    uint8_t duration_100ms;   /* 1..ESCBUS_PROV_DURATION_MAX */
} escbus_prov_identify_t;
uint8_t escbus_prov_decode_identify(const uint8_t *payload, uint8_t len,
                                    escbus_prov_identify_t *out);

/* ASSIGN 请求：目标 UID + 新节点地址 1..6。 */
typedef struct escbus_prov_assign {
    uint8_t uid[ESCBUS_PROV_UID_LEN];
    uint8_t new_node;   /* 1..6 */
} escbus_prov_assign_t;
uint8_t escbus_prov_decode_assign(const uint8_t *payload, uint8_t len,
                                  escbus_prov_assign_t *out);

/* ANNOUNCE：本机 UID、当前地址（0 或 1..6）、模式（1=Bootloader，2=BootApp）。 */
typedef struct escbus_prov_announce {
    uint8_t uid[ESCBUS_PROV_UID_LEN];
    uint8_t current_node;   /* 0 或 1..6 */
    uint8_t mode;           /* ESCBUS_PROV_MODE_* */
} escbus_prov_announce_t;
uint8_t escbus_prov_decode_announce(const uint8_t *payload, uint8_t len,
                                    escbus_prov_announce_t *out);

/* 编码 ANNOUNCE 载荷。capacity 必须 >= ESCBUS_PROV_ANNOUNCE_LEN。 */
uint8_t escbus_prov_encode_announce(const escbus_prov_announce_t *announce,
                                    uint8_t *out, uint8_t capacity);

/* ACK：被应答的请求 TYPE、状态、请求 SEQ、UID、结果地址（0 或 1..6）。 */
typedef struct escbus_prov_ack {
    uint8_t request;         /* ESCBUS_TYPE_PROV_IDENTIFY 或 _ASSIGN */
    uint8_t status;
    uint8_t request_seq;
    uint8_t uid[ESCBUS_PROV_UID_LEN];
    uint8_t assigned_node;   /* 0 或 1..6 */
} escbus_prov_ack_t;
uint8_t escbus_prov_decode_ack(const uint8_t *payload, uint8_t len,
                               escbus_prov_ack_t *out);

/* 编码 ACK 载荷。capacity 必须 >= ESCBUS_PROV_ACK_LEN。 */
uint8_t escbus_prov_encode_ack(const escbus_prov_ack_t *ack,
                               uint8_t *out, uint8_t capacity);

/*
 * 槽位编号（文档 §6.5）：把 UID 与 seed 拼成 9 字节
 * （uid[0..6]、seed 低字节、seed 高字节），取 CRC-16/CCITT-FALSE 后对
 * slot_count 取模。同一个 seed 下同一批节点得到不同的槽位，且每个节点每次
 * 算出的结果都一样，所以重发 DISCOVER 不会改变顺序。slot_count 为 0 时返回
 * 0，调用方必须先用解码器拒掉这种请求。
 */
uint8_t escbus_prov_slot(const uint8_t uid[ESCBUS_PROV_UID_LEN], uint16_t seed,
                         uint8_t slot_count);

/*
 * ANNOUNCE 的延迟（微秒）：slot * slot_ms * 1000 + 1000。
 * 最大值 32*20*1000+1000 = 641000 us，在 uint32 内。
 */
uint32_t escbus_prov_announce_delay_us(const uint8_t uid[ESCBUS_PROV_UID_LEN],
                                       uint16_t seed, uint8_t slot_count,
                                       uint8_t slot_ms);

/* ---- CRC ---- */

/* CRC-16/CCITT-FALSE：poly 0x1021，init 0xFFFF，不反射，无 xorout。 */
uint16_t escbus_crc16(const uint8_t *buf, uint8_t len);

#endif /* ESCBUS_H */
