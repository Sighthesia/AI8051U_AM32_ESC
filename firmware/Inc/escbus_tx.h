/*
 * escbus_tx.h
 *
 * ESC Bus v1 发送端：TEL 帧的组装与发送。
 *
 * 发送用 UART1 的 TX DMA（UR1T_DMA），不是主环逐字节写 SBUF：
 *   22 字节 = 484 us（8-O-1）。硬件按 22 us/字节整帧移出，CPU 零参与，
 *   也不产生每字节一次的中断，所以换相比较器中断不会被随机插入。
 *
 *   旧实现每 20 kHz tick 只写一个字节，一帧要 1.1 ms —— 比 1 ms 超帧还长，
 *   连续两帧的回帧会在 B 线上重叠（实测 53.7 次 CRC 错/秒、108.6 个丢弃
 *   poll/秒）。DMA 把整帧压到 484 us，这个重叠就不存在了。
 *
 * DMA 读的是**内部扩展数据区**（手册 10.2.12：01:0000-01:FFFF，即 C251 的
 * xdata 段），而 DMA_UR1T_TXA 只有 16 位，装的是**段内偏移**。因此
 * escbusTx 必须声明成 xdata（`static escbus_tx_t xdata escbusTx;`），
 * (uint16_t)&buf 的低 16 位正好就是那个偏移。
 *
 * 实测反例：放成 edata 时 DMA 仍然发满 22 字节，但读的是 01:xxxx 那块没用过
 * 的空间，飞控侧只看到“本节点没有任何可解析帧，CRC 错为 0”。
 * DirectApp/tools/verify_direct_app.py 的 E-07 在每个归档镜像的 .map 上复核。
 *
 * 约束（文档 §9.3）：TEL 只能在被 CTRL.poll 选中时发送，否则会和别的
 * 节点撞在 B 线上。发送由接收层在 poll 匹配时启动。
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
    uint8_t buf[ESCBUS_TEL_FRAME_LEN];  /* DMA 源缓冲，必须留在 EDATA */
    uint8_t len;
    uint8_t pos;            /* 纯时序模型的进度；DMA 路径不用它 */
    uint8_t active;         /* 1 = 正在发送 */
    uint8_t seq;            /* 本节点 TEL 序号，每帧自增 */
    uint8_t done_count_hi;  /* 已发完帧数的高字节（诊断用，避免 8 位回绕）*/
    uint8_t done_count_lo;
    uint8_t wait_ticks;     /* 本次传输已经等了多少个主环 tick */
    uint8_t stalled;        /* 传输超时次数：DMA 没跑起来或 UART 被卡住 */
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
 * 硬件路径（DMA）。宿主机构建不提供这三个函数，测试只用 escbus_tx_next()。
 */
#ifndef ESCBUS_HOST_TEST
/*
 * 一次性配置 UR1T_DMA：源地址 = tx->buf，长度 = 一帧，不开中断（主环轮询
 * STA）。必须在 UART1_Init() 之后调用。
 */
void escbus_tx_dma_init(escbus_tx_t *tx);

/*
 * 启动一帧。tx->buf 必须已由 escbus_build_tel() 填好。
 * 返回 1 = 已启动；0 = 上一帧还在发。
 */
uint8_t escbus_tx_start(escbus_tx_t *tx);

/*
 * 主环调用：收尾已完成的传输。
 * 返回 1 = 本次调用结束了一帧。传输超过 ESCBUS_TX_STALL_TICKS 仍未完成，
 * 则认为 DMA 没跑起来（UART 被别的代码占用、地址错了），清掉 active 并计
 * 一次 stalled —— 否则一个卡住的 active 会永久压住后续 poll。
 */
uint8_t escbus_tx_service(escbus_tx_t *tx);

/* 3 ms 上限：22 字节在 500 kbaud 8-O-1 下是 484 us，留 6 倍余量。 */
#define ESCBUS_TX_STALL_TICKS  60u
#endif

#endif /* ESC_BUS_ENABLED */

#endif /* ESCBUS_TX_H */
