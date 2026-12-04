/*
 * escbus_tx.h
 *
 * ESC Bus v1 发送端：TEL 帧的组装与分段发送。
 *
 * 为什么分段而不是一次发完：
 *   当前帧格式下 22 字节 = 484 us（8-O-1），8N1 下 440 us。主环周期只有
 *   50 us，任何"等 UART 发完"的写法都会吃掉 9~10 个主环周期，换相必然
 *   被拖。所以 TX 走"每次主环 tick 只写一个字节，写满就返回"的模型：
 *
 *     - 每个 tick 的发送开销 = 1 次 SBUF 写 + 1 次标志检查（约 20 条指令）
 *     - TI 中断不用于推进，只用于清 TI；推进由主环 tick 做
 *     - 一帧 22 字节分散在 22 个 tick（1.1 ms）里发完
 *
 * 用户已确认对回传延迟不敏感，1.1 ms 的跨度完全可以接受；换来的是主环
 * 每个 tick 的抖动上界从 484 us 降到约 0.5 us。
 *
 * 为什么不用 TX 中断推进：
 *   中断每 22 us 进一次，40 MHz 下每次进出约 0.5 us，占 2.3% CPU，本身
 *   不贵；但它会随机插在换相比较器中断之间，给换相时刻引入抖动。
 *   主环推进没有这个问题——发送点固定在 tick 的同一个位置。
 *
 * 约束（文档 §9.3）：TEL 只能在被 CTRL.poll 选中时发送，否则会和别的
 * 节点撞在 B 线上。escbusTxStart() 由接收层在 poll 匹配时调用。
 */

#ifndef ESCBUS_TX_H
#define ESCBUS_TX_H

#ifdef ESCBUS_HOST_TEST
/* 宿主机测试：不拉 8051 头文件，也不碰 SBUF/TI。
 * escbus_tx_tick() 在宿主构建里没有意义（没有真实 UART），
 * 测试只用纯时序的 escbus_tx_next()。 */
#include <stdint.h>
#ifndef ESC_BUS_ENABLED
#define ESC_BUS_ENABLED 1
#endif
#else
#include "mcu.h"
#include "targets.h"
#endif
#include "escbus.h"

#if ESC_BUS_ENABLED

/* TEL 载荷长度与帧长（文档 §3.2 / §4.3） */
#define ESCBUS_TEL_PAYLOAD_LEN  14u
#define ESCBUS_TEL_FRAME_LEN    (ESCBUS_HEADER_LEN + ESCBUS_TEL_PAYLOAD_LEN + ESCBUS_CRC_LEN)

/* TEL.status 位（文档 §4.3） */
#define ESCBUS_ST_OVER_TEMP     0x0001u
#define ESCBUS_ST_LOW_VOLTAGE   0x0002u
#define ESCBUS_ST_STALL         0x0004u
#define ESCBUS_ST_DESYNC        0x0008u
#define ESCBUS_ST_OVERCURRENT   0x0010u
#define ESCBUS_ST_DRIVER_FAULT  0x0020u
#define ESCBUS_ST_COMM_TIMEOUT  0x0040u
#define ESCBUS_ST_BAD_CRC       0x0080u
#define ESCBUS_ST_PARAM_DIRTY   0x0100u

/* TEL.state 取值（文档 §4.3） */
#define ESCBUS_STATE_IDLE       0u
#define ESCBUS_STATE_ARMED      1u
#define ESCBUS_STATE_RUNNING    2u
#define ESCBUS_STATE_BRAKING    3u
#define ESCBUS_STATE_FAULT      4u
#define ESCBUS_STATE_SINE_START 5u

/*
 * 遥测快照。由 escbus_app.c 从既有全局量填充——协议层不认识 AM32 的
 * 任何全局变量，这样测试能手工构造任意快照。
 */
typedef struct escbus_tel {
    uint16_t status;        /* ESCBUS_ST_* 位图 */
    uint8_t  state;         /* ESCBUS_STATE_* */
    uint16_t erpm;          /* 电转速 / 100 */
    uint16_t current;       /* 电流 / 10 mA */
    uint16_t voltage;       /* 电压 / 10 mV */
    int8_t   temp;          /* °C */
    uint8_t  duty;          /* 0..255 */
    uint16_t consumed;      /* mAh */
    uint8_t  last_seq;      /* 最后一个 CTRL 的 SEQ */
} escbus_tel_t;

typedef struct escbus_tx {
    uint8_t buf[ESCBUS_TEL_FRAME_LEN];
    uint8_t len;
    uint8_t pos;            /* 下一个要写入 SBUF 的下标 */
    uint8_t active;         /* 1 = 正在发送 */
    uint8_t seq;            /* 本节点 TEL 序号，每帧自增 */
    uint8_t done_count_hi;  /* 已发完帧数的高字节（诊断用，避免 8 位回绕）*/
    uint8_t done_count_lo;
} escbus_tx_t;

/* 复位发送器。在上电初始化时调用一次。 */
void escbus_tx_reset(escbus_tx_t *tx);

/* 把快照编码成 TEL 载荷（不含帧头/CRC）。返回 1 = 成功。 */
uint8_t escbus_encode_tel(const escbus_tel_t *tel, uint8_t *payload);

/*
 * 组装完整 TEL 帧到 tx->buf。src = 本节点地址，dst = 飞控。
 * 返回帧长；0 = 参数非法（地址越界）。
 *
 * 注意 seq 由调用方给（通常是 sent_seq，即刚收到的 CTRL 的 SEQ），
 * 而不是 tx->seq：文档 §4.3 要求 last_seq 反映收到的 CTRL，飞控靠它判活。
 */
uint8_t escbus_build_tel(escbus_tx_t *tx, const escbus_tel_t *tel,
                         uint8_t src, uint8_t ctrl_seq);

/* 是否有帧正在发送。 */
uint8_t escbus_tx_busy(const escbus_tx_t *tx);

/*
 * 纯时序推进：每主环 tick 调一次。
 *
 * can_write = 1 表示 UART 此刻能接受下一个字节。返回 1 时 *out_byte 是要
 * 送进 SBUF 的字节；返回 0 表示本 tick 没东西可写。
 *
 * 单独抽出来是为了能在宿主机上测分段发送的状态迁移——escbus_tx_tick()
 * 只多五行硬件操作，没必要为了测它去伪造 SBUF/TI。
 */
uint8_t escbus_tx_next(escbus_tx_t *tx, uint8_t can_write, uint8_t *out_byte);

/*
 * 硬件包装：查 TI、清 TI、写 SBUF。主环调用。
 *
 * 返回值 = 本 tick 是否真的写了一个字节。22 us 的字节时间对 50 us 的 tick，
 * 正常情况下每 tick 一个，一帧 22 字节 = 22 个 tick = 1.1 ms。
 *
 * 宿主机构建不提供这个函数（没有 SBUF/TI），测试只用 escbus_tx_next()。
 */
#ifndef ESCBUS_HOST_TEST
uint8_t escbus_tx_tick(escbus_tx_t *tx);

/*
 * 外部接收路径（P1.6）的推进：字节完成标志由 UART ISR 提供。
 * 中断里只置标志、不写 SBUF，发送点仍固定在 20 kHz tick 上。
 */
uint8_t escbus_tx_tick_ready(escbus_tx_t *tx, uint8_t byte_ready);
#endif

#endif /* ESC_BUS_ENABLED */

#endif /* ESCBUS_TX_H */
