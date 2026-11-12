/*
 * escbus.h
 *
 * ESC Bus v1 的接收端实现，见 docs/ESC_BUS_PROTOCOL.md。
 *
 * 本文件只做三件事：把字节流切回帧、校验、把 CTRL 帧解码成油门与状态。
 * 它不碰硬件、不碰 UART、不碰电机——这样同一份代码能在 Keil C251 和
 * 宿主机 gcc 上各编译一次，测试才能真正跑到产品代码。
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

/* ---- CRC ---- */

/* CRC-16/CCITT-FALSE：poly 0x1021，init 0xFFFF，不反射，无 xorout。 */
uint16_t escbus_crc16(const uint8_t *buf, uint8_t len);

#endif /* ESCBUS_H */
