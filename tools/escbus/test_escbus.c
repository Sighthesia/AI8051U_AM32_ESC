/*
 * test_escbus.c
 *
 * 宿主机单元测试。编译的是 firmware/Src/escbus.c 本身，不是副本——
 * 这样测试能真正覆盖产品代码，而不是一个看起来像它的东西。
 *
 * 权威字节来自 tools/escbus/gen_vectors.py 的输出，与
 * docs/ESC_BUS_PROTOCOL.md §10.2 逐字节相同。三者任何一个变了另外两个
 * 会立刻报错：
 *
 *   gen_vectors.py  -> 文档表格（check_sync.py 断言）
 *   gen_vectors.py  -> 本文件（下面的期望字节）
 *   escbus.c        -> 本文件（被测代码）
 *
 * 用法：
 *   cd firmware && make -f ../tools/escbus/Makefile test
 *   或直接： python3 tools/escbus/run_host_tests.py
 */

#include <stdio.h>
#include <string.h>

#include "escbus.h"
#include "escbus_tx.h"
/* 由 tools/escbus/gen_vectors.py --emit-c 生成，run_host_tests.py 负责生成。
 * 不在这里手写字节：两侧测试都拿同一份生成器输出，才叫跨实现测试。 */
#include "escbus_generated_vectors.h"

static int failures;
static int checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        failures++;
        printf("FAIL  %s\n", what);
    }
}

static void eq_int(long got, long want, const char *what)
{
    checks++;
    if (got != want) {
        failures++;
        printf("FAIL  %s (got %ld, want %ld)\n", what, got, want);
    }
}

/* --------------------------------------------------------------------------
 * 权威帧。与 docs/ESC_BUS_PROTOCOL.md §10.2 的表格逐字节一致。
 * -------------------------------------------------------------------------- */

/* CTRL 50% node3, ARM, poll=3 */
static const uint8_t V_CTRL[] = {
    0xB5, 0xEB, 0x41, 0x0F, 0x10, 0x08,
    0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x01, 0x03,
    0xBB, 0xE4
};

/* CTRL disarmed */
static const uint8_t V_CTRL_DISARM[] = {
    0xB5, 0xEB, 0x41, 0x0F, 0x11, 0x08,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x03, 0xD3
};

/* TEL nominal node3 (源 = 3，节点 3 应当因回环规则丢弃它) */
static const uint8_t V_TEL[] = {
    0xB5, 0xEB, 0x42, 0x30, 0x20, 0x0E,
    0x00, 0x00, 0x10, 0x39, 0x30, 0x7E, 0x04, 0x90,
    0x06, 0x2A, 0x78, 0x00, 0x00, 0x10,
    0x99, 0x3A
};

/* PARAM_REQ read motor_kv (dst = 3) */
static const uint8_t V_PARAM_REQ[] = {
    0xB5, 0xEB, 0x43, 0x03, 0x30, 0x05,
    0x00, 0x02, 0x00, 0x00, 0x00,
    0x55, 0x7E
};

/* NODE_CMD set address 4 (广播) */
static const uint8_t V_NODE_CMD[] = {
    0xB5, 0xEB, 0x45, 0x0F, 0x40, 0x04,
    0x01, 0x04, 0x00, 0x00,
    0x4C, 0xDB
};

/* --------------------------------------------------------------------------
 * 把一段字节喂进状态机，返回 OK 的那一帧的份数。
 * -------------------------------------------------------------------------- */
static int feed_all(escbus_rx_t *rx, const uint8_t *data, int len,
                    uint8_t self_addr, escbus_frame_t *out)
{
    int i;
    int got = 0;
    escbus_frame_t frame;

    for (i = 0; i < len; i++) {
        if (escbus_feed(rx, data[i], &frame, self_addr) == ESCBUS_OK) {
            if (out != NULL) {
                *out = frame;
            }
            got++;
        }
    }
    return got;
}

/* --------------------------------------------------------------------------
 * CRC
 * -------------------------------------------------------------------------- */
static void test_crc(void)
{
    static const uint8_t v1[] = "123456789";
    static const uint8_t v2[] = { 0, 1, 2, 3, 4, 5, 6, 7 };

    /* 文档 §10.1 的两个向量 */
    eq_int(escbus_crc16(v1, 9), 0x29B1, "crc16('123456789') == 0x29B1");
    eq_int(escbus_crc16(v2, 8), 0x178D, "crc16(00..07) == 0x178D");

    /* 空输入必须返回初值，否则分段续算会出错 */
    eq_int(escbus_crc16(v2, 0), 0xFFFF, "crc16(len 0) == 0xFFFF");
}

/* --------------------------------------------------------------------------
 * 逐帧接收
 * -------------------------------------------------------------------------- */
static void test_ctrl_frame(void)
{
    escbus_rx_t rx;
    escbus_frame_t frame;
    escbus_ctrl_t ctrl;
    int got;

    escbus_rx_reset(&rx);
    got = feed_all(&rx, V_CTRL, sizeof(V_CTRL), 3, &frame);
    eq_int(got, 1, "CTRL 收到 1 帧");
    eq_int(frame.type, ESCBUS_TYPE_CTRL, "CTRL type");
    eq_int(frame.src, ESCBUS_ADDR_FC, "CTRL src == FC");
    eq_int(frame.dst, ESCBUS_ADDR_BROADCAST, "CTRL dst == broadcast");
    eq_int(frame.seq, 0x10, "CTRL seq");
    eq_int(frame.len, 8, "CTRL len");

    ok(escbus_decode_ctrl(frame.payload, frame.len, &ctrl) == 1, "decode_ctrl 成功");
    eq_int(ctrl.thr[0], 0, "slot 1 throttle");
    eq_int(ctrl.thr[1], 0, "slot 2 throttle");
    eq_int(ctrl.thr[2], 128, "slot 3 throttle = 128");
    eq_int(ctrl.thr[3], 0, "slot 4 throttle");
    eq_int(ctrl.flags, 0x01, "flags = ARM");
    eq_int(ctrl.armed, 1, "armed");
    eq_int(ctrl.brake, 0, "not braking");
    eq_int(ctrl.reverse, 0, "not reversed");
    eq_int(ctrl.poll, 3, "poll == node 3");

    /* 节点 3 拿到的油门是 128，其它节点是 0 */
    ok(escbus_ctrl_for_node(&ctrl, 3) == 1, "for_node(3) 成功");
    eq_int(ctrl.throttle, 128, "node3 throttle");
    ok(escbus_ctrl_for_node(&ctrl, 1) == 1, "for_node(1) 成功");
    eq_int(ctrl.throttle, 0, "node1 throttle");

    /* 越界地址必须拒绝，且不写 throttle */
    ctrl.throttle = 0xAA;
    eq_int(escbus_ctrl_for_node(&ctrl, 0), 0, "for_node(0) 拒绝");
    eq_int(ctrl.throttle, 0, "for_node(0) 清零 throttle");
    eq_int(escbus_ctrl_for_node(&ctrl, 7), 0, "for_node(7) 拒绝");
}

static void test_ctrl_disarm(void)
{
    escbus_rx_t rx;
    escbus_frame_t frame;
    escbus_ctrl_t ctrl;

    escbus_rx_reset(&rx);
    eq_int(feed_all(&rx, V_CTRL_DISARM, sizeof(V_CTRL_DISARM), 3, &frame), 1,
           "CTRL disarmed 收到 1 帧");
    ok(escbus_decode_ctrl(frame.payload, frame.len, &ctrl) == 1, "disarmed decode");
    eq_int(ctrl.armed, 0, "disarmed: armed == 0");
    eq_int(ctrl.poll, 0, "disarmed: poll == 0");
    eq_int(ctrl.thr[2], 0, "disarmed: 所有槽位为 0");
}

/* --------------------------------------------------------------------------
 * 油门量化：与文档 §4.2 的表逐项对齐
 * -------------------------------------------------------------------------- */
static void test_throttle(void)
{
    eq_int(escbus_throttle_to_us(0),   1000, "byte 0   -> 1000 us");
    eq_int(escbus_throttle_to_us(26),  1101, "byte 26  -> 1101 us");
    eq_int(escbus_throttle_to_us(64),  1250, "byte 64  -> 1250 us");
    eq_int(escbus_throttle_to_us(128), 1501, "byte 128 -> 1501 us");
    eq_int(escbus_throttle_to_us(191), 1749, "byte 191 -> 1749 us");
    eq_int(escbus_throttle_to_us(255), 2000, "byte 255 -> 2000 us");

    /* 单调性：byte 增大不能导致 us 减小 */
    {
        int b;
        int prev = 0;
        int mono = 1;
        for (b = 0; b <= 255; b++) {
            int us = escbus_throttle_to_us((uint8_t)b);
            if (b > 0 && us < prev) {
                mono = 0;
            }
            prev = us;
        }
        ok(mono, "throttle 映射单调不减");
    }
}

/* --------------------------------------------------------------------------
 * 回环丢弃：R30 把 A/B 桥起来，节点会收到自己发的帧（文档 §2.3）
 * -------------------------------------------------------------------------- */
static void test_self_loopback(void)
{
    escbus_rx_t rx;
    escbus_frame_t frame;
    int got;

    /* 节点 3 收到 TEL，而 TEL 的 src 就是 3：必须丢弃 */
    escbus_rx_reset(&rx);
    got = feed_all(&rx, V_TEL, sizeof(V_TEL), 3, &frame);
    eq_int(got, 0, "src==self 的帧不被接受");
    eq_int(rx.frames_self, 1, "计入 frames_self");
    eq_int(rx.frames_ok, 0, "不计入 frames_ok");
    eq_int(rx.frames_bad_crc, 0, "不计入 frames_bad_crc（不是错误）");

    /* 同一个 TEL 帧，节点 1 收到则应当丢弃（dst 是 FC，不是广播也不是 1） */
    escbus_rx_reset(&rx);
    got = feed_all(&rx, V_TEL, sizeof(V_TEL), 1, &frame);
    eq_int(got, 0, "dst 不匹配的帧不被接受");
    eq_int(rx.frames_self, 0, "dst 不匹配不计入 frames_self");

    /* 节点 3 收到 dst=3 的 PARAM_REQ：应当接受 */
    escbus_rx_reset(&rx);
    got = feed_all(&rx, V_PARAM_REQ, sizeof(V_PARAM_REQ), 3, &frame);
    eq_int(got, 1, "dst==self 的帧被接受");
    eq_int(frame.type, ESCBUS_TYPE_PARAM_REQ, "PARAM_REQ type");
    eq_int(frame.src, ESCBUS_ADDR_FC, "PARAM_REQ src");
}

/* --------------------------------------------------------------------------
 * 广播
 * -------------------------------------------------------------------------- */
static void test_broadcast(void)
{
    escbus_rx_t rx;
    escbus_frame_t frame;
    uint8_t addr;

    for (addr = 1; addr <= 6; addr++) {
        escbus_rx_reset(&rx);
        eq_int(feed_all(&rx, V_NODE_CMD, sizeof(V_NODE_CMD), addr, &frame), 1,
               "NODE_CMD 广播被所有节点接受");
    }

    /*
     * 飞控地址 0 必须丢弃自己发的 CTRL：R30 把 A/B 桥起来，飞控会收到
     * 自己的广播。这不是“接收端拒绝广播”，而是回环规则优先于广播规则
     * （文档 §3.3 的检查顺序：src 判定在 dst 判定之前）。
     *
     * 这条一开始被写成“飞控应当接受广播”，测试报错；错的是断言，不是代码。
     */
    escbus_rx_reset(&rx);
    eq_int(feed_all(&rx, V_CTRL, sizeof(V_CTRL), ESCBUS_ADDR_FC, &frame), 0,
           "飞控丢弃自己广播的 CTRL（R30 回环）");
    eq_int(rx.frames_self, 1, "飞控侧的 frames_self 计数");

    /* 飞控收到电调发来的帧（src=3, dst=0）则必须接受。 */
    {
        uint8_t f[sizeof(V_TEL)];
        uint16_t crc;
        memcpy(f, V_TEL, sizeof(V_TEL));
        /* 把 dst 从 FC 保留、src 保持 3；重算 CRC 后应当被飞控接受 */
        crc = escbus_crc16(&f[2], 4 + 14);
        f[sizeof(f) - 2] = (uint8_t)(crc >> 8);
        f[sizeof(f) - 1] = (uint8_t)(crc & 0xFF);
        escbus_rx_reset(&rx);
        eq_int(feed_all(&rx, f, sizeof(f), ESCBUS_ADDR_FC, &frame), 1,
               "飞控接受电调的 TEL（src=3, dst=0）");
        eq_int(frame.type, ESCBUS_TYPE_TEL, "TEL type");
    }
}

/* --------------------------------------------------------------------------
 * 坏帧
 * -------------------------------------------------------------------------- */
static void test_bad_crc(void)
{
    escbus_rx_t rx;
    escbus_frame_t frame;
    uint8_t broken[sizeof(V_CTRL)];
    int got;

    memcpy(broken, V_CTRL, sizeof(V_CTRL));
    broken[sizeof(V_CTRL) - 1] ^= 0xFF;   /* 破坏 CRC 低字节 */

    escbus_rx_reset(&rx);
    got = feed_all(&rx, broken, sizeof(broken), 3, &frame);
    eq_int(got, 0, "CRC 错 -> 不接受");
    eq_int(rx.frames_bad_crc, 1, "计入 frames_bad_crc");
    eq_int(rx.frames_ok, 0, "不计入 frames_ok");
}

static void test_bad_length(void)
{
    escbus_rx_t rx;
    escbus_frame_t frame;
    static const uint8_t bad[] = { 0xB5, 0xEB, 0x41, 0x0F, 0x10, 0xFF };
    int got;

    escbus_rx_reset(&rx);
    got = feed_all(&rx, bad, sizeof(bad), 3, &frame);
    eq_int(got, 0, "LEN > 32 -> 不接受");
    eq_int(rx.frames_bad_length, 1, "计入 frames_bad_length");

    /* 关键：不能按 LEN=255 等下去。喂一个完整有效帧应当立刻被接受。 */
    eq_int(feed_all(&rx, V_CTRL, sizeof(V_CTRL), 3, &frame), 1,
           "坏 LEN 之后仍能同步到下一帧");
}

static void test_resync(void)
{
    escbus_rx_t rx;
    escbus_frame_t frame;
    /* 噪声里嵌一个完整的 0xB5 0xEB 头，然后才是真帧 */
    static const uint8_t noise[] = {
        0x00, 0x11, 0xB5, 0xEB, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xB5, 0xEB, 0x41, 0x0F, 0x10, 0x08,
        0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x01, 0x03,
        0xBB, 0xE4
    };

    escbus_rx_reset(&rx);
    eq_int(feed_all(&rx, noise, sizeof(noise), 3, &frame), 1,
           "假 SYNC + 坏 LEN 之后能重同步到真帧");
    eq_int(frame.type, ESCBUS_TYPE_CTRL, "重同步后的帧类型正确");
    eq_int(frame.seq, 0x10, "重同步后的 seq 正确");
}

static void test_bad_version(void)
{
    escbus_rx_t rx;
    escbus_frame_t frame;
    uint8_t broken[sizeof(V_CTRL)];
    int got;
    uint16_t crc;

    /* 把版本位改成 0，并重算 CRC，这样只有版本检查能拦住它 */
    memcpy(broken, V_CTRL, sizeof(V_CTRL));
    broken[2] = 0x01;                      /* version 0 | type CTRL */
    crc = escbus_crc16(&broken[2], 4 + 8);
    broken[sizeof(V_CTRL) - 2] = (uint8_t)(crc >> 8);
    broken[sizeof(V_CTRL) - 1] = (uint8_t)(crc & 0xFF);

    escbus_rx_reset(&rx);
    got = feed_all(&rx, broken, sizeof(broken), 3, &frame);
    eq_int(got, 0, "version != 1 -> 不接受");
    eq_int(rx.frames_ok, 0, "version 错不计入 frames_ok");
    eq_int(rx.frames_bad_crc, 0, "version 错不计入 frames_bad_crc");
}

/* --------------------------------------------------------------------------
 * 保留位
 * -------------------------------------------------------------------------- */
static void test_reserved_flags(void)
{
    escbus_ctrl_t ctrl;
    uint8_t payload[ESCBUS_CTRL_PAYLOAD_LEN];

    memset(payload, 0, sizeof(payload));
    payload[6] = 0x08;                     /* 保留位被置起 */
    eq_int(escbus_decode_ctrl(payload, ESCBUS_CTRL_PAYLOAD_LEN, &ctrl), 0,
           "保留位非 0 -> 整帧拒绝");

    payload[6] = 0x07;                     /* ARM|BRAKE|DIR_REV 都是合法的 */
    eq_int(escbus_decode_ctrl(payload, ESCBUS_CTRL_PAYLOAD_LEN, &ctrl), 1,
           "合法 flags 被接受");
    eq_int(ctrl.armed, 1, "ARM");
    eq_int(ctrl.brake, 1, "BRAKE");
    eq_int(ctrl.reverse, 1, "DIR_REV");

    /* 长度必须精确是 8 */
    eq_int(escbus_decode_ctrl(payload, 7, &ctrl), 0, "len 7 -> 拒绝");
    eq_int(escbus_decode_ctrl(payload, 9, &ctrl), 0, "len 9 -> 拒绝");
}

/* --------------------------------------------------------------------------
 * 预算：一次 poll 最多消费 8 字节
 * -------------------------------------------------------------------------- */
static void test_poll_budget(void)
{
    escbus_rx_t rx;
    escbus_frame_t frame;
    uint8_t got;
    uint8_t used;

    escbus_rx_reset(&rx);
    used = escbus_poll(&rx, V_CTRL, sizeof(V_CTRL), 3, &frame, &got);
    eq_int(used, ESCBUS_POLL_BUDGET, "poll 只消费 8 字节");
    eq_int(got, 0, "8 字节还凑不齐一帧");

    used = escbus_poll(&rx, V_CTRL + 8, sizeof(V_CTRL) - 8, 3, &frame, &got);
    eq_int(used, 8, "第二次消费剩余 8 字节");
    eq_int(got, 1, "第二次凑齐一帧");
    eq_int(frame.type, ESCBUS_TYPE_CTRL, "预算分割不影响帧内容");

    /* 喂比预算更长的缓冲，必须只消费 8 字节，剩下的留给下次 */
    escbus_rx_reset(&rx);
    used = escbus_poll(&rx, V_CTRL, sizeof(V_CTRL), 3, &frame, &got);
    eq_int(used, 8, "长缓冲也只消费 8 字节");
}

/* --------------------------------------------------------------------------
 * 连续多帧
 * -------------------------------------------------------------------------- */
static void test_back_to_back(void)
{
    escbus_rx_t rx;
    escbus_frame_t frame;
    uint8_t stream[sizeof(V_CTRL) * 2];
    int got;

    memcpy(stream, V_CTRL, sizeof(V_CTRL));
    memcpy(stream + sizeof(V_CTRL), V_CTRL_DISARM, sizeof(V_CTRL_DISARM));

    escbus_rx_reset(&rx);
    got = feed_all(&rx, stream, sizeof(stream), 3, &frame);
    eq_int(got, 2, "连续两帧都被接受");
    eq_int(rx.frames_ok, 2, "frames_ok == 2");
}

/* --------------------------------------------------------------------------
 * 所有类型的载荷长度都能被状态机正确处理（0 载荷边界）
 * -------------------------------------------------------------------------- */
static void test_zero_length(void)
{
    escbus_rx_t rx;
    escbus_frame_t frame;
    uint8_t f[8];
    uint16_t crc;
    int got;

    /* 手工构造一个 LEN=0 的帧：B5 EB <type> <node> <seq> 00 <crc16> */
    f[0] = 0xB5; f[1] = 0xEB;
    f[2] = 0x40 | ESCBUS_TYPE_NODE_ACK;
    f[3] = 0x04;                           /* src=0, dst=4 */
    f[4] = 0x00;
    f[5] = 0x00;
    crc = escbus_crc16(&f[2], 4);
    f[6] = (uint8_t)(crc >> 8);
    f[7] = (uint8_t)(crc & 0xFF);

    escbus_rx_reset(&rx);
    got = feed_all(&rx, f, sizeof(f), 4, &frame);
    eq_int(got, 1, "LEN=0 的帧被接受");
    eq_int(frame.len, 0, "LEN == 0");
    eq_int(frame.type, ESCBUS_TYPE_NODE_ACK, "type 正确");
}

/* --------------------------------------------------------------------------
 * TX：TEL 帧组装与分段发送（文档 §4.3 / §9.2）
 * -------------------------------------------------------------------------- */

/* 与文档 §10.2 的 "TEL nominal node3" 逐字节相同 */
static const uint8_t V_TEL_TX[] = {
    0xB5, 0xEB, 0x42, 0x30, 0x20, 0x0E,
    0x00, 0x00, 0x10, 0x39, 0x30, 0x7E, 0x04, 0x90,
    0x06, 0x2A, 0x78, 0x00, 0x00, 0x10,
    0x99, 0x3A
};

static void fill_nominal_tel(escbus_tel_t *tel)
{
    tel->status = 0x0000;
    tel->state = 0x10;
    tel->erpm = 12345;
    tel->current = 1150;
    tel->voltage = 1680;
    tel->temp = 42;
    tel->duty = 120;
    tel->consumed = 0;
    tel->last_seq = 0x10;
}

static void test_tel_encode(void)
{
    escbus_tx_t tx;
    escbus_tel_t tel;
    uint8_t frame[ESCBUS_TEL_FRAME_LEN];
    unsigned int i;
    int same = 1;

    escbus_tx_reset(&tx);
    fill_nominal_tel(&tel);

    /* seq 从 0 开始，所以头部的 seq 字节必须是 0x20？不——seq 字段是
     * tx.seq，权威向量的 0x20 是那个用例选的序号。这里先把 seq 设成 0x20
     * 再组帧，才能与向量逐字节比对。 */
    tx.seq = 0x20;

    eq_int(escbus_build_tel(&tx, &tel, 3, 0x10), ESCBUS_TEL_FRAME_LEN,
           "build_tel 返回 22");
    eq_int(tx.len, ESCBUS_TEL_FRAME_LEN, "tx.len = 22");

    for (i = 0; i < ESCBUS_TEL_FRAME_LEN; i++) {
        frame[i] = tx.buf[i];
        if (frame[i] != V_TEL_TX[i]) {
            same = 0;
        }
    }
    ok(same, "TEL 帧与文档 §10.2 的权威字节逐字节相同");

    /* 反向验证：能用自己的解析器读回来 */
    {
        escbus_rx_t rx;
        escbus_frame_t f;
        escbus_rx_reset(&rx);
        eq_int(feed_all(&rx, frame, ESCBUS_TEL_FRAME_LEN, 1, &f), 0,
               "TEL 的 dst 是 FC，节点 1 不接受");
        escbus_rx_reset(&rx);
        eq_int(feed_all(&rx, frame, ESCBUS_TEL_FRAME_LEN, ESCBUS_ADDR_FC, &f), 1,
               "飞控地址接受自己方向的 TEL");
        eq_int(f.type, ESCBUS_TYPE_TEL, "回读 type = TEL");
        eq_int(f.src, 3, "回读 src = 3");
        eq_int(f.len, ESCBUS_TEL_PAYLOAD_LEN, "回读 len = 14");
        eq_int(f.seq, 0x20, "回读 seq");
    }
}

static void test_tel_encode_fields(void)
{
    escbus_tel_t tel;
    uint8_t payload[ESCBUS_TEL_PAYLOAD_LEN];
    uint16_t le;

    /* 逐字段验证偏移，防止 encode 与 decode 同时写错但彼此自洽 */
    tel.status = 0x0123; tel.state = 0x45;
    tel.erpm = 0x6789; tel.current = 0xABCD; tel.voltage = 0xEF01;
    tel.temp = -7; tel.duty = 0x55; tel.consumed = 0x2468; tel.last_seq = 0x9A;

    eq_int(escbus_encode_tel(&tel, payload), 1, "encode_tel 成功");

    le = (uint16_t)(payload[0] | (payload[1] << 8));
    eq_int(le, 0x0123, "status @0 小端");
    eq_int(payload[2], 0x45, "state @2");
    le = (uint16_t)(payload[3] | (payload[4] << 8));
    eq_int(le, 0x6789, "erpm @3 小端");
    le = (uint16_t)(payload[5] | (payload[6] << 8));
    eq_int(le, 0xABCD, "current @5 小端");
    le = (uint16_t)(payload[7] | (payload[8] << 8));
    eq_int(le, 0xEF01, "voltage @7 小端");
    eq_int((int8_t)payload[9], -7, "temp @9 有符号");
    eq_int(payload[10], 0x55, "duty @10");
    le = (uint16_t)(payload[11] | (payload[12] << 8));
    eq_int(le, 0x2468, "consumed @11 小端");
    eq_int(payload[13], 0x9A, "last_seq @13");
}

static void test_tel_last_seq_wins(void)
{
    escbus_tx_t tx;
    escbus_tel_t tel;

    escbus_tx_reset(&tx);
    fill_nominal_tel(&tel);
    tel.last_seq = 0xFF;        /* 载荷里的占位值 */
    (void)escbus_build_tel(&tx, &tel, 3, 0x42);

    eq_int(tx.buf[ESCBUS_HEADER_LEN + ESCBUS_TEL_PAYLOAD_LEN - 1], 0x42,
           "ctrl_seq 覆盖载荷里的 last_seq 占位");

    /* 更强的检查：CRC 必须按覆盖后的字节算。若 CRC 用占位值算、载荷却
     * 写 ctrl_seq，接收端会一律判 CRC 错——这是最难当场发现的形态。 */
    {
        escbus_rx_t rx;
        escbus_frame_t f;
        escbus_rx_reset(&rx);
        eq_int(feed_all(&rx, tx.buf, tx.len, ESCBUS_ADDR_FC, &f), 1,
               "ctrl_seq 覆盖后 CRC 仍然自洽");
        eq_int(f.payload[ESCBUS_TEL_PAYLOAD_LEN - 1], 0x42,
               "回读到的 last_seq 是 ctrl_seq");
    }
}

static void test_tel_bad_address(void)
{
    escbus_tx_t tx;
    escbus_tel_t tel;

    escbus_tx_reset(&tx);
    fill_nominal_tel(&tel);
    eq_int(escbus_build_tel(&tx, &tel, 0, 0), 0, "src=0 被拒绝");
    eq_int(escbus_build_tel(&tx, &tel, 7, 0), 0, "src=7 被拒绝");
    eq_int(escbus_build_tel(&tx, &tel, 1, 0), ESCBUS_TEL_FRAME_LEN, "src=1 接受");
}

/* 分段发送：一次 tick 只写一个字节，22 个 tick 发完一帧 */
static void test_tx_segmented(void)
{
    escbus_tx_t tx;
    escbus_tel_t tel;
    uint8_t out;
    int ticks;
    int written;
    int same = 1;

    escbus_tx_reset(&tx);
    fill_nominal_tel(&tel);
    tx.seq = 0x20;
    (void)escbus_build_tel(&tx, &tel, 3, 0x10);

    eq_int(escbus_tx_busy(&tx), 1, "装载后 busy");

    written = 0;
    for (ticks = 0; ticks < 40; ticks++) {
        if (escbus_tx_next(&tx, 1, &out) == 1) {
            if (out != V_TEL_TX[written]) {
                same = 0;
            }
            written++;
        }
    }
    eq_int(written, ESCBUS_TEL_FRAME_LEN, "22 个字节被逐个写出");
    ok(same, "分段发送的字节序列与权威向量相同");
    eq_int(escbus_tx_busy(&tx), 0, "发完后 busy 清 0");
    eq_int(tx.seq, 0x21, "seq 自增");
    eq_int(tx.done_count_lo, 1, "done_count_lo = 1");
}

/* UART 还没准备好（can_write=0）时必须等待，不能覆盖发送寄存器 */
static void test_tx_waits_for_can_write(void)
{
    escbus_tx_t tx;
    escbus_tel_t tel;
    uint8_t out;

    escbus_tx_reset(&tx);
    fill_nominal_tel(&tel);
    (void)escbus_build_tel(&tx, &tel, 3, 0);

    /* 第一个字节不需要等（pos==0） */
    eq_int(escbus_tx_next(&tx, 0, &out), 1, "起始字节不等待");
    eq_int(out, V_TEL_TX[0], "第一个字节是 SYNC0");

    /* 之后必须等 */
    eq_int(escbus_tx_next(&tx, 0, &out), 0, "can_write=0 时不写");
    eq_int(tx.pos, 1, "pos 停在第 2 字节");
    /* 连续多轮 can_write=0 都不能推进：否则一个字节会被写两次，
     * 帧就错位了（这是"覆盖发送寄存器"的等价后果，比崩溃更隐蔽）。 */
    {
        int k;
        int stuck = 1;
        for (k = 0; k < 10; k++) {
            if (escbus_tx_next(&tx, 0, &out) != 0) {
                stuck = 0;
            }
        }
        ok(stuck, "can_write 持续为 0 时 pos 完全不变");
        eq_int(tx.pos, 1, "10 轮等待后 pos 仍是 1");
    }
    eq_int(escbus_tx_next(&tx, 1, &out), 1, "can_write=1 时继续");
    eq_int(out, V_TEL_TX[1], "第二个字节是 SYNC1");
}

/* 慢速 UART（字节时间 > tick 周期）只是变慢，不会出错 */
static void test_tx_slow_uart(void)
{
    escbus_tx_t tx;
    escbus_tel_t tel;
    uint8_t out;
    int ticks;
    int written;
    int phase = 0;

    escbus_tx_reset(&tx);
    fill_nominal_tel(&tel);
    (void)escbus_build_tel(&tx, &tel, 3, 0);

    written = 0;
    for (ticks = 0; ticks < 100; ticks++) {
        /* 模拟每两个 tick 才能写一个字节 */
        phase = 1 - phase;
        if (escbus_tx_next(&tx, (uint8_t)phase, &out) == 1) {
            written++;
        }
    }
    eq_int(written, ESCBUS_TEL_FRAME_LEN, "慢速 UART 下仍然发完 22 字节");
    eq_int(escbus_tx_busy(&tx), 0, "慢速 UART 下也正常收尾");
}

/* 未装载时 tick 什么都不做 */
static void test_tx_idle(void)
{
    escbus_tx_t tx;
    uint8_t out;

    escbus_tx_reset(&tx);
    eq_int(escbus_tx_busy(&tx), 0, "复位后空闲");
    eq_int(escbus_tx_next(&tx, 1, &out), 0, "空闲时 next 返回 0");
}

/* --------------------------------------------------------------------------
 * 紧凑 CTRL（文档 §4.2.1）
 *
 * 字节来自共享生成器，不是手抄的：飞控侧编码器断言同一批字节，
 * 这边解析器断言同一批字节能解回同一批字段。
 * -------------------------------------------------------------------------- */
static void test_compact_decode(void)
{
    escbus_compact_ctrl_t ctrl;
    int i;

    eq_int(escbus_crc16((const uint8_t *)"123456789", 9), ESCBUS_GEN_CRC_SELFTEST,
           "生成器 CRC 自检与生产 CRC 一致");

    for (i = 0; i < (int)ESCBUS_GEN_COMPACT_COUNT; i++) {
        ok(escbus_decode_compact(escbus_gen_compact[i], ESCBUS_COMPACT_FRAME_LEN, &ctrl) == 1,
           "compact 语料帧解码成功");
        eq_int(ctrl.seq, escbus_gen_compact_seq[i], "compact seq 与生成器一致");
        eq_int(ctrl.flags, escbus_gen_compact_flags[i], "compact flags 与生成器一致");
        eq_int(memcmp(ctrl.thr, escbus_gen_compact_thr[i], ESCBUS_CTRL_SLOTS), 0,
               "compact 六个油门槽位与生成器一致");
    }

    /* 固定 12 字节，任何其它长度都是错帧。 */
    eq_int(escbus_decode_compact(escbus_gen_compact[0], ESCBUS_COMPACT_FRAME_LEN - 1, &ctrl), 0,
           "compact len 11 -> 拒绝");
    eq_int(escbus_decode_compact(escbus_gen_compact[0], ESCBUS_COMPACT_FRAME_LEN + 1, &ctrl), 0,
           "compact len 13 -> 拒绝");

    /* legacy 帧不能被当成 compact 帧，反之亦然。 */
    eq_int(escbus_decode_compact(escbus_gen_legacy[0], ESCBUS_COMPACT_FRAME_LEN, &ctrl), 0,
           "legacy 帧不被当作 compact 帧");
}

static void test_compact_flags(void)
{
    uint8_t frame[ESCBUS_COMPACT_FRAME_LEN];
    escbus_compact_ctrl_t ctrl;
    uint16_t crc;

    memcpy(frame, escbus_gen_compact[0], ESCBUS_COMPACT_FRAME_LEN);
    frame[3] = (uint8_t)(frame[3] | 0x08u);   /* 保留位置起 */
    crc = escbus_crc16(&frame[2], ESCBUS_COMPACT_CRC_SPAN);
    frame[ESCBUS_COMPACT_FRAME_LEN - 2] = (uint8_t)(crc >> 8);
    frame[ESCBUS_COMPACT_FRAME_LEN - 1] = (uint8_t)(crc & 0xFFu);
    eq_int(escbus_decode_compact(frame, ESCBUS_COMPACT_FRAME_LEN, &ctrl), 0,
           "compact 保留位非 0 -> 拒绝（即使 CRC 正确）");

    /* ARM/BRAKE/DIR_REV 三个合法位必须都能解出。 */
    memcpy(frame, escbus_gen_compact[2], ESCBUS_COMPACT_FRAME_LEN);
    ok(escbus_decode_compact(frame, ESCBUS_COMPACT_FRAME_LEN, &ctrl) == 1, "compact 合法 flags");
    eq_int(ctrl.armed, 1, "compact ARM");
    eq_int(ctrl.brake, 1, "compact BRAKE");
    eq_int(ctrl.reverse, 1, "compact DIR_REV");

    /* disarmed 语料帧：flags 全 0。 */
    memcpy(frame, escbus_gen_compact[1], ESCBUS_COMPACT_FRAME_LEN);
    ok(escbus_decode_compact(frame, ESCBUS_COMPACT_FRAME_LEN, &ctrl) == 1, "compact disarmed 解码");
    eq_int(ctrl.armed, 0, "compact disarmed: armed == 0");
}

static void test_compact_crc(void)
{
    uint8_t broken[ESCBUS_COMPACT_FRAME_LEN];
    escbus_compact_rx_t rx;
    escbus_compact_ctrl_t ctrl;
    int i;
    int bit;

    /* 单比特翻转必须全部被拒：这是 CRC 覆盖全部语义字段的断言。 */
    for (i = 0; i < (int)ESCBUS_GEN_COMPACT_COUNT; i++) {
        for (bit = 0; bit < (int)(ESCBUS_COMPACT_FRAME_LEN * 8u); bit++) {
            memcpy(broken, escbus_gen_compact[i], ESCBUS_COMPACT_FRAME_LEN);
            broken[bit / 8] = (uint8_t)(broken[bit / 8] ^ (uint8_t)(1u << (bit % 8)));
            eq_int(escbus_decode_compact(broken, ESCBUS_COMPACT_FRAME_LEN, &ctrl), 0,
                   "compact 单比特翻转 -> 拒绝");
        }
    }

    /* 流式路径上的坏 CRC 必须计入 frames_bad_crc 且不产出帧。 */
    escbus_compact_rx_reset(&rx);
    memcpy(broken, escbus_gen_compact[0], ESCBUS_COMPACT_FRAME_LEN);
    broken[ESCBUS_COMPACT_FRAME_LEN - 1] ^= 0xFFu;
    eq_int(escbus_compact_feed(&rx, broken[0], &ctrl), 0, "坏 CRC 首字节不出帧");
    for (i = 1; i < (int)ESCBUS_COMPACT_FRAME_LEN; i++) {
        escbus_compact_feed(&rx, broken[i], &ctrl);
    }
    eq_int(rx.frames_bad_crc, 1, "流式坏 CRC 计入 frames_bad_crc");
    eq_int(rx.frames_ok, 0, "流式坏 CRC 不计入 frames_ok");
}

static void test_compact_stream(void)
{
    escbus_compact_rx_t rx;
    escbus_compact_ctrl_t ctrl;
    int i;
    int found;

    /* 整帧按字节喂入必须恰好出帧一次。 */
    escbus_compact_rx_reset(&rx);
    found = 0;
    for (i = 0; i < (int)ESCBUS_COMPACT_FRAME_LEN; i++) {
        found += escbus_compact_feed(&rx, escbus_gen_compact[0][i], &ctrl) ? 1 : 0;
    }
    eq_int(found, 1, "整帧流式解析恰好一帧");
    eq_int(ctrl.seq, escbus_gen_compact_seq[0], "流式解析 seq 正确");
    eq_int(rx.frames_ok, 1, "流式解析 frames_ok == 1");

    /* 两帧紧邻：两帧都要出。 */
    escbus_compact_rx_reset(&rx);
    found = 0;
    for (i = 0; i < (int)ESCBUS_COMPACT_FRAME_LEN; i++) {
        found += escbus_compact_feed(&rx, escbus_gen_compact[1][i], &ctrl) ? 1 : 0;
    }
    for (i = 0; i < (int)ESCBUS_COMPACT_FRAME_LEN; i++) {
        found += escbus_compact_feed(&rx, escbus_gen_compact[2][i], &ctrl) ? 1 : 0;
    }
    eq_int(found, 2, "两帧紧邻都被解析");

    /* 丢一个字节：该帧丢失，但下一帧必须能恢复。 */
    escbus_compact_rx_reset(&rx);
    found = 0;
    for (i = 0; i < (int)ESCBUS_COMPACT_FRAME_LEN; i++) {
        if (i == 6) {
            continue;
        }
        found += escbus_compact_feed(&rx, escbus_gen_compact[2][i], &ctrl) ? 1 : 0;
    }
    eq_int(found, 0, "丢字节的帧不出帧");
    for (i = 0; i < (int)ESCBUS_COMPACT_FRAME_LEN; i++) {
        found += escbus_compact_feed(&rx, escbus_gen_compact[3][i], &ctrl) ? 1 : 0;
    }
    eq_int(found, 1, "丢字节之后仍能同步到下一帧");
    eq_int(ctrl.seq, escbus_gen_compact_seq[3], "恢复后 seq 正确");
}

static void test_compact_noise(void)
{
    escbus_compact_rx_t rx;
    escbus_compact_ctrl_t ctrl;
    /* 噪声里嵌一个假 SYNC 和一个被截断的候选，然后才是真帧。
     * 载荷可以包含 0xB5 0xEC，所以这里要证明的是“假候选不会吞掉真帧”，
     * 而不是“SYNC 不会重复出现”。 */
    static const uint8_t noise[] = {
        0x00, 0x11, 0xB5, 0xEC, 0xFF, 0xFF, 0xFF, 0x01, 0xB5, 0xB5, 0xEC, 0x10
    };
    int i;
    int found;

    escbus_compact_rx_reset(&rx);
    found = 0;
    for (i = 0; i < (int)sizeof(noise); i++) {
        found += escbus_compact_feed(&rx, noise[i], &ctrl) ? 1 : 0;
    }
    eq_int(found, 0, "噪声不产出帧");

    for (i = 0; i < (int)ESCBUS_COMPACT_FRAME_LEN; i++) {
        found += escbus_compact_feed(&rx, escbus_gen_compact[0][i], &ctrl) ? 1 : 0;
    }
    eq_int(found, 1, "噪声之后同步到真帧");
    eq_int(ctrl.seq, escbus_gen_compact_seq[0], "噪声后 seq 正确");

    /* 任意切片（在任意位置断开再续）都不能产出假帧，且整帧仍能解出。
     * 这里用“每字节独立喂”已经覆盖了切片：状态机不依赖调用边界。 */
    escbus_compact_rx_reset(&rx);
    found = 0;
    for (i = 0; i < (int)ESCBUS_COMPACT_FRAME_LEN; i++) {
        found += escbus_compact_feed(&rx, escbus_gen_compact[2][i], &ctrl) ? 1 : 0;
        eq_int(found <= 1, 1, "逐字节喂入最多一帧");
    }
    eq_int(found, 1, "逐字节喂入得到一帧");
}

static void test_compact_seq_policy(void)
{
    escbus_compact_rx_t rx;
    escbus_compact_ctrl_t ctrl;
    uint8_t frame[ESCBUS_COMPACT_FRAME_LEN];
    uint16_t crc;
    uint8_t seqs[4];
    int i;
    int j;
    int found;

    /* 与 legacy 一致：接收方不按 SEQ 过滤。重复、跳跃、回绕都是完整的
     * 状态快照，必须全部接受——紧凑帧没有增量语义，重放是幂等的。 */
    seqs[0] = 7u;      /* 基准 */
    seqs[1] = 7u;      /* 重复 */
    seqs[2] = 0xFFu;   /* 跳跃 + 回绕前 */
    seqs[3] = 0x00u;   /* 回绕后 */

    for (j = 0; j < 4; j++) {
        memcpy(frame, escbus_gen_compact[0], ESCBUS_COMPACT_FRAME_LEN);
        frame[2] = seqs[j];
        crc = escbus_crc16(&frame[2], ESCBUS_COMPACT_CRC_SPAN);
        frame[ESCBUS_COMPACT_FRAME_LEN - 2] = (uint8_t)(crc >> 8);
        frame[ESCBUS_COMPACT_FRAME_LEN - 1] = (uint8_t)(crc & 0xFFu);
        escbus_compact_rx_reset(&rx);
        found = 0;
        for (i = 0; i < (int)ESCBUS_COMPACT_FRAME_LEN; i++) {
            found += escbus_compact_feed(&rx, frame[i], &ctrl) ? 1 : 0;
        }
        eq_int(found, 1, "重复/跳跃/回绕的 SEQ 都被接受");
        eq_int(ctrl.seq, seqs[j], "接受的 SEQ 原样保留");
    }
}

/*
 * 混格式回归：一个合法 legacy PARAM_RSP 的 32 字节载荷里内嵌一整帧 compact
 * CTRL（ARM，六路油门全 0）。compact 解析器没有类型/目的/长度字段可以对照
 * 容器，CRC 只证明这 12 字节自身一致，所以它会被接受。
 *
 * 这里断言的是“已知的解析器行为”，不是“安全接受检查”：把管理帧发给
 * 只认 compact CTRL 的节点属于不受支持的配置。飞控侧 test_protocol.cpp
 * 用生产 encoder 断言同一组 40 字节。
 */
static void test_compact_inside_legacy_mgmt(void)
{
    uint8_t frame[ESCBUS_MAX_FRAME];
    escbus_compact_rx_t rx;
    escbus_compact_ctrl_t ctrl;
    escbus_rx_t legacy_rx;
    escbus_frame_t legacy_frame;
    escbus_status_t status;
    uint16_t crc;
    uint8_t i;
    int found;
    int accepted;

    /* inner compact CTRL: B5 EC 21 01 00 00 00 00 00 00 crc crc */
    frame[0] = ESCBUS_SYNC0;
    frame[1] = ESCBUS_SYNC1;
    frame[2] = (uint8_t)((ESCBUS_VERSION << ESCBUS_VERSION_SHIFT) | ESCBUS_TYPE_PARAM_RSP);
    frame[3] = 0x10u;                 /* src 1 -> FC */
    frame[4] = 0x42u;
    frame[5] = ESCBUS_MAX_PAYLOAD;
    for (i = 0; i < ESCBUS_MAX_PAYLOAD; i++) {
        frame[ESCBUS_HEADER_LEN + i] = 0u;
    }
    frame[ESCBUS_HEADER_LEN + 0] = ESCBUS_COMPACT_SYNC0;
    frame[ESCBUS_HEADER_LEN + 1] = ESCBUS_COMPACT_SYNC1;
    frame[ESCBUS_HEADER_LEN + 2] = 0x21u;               /* seq */
    frame[ESCBUS_HEADER_LEN + 3] = ESCBUS_FLAG_ARM;     /* flags */
    crc = escbus_crc16(&frame[ESCBUS_HEADER_LEN + 2], ESCBUS_COMPACT_CRC_SPAN);
    frame[ESCBUS_HEADER_LEN + 10] = (uint8_t)(crc >> 8);
    frame[ESCBUS_HEADER_LEN + 11] = (uint8_t)(crc & 0xFFu);
    crc = escbus_crc16(&frame[2], (uint8_t)(4u + ESCBUS_MAX_PAYLOAD));
    frame[ESCBUS_HEADER_LEN + ESCBUS_MAX_PAYLOAD] = (uint8_t)(crc >> 8);
    frame[ESCBUS_HEADER_LEN + ESCBUS_MAX_PAYLOAD + 1u] = (uint8_t)(crc & 0xFFu);

    /* 容器本身是合法的 legacy 管理帧：按它的收件人（飞控，dst = 0）验收。 */
    escbus_rx_reset(&legacy_rx);
    status = ESCBUS_IN_PROGRESS;
    for (i = 0; i < ESCBUS_MAX_FRAME; i++) {
        status = escbus_feed(&legacy_rx, frame[i], &legacy_frame, ESCBUS_ADDR_FC);
    }
    eq_int(status, ESCBUS_OK, "内嵌用例的容器是合法 legacy PARAM_RSP");
    eq_int(legacy_frame.type, ESCBUS_TYPE_PARAM_RSP, "容器 TYPE == PARAM_RSP");
    eq_int(legacy_frame.len, ESCBUS_MAX_PAYLOAD, "容器 LEN == 32");

    /* legacy 接收端有 dst 过滤，所以同一段字节在节点 3 上整帧被丢弃；
     * compact 解析器没有这个字段，过滤能力不对等，这正是本用例要记录的。 */
    escbus_rx_reset(&legacy_rx);
    status = ESCBUS_IN_PROGRESS;
    for (i = 0; i < ESCBUS_MAX_FRAME; i++) {
        status = escbus_feed(&legacy_rx, frame[i], &legacy_frame, 3u);
    }
    eq_int(status, ESCBUS_ERR_ADDRESS, "节点 3 的 legacy 接收端按 dst 丢弃该容器");

    /* 同样的字节按 compact 流喂入：被当成一帧 CTRL 接受。 */
    escbus_compact_rx_reset(&rx);
    accepted = 0;
    for (i = 0; i < ESCBUS_MAX_FRAME; i++) {
        accepted += escbus_compact_feed(&rx, frame[i], &ctrl) ? 1 : 0;
    }
    found = accepted;
    eq_int(found, 1, "compact 解析器接受内嵌的 compact CTRL（已知行为）");
    eq_int(ctrl.seq, 0x21, "内嵌帧 SEQ 原样保留");
    eq_int(ctrl.armed, 1, "内嵌帧 FLAGS 带 ARM 位");
    for (i = 0; i < ESCBUS_CTRL_SLOTS; i++) {
        eq_int(ctrl.thr[i], 0, "内嵌帧六路油门全 0");
    }
}

static void test_compact_for_node(void)
{
    escbus_compact_ctrl_t ctrl;
    uint8_t addr;

    ok(escbus_decode_compact(escbus_gen_compact[3], ESCBUS_COMPACT_FRAME_LEN, &ctrl) == 1,
       "slot 边界语料解码");
    for (addr = 1; addr <= 6; addr++) {
        ok(escbus_compact_for_node(&ctrl, addr) == 1, "compact_for_node(1..6) 成功");
        eq_int(ctrl.throttle, escbus_gen_compact_thr[3][addr - 1], "compact 本节点油门取自对应槽位");
    }
    eq_int(escbus_compact_for_node(&ctrl, 0), 0, "compact_for_node(0) 拒绝");
    eq_int(ctrl.throttle, 0, "compact_for_node(0) 清零");
    eq_int(escbus_compact_for_node(&ctrl, 7), 0, "compact_for_node(7) 拒绝");
    eq_int(ctrl.throttle, 0, "compact_for_node(7) 清零");
}

/* --------------------------------------------------------------------------
 * 维护 / 更新通道（文档 §6.4）
 *
 * 权威字节仍然是 escbus_gen_maint[]（生成器输出），这里只断言：生产解码器
 * 把同一批字节解成什么、以及每一种非法输入都被拒绕。
 * -------------------------------------------------------------------------- */

/* 语料下标。顺序就是 gen_vectors.py 的 MAINT_CORPUS 顺序。 */
#define MV_LOCK        0
#define MV_HELLO       1
#define MV_ENTER       2
#define MV_ERASE       3
#define MV_DATA4       4
#define MV_DATA22      5
#define MV_VERIFY      6
#define MV_RUN         7
#define MV_ABORT       8
#define MV_EXIT        9
#define MV_ACK_LOCK    10
#define MV_ACK_HELLO   11
#define MV_ACK_ENTER   12
#define MV_ACK_CRC     13
#define MV_ACK_VERIF   14
#define MV_ACK_DATA    15
#define MV_ACK_RUN     16
#define MV_ACK_ERR     17

/* 喂一帧生成器字节，返回 ESCBUS_OK 的次数，最后一帧写入 *out。 */
static int feed_maint(uint8_t index, uint8_t self_addr, escbus_frame_t *out)
{
    escbus_rx_t rx;
    escbus_frame_t frame;
    int i;
    int got = 0;

    escbus_rx_reset(&rx);
    for (i = 0; i < (int)escbus_gen_maint_len[index]; i++) {
        if (escbus_feed(&rx, escbus_gen_maint[index][i], &frame, self_addr) == ESCBUS_OK) {
            *out = frame;
            got++;
        }
    }
    return got;
}

/* 重写 src/dst 并重算 CRC，用来构造“地址对但来源不对”的帧。
 * len 是载荷长度（帧内 LEN 字节）。 */
static void frame_set_addressing(uint8_t *frame, uint8_t len,
                                 uint8_t src, uint8_t dst)
{
    uint16_t crc;

    frame[3] = (uint8_t)((uint8_t)(src << 4) | dst);
    crc = escbus_crc16(&frame[2], (uint8_t)(4u + len));
    frame[6u + len] = (uint8_t)(crc >> 8);
    frame[7u + len] = (uint8_t)(crc & 0xFFu);
}

/* 每一帧语料都要恰好解出一帧，字段与生成器记录一致。 */
static void test_maint_corpus(void)
{
    escbus_frame_t frame;
    uint8_t i;

    eq_int(ESCBUS_GEN_MAINT_COUNT, 18, "维护语料帧数");
    for (i = 0u; i < ESCBUS_GEN_MAINT_COUNT; i++) {
        uint8_t self = escbus_gen_maint_dst[i];

        eq_int(feed_maint(i, self, &frame), 1, "维护语料恰好解出一帧");
        eq_int(frame.type, escbus_gen_maint_type[i], "维护语料 TYPE");
        eq_int(frame.src, escbus_gen_maint_src[i], "维护语料 src");
        eq_int(frame.dst, escbus_gen_maint_dst[i], "维护语料 dst");
        eq_int(frame.seq, escbus_gen_maint_seq[i], "维护语料 seq");
        eq_int(frame.len, escbus_gen_maint_payload_len[i], "维护语料 LEN");
        ok(memcmp(frame.payload, escbus_gen_maint_payload[i],
                  (size_t)frame.len) == 0, "维护语料载荷逐字节一致");
        eq_int(escbus_maint_is_type((uint8_t)frame.type), 1, "TYPE 落在维护区间");
        ok(frame.len <= ESCBUS_MAX_PAYLOAD, "维护载荷不超过 32 字节");
    }
}

/* 请求解码：每个命令的字段都要等于生成器记下的值。 */
static void test_maint_decode_requests(void)
{
    escbus_maint_hello_t hello;
    escbus_maint_enter_t enter;
    escbus_maint_erase_t erase;
    escbus_maint_data_t data;
    uint16_t token;
    uint8_t node;
    uint8_t i;

    eq_int(escbus_maint_decode_lock(escbus_gen_maint_payload[MV_LOCK],
                                    escbus_gen_maint_payload_len[MV_LOCK], &node), 1,
           "LOCK 解码");
    eq_int(node, ESCBUS_GEN_MAINT_NODE, "LOCK node");

    eq_int(escbus_maint_decode_hello(escbus_gen_maint_payload[MV_HELLO],
                                     escbus_gen_maint_payload_len[MV_HELLO], &hello), 1,
           "HELLO 解码");
    eq_int(hello.node, ESCBUS_GEN_MAINT_NODE, "HELLO node");
    ok(memcmp(hello.uid, escbus_gen_maint_uid, 7) == 0, "HELLO uid");

    eq_int(escbus_maint_decode_enter(escbus_gen_maint_payload[MV_ENTER],
                                     escbus_gen_maint_payload_len[MV_ENTER], &enter), 1,
           "ENTER 解码");
    eq_int(enter.node, ESCBUS_GEN_MAINT_NODE, "ENTER node");
    ok(memcmp(enter.uid, escbus_gen_maint_uid, 7) == 0, "ENTER uid");
    eq_int(enter.nonce, ESCBUS_GEN_MAINT_NONCE, "ENTER nonce");

    eq_int(escbus_maint_decode_erase(escbus_gen_maint_payload[MV_ERASE],
                                     escbus_gen_maint_payload_len[MV_ERASE], &erase), 1,
           "ERASE 解码");
    eq_int(erase.token, ESCBUS_GEN_MAINT_TOKEN, "ERASE token");
    eq_int(erase.image_length, ESCBUS_GEN_MAINT_IMAGE_LENGTH, "ERASE 镜像长度是独立字段");
    ok(erase.image_crc32 == ESCBUS_GEN_MAINT_IMAGE_CRC, "ERASE 镜像 CRC 是独立字段");
    ok(erase.target_origin == ESCBUS_GEN_MAINT_IMAGE_ORIGIN, "ERASE 声明的 origin 独立解码");
    eq_int(erase.image_abi, ESCBUS_GEN_MAINT_IMAGE_ABI, "ERASE 声明的 image ABI 独立解码");

    eq_int(escbus_maint_decode_data(escbus_gen_maint_payload[MV_DATA4],
                                    escbus_gen_maint_payload_len[MV_DATA4], &data), 1,
           "DATA 4 字节解码");
    eq_int(data.token, ESCBUS_GEN_MAINT_TOKEN, "DATA token");
    eq_int(data.sequence, 0x0001, "DATA 块序号");
    eq_int(data.offset, 0x000000, "DATA 24 位偏移");
    eq_int(data.chunk_len, 4, "DATA 块长度");
    eq_int(data.chunk[0], 0xDE, "DATA 块首字节");
    eq_int(data.chunk[3], 0xEF, "DATA 块末字节");

    /* 最大块：22 字节数据 + 8 字节头 = 30 字节载荷，仍在 32 以内；
     * 偏移 0xA5EA + 22 = 0xA600 正好是应用区上限（ESCUPDATE_APP_LIMIT）。 */
    eq_int(escbus_maint_decode_data(escbus_gen_maint_payload[MV_DATA22],
                                    escbus_gen_maint_payload_len[MV_DATA22], &data), 1,
           "DATA 最大块解码");
    eq_int(data.chunk_len, ESCBUS_MAINT_DATA_MAX_CHUNK, "最大块长度 22");
    eq_int(escbus_gen_maint_payload_len[MV_DATA22], 30u, "最大块载荷 30 字节");
    eq_int(data.offset, 0xA5EA, "最大块偏移");
    eq_int((long)data.offset + (long)data.chunk_len, 0xA600, "最大块正好到达应用区上限");
    for (i = 0u; i < data.chunk_len; i++) {
        eq_int(data.chunk[i], (uint8_t)(i + 1u), "最大块数据序贯");
    }

    eq_int(escbus_maint_decode_token(escbus_gen_maint_payload[MV_VERIFY],
                                     escbus_gen_maint_payload_len[MV_VERIFY], &token), 1,
           "VERIFY 解码");
    eq_int(token, ESCBUS_GEN_MAINT_TOKEN, "VERIFY token");
    eq_int(escbus_maint_decode_token(escbus_gen_maint_payload[MV_RUN],
                                     escbus_gen_maint_payload_len[MV_RUN], &token), 1,
           "RUN 解码");
    eq_int(token, ESCBUS_GEN_MAINT_TOKEN, "RUN token");

    eq_int(escbus_maint_decode_empty(escbus_gen_maint_payload[MV_ABORT],
                                     escbus_gen_maint_payload_len[MV_ABORT]), 1,
           "ABORT 解码");
    eq_int(escbus_maint_decode_empty(escbus_gen_maint_payload[MV_EXIT],
                                     escbus_gen_maint_payload_len[MV_EXIT]), 1,
           "EXIT 解码");
}

/* 每个命令的长度都必须严格；多一字节少一字节都是非法帧。 */
static void test_maint_reject_lengths(void)
{
    escbus_maint_hello_t hello;
    escbus_maint_enter_t enter;
    escbus_maint_erase_t erase;
    escbus_maint_data_t data;
    uint16_t token;
    uint8_t node;
    uint8_t buf[ESCBUS_MAINT_DATA_MAX_LEN];
    uint8_t i;

    for (i = 0u; i < ESCBUS_MAINT_DATA_MAX_LEN; i++) {
        buf[i] = 0u;
    }

    eq_int(escbus_maint_decode_lock(buf, 0u, &node), 0, "LOCK 空载荷拒绝");
    eq_int(escbus_maint_decode_lock(buf, 2u, &node), 0, "LOCK 超长拒绝");

    eq_int(escbus_maint_decode_hello(buf, 7u, &hello), 0, "HELLO 短一字节拒绝");
    eq_int(escbus_maint_decode_hello(buf, 9u, &hello), 0, "HELLO 多一字节拒绝");
    eq_int(escbus_maint_decode_enter(buf, 9u, &enter), 0, "ENTER 短一字节拒绝");
    eq_int(escbus_maint_decode_enter(buf, 11u, &enter), 0, "ENTER 多一字节拒绝");
    eq_int(escbus_maint_decode_erase(buf, 8u, &erase), 0, "旧 8 字节 ERASE 拒绝");
    eq_int(escbus_maint_decode_erase(buf, 13u, &erase), 0, "ERASE 短一字节拒绝");
    eq_int(escbus_maint_decode_erase(buf, 15u, &erase), 0, "ERASE 多一字节拒绝");
    eq_int(escbus_maint_decode_token(buf, 1u, &token), 0, "VERIFY/RUN 短一字节拒绝");
    eq_int(escbus_maint_decode_token(buf, 3u, &token), 0, "VERIFY/RUN 多一字节拒绝");
    eq_int(escbus_maint_decode_empty(buf, 1u), 0, "ABORT/EXIT 非空拒绝");

    eq_int(escbus_maint_decode_data(buf, 7u, &data), 0, "DATA 短于 8 字节头拒绝");
    memcpy(buf, escbus_gen_maint_payload[MV_DATA4], 12u);
    eq_int(escbus_maint_decode_data(buf, 11u, &data), 0, "DATA 比 chunk_len 少一字节拒绝");
    eq_int(escbus_maint_decode_data(buf, 13u, &data), 0, "DATA 比 chunk_len 多一字节拒绝");
}

/* 字段级非法值：node 越界、全 0 UID、chunk_len 越界。 */
static void test_maint_reject_fields(void)
{
    escbus_maint_hello_t hello;
    escbus_maint_enter_t enter;
    escbus_maint_data_t data;
    uint8_t buf[ESCBUS_MAINT_DATA_MAX_LEN];
    uint8_t node;
    uint8_t i;

    for (i = 0u; i < ESCBUS_MAINT_DATA_MAX_LEN; i++) {
        buf[i] = 0u;
    }

    memcpy(buf, escbus_gen_maint_payload[MV_LOCK], 1u);
    buf[0] = ESCBUS_ADDR_FC;
    eq_int(escbus_maint_decode_lock(buf, 1u, &node), 0, "LOCK node 0 拒绝");
    buf[0] = ESCBUS_ADDR_BROADCAST;
    eq_int(escbus_maint_decode_lock(buf, 1u, &node), 0, "LOCK 广播地址拒绝");
    buf[0] = (uint8_t)(ESCBUS_ADDR_LAST_NODE + 1u);
    eq_int(escbus_maint_decode_lock(buf, 1u, &node), 0, "LOCK node 7 拒绝");

    memcpy(buf, escbus_gen_maint_payload[MV_HELLO], ESCBUS_MAINT_HELLO_LEN);
    buf[0] = ESCBUS_ADDR_FC;
    eq_int(escbus_maint_decode_hello(buf, ESCBUS_MAINT_HELLO_LEN, &hello), 0,
           "HELLO node 0 拒绝");
    memcpy(buf, escbus_gen_maint_payload[MV_HELLO], ESCBUS_MAINT_HELLO_LEN);
    for (i = 1u; i < 8u; i++) {
        buf[i] = 0u;
    }
    eq_int(escbus_maint_decode_hello(buf, ESCBUS_MAINT_HELLO_LEN, &hello), 0,
           "HELLO 全 0 UID 拒绝");

    memcpy(buf, escbus_gen_maint_payload[MV_ENTER], ESCBUS_MAINT_ENTER_LEN);
    for (i = 1u; i < 8u; i++) {
        buf[i] = 0u;
    }
    eq_int(escbus_maint_decode_enter(buf, ESCBUS_MAINT_ENTER_LEN, &enter), 0,
           "ENTER 全 0 UID 拒绝");

    memcpy(buf, escbus_gen_maint_payload[MV_DATA4], 12u);
    buf[7] = 0u;
    eq_int(escbus_maint_decode_data(buf, 8u, &data), 0, "DATA chunk_len=0 拒绝");
    memcpy(buf, escbus_gen_maint_payload[MV_DATA4], 12u);
    buf[7] = (uint8_t)(ESCBUS_MAINT_DATA_MAX_CHUNK + 1u);
    eq_int(escbus_maint_decode_data(buf, 12u, &data), 0, "DATA chunk_len=23 拒绝");

    /* 24 位偏移不能被截断成 16 位：三个字节全部取到原值。 */
    memcpy(buf, escbus_gen_maint_payload[MV_DATA4], 12u);
    buf[4] = 0xFFu;
    buf[5] = 0xFFu;
    buf[6] = 0xFFu;
    eq_int(escbus_maint_decode_data(buf, 12u, &data), 1, "DATA 三字节偏移解码");
    eq_int(data.offset, 0xFFFFFF, "DATA 偏移不被截断");

    /* token 原样取出（包括 0 与 0xFFFF）。比对 token 是会话语义，不是编解码。 */
    memcpy(buf, escbus_gen_maint_payload[MV_DATA4], 12u);
    buf[0] = 0x00u;
    buf[1] = 0x00u;
    eq_int(escbus_maint_decode_data(buf, 12u, &data), 1, "DATA token 0 结构上合法");
    eq_int(data.token, 0x0000, "DATA token 0 原样保留");
    buf[0] = 0xFFu;
    buf[1] = 0xFFu;
    eq_int(escbus_maint_decode_data(buf, 12u, &data), 1, "DATA token 0xFFFF 结构上合法");
    eq_int(data.token, 0xFFFF, "DATA token 0xFFFF 原样保留");
}

/* ACK：解码、回环编码、以及未知 request/status 的拒绝。 */
static void test_maint_ack(void)
{
    escbus_maint_ack_t ack;
    uint8_t out[ESCBUS_MAINT_ACK_LEN];
    uint8_t buf[ESCBUS_MAINT_ACK_LEN];
    uint8_t i;

    eq_int(escbus_maint_decode_ack(escbus_gen_maint_payload[MV_ACK_LOCK],
                                   escbus_gen_maint_payload_len[MV_ACK_LOCK], &ack), 1,
           "ACK LOCK 解码");
    eq_int(ack.request, ESCBUS_TYPE_MAINT_LOCK, "ACK request 字段");
    eq_int(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED, "ACK status 字段");
    eq_int(ack.node, ESCBUS_GEN_MAINT_NODE, "ACK node 字段");
    eq_int(ack.request_seq, 0x50, "ACK LOCK 回显请求 SEQ");
    eq_int(ack.token, 0x0000, "ACK LOCK token 为 0");

    eq_int(escbus_maint_decode_ack(escbus_gen_maint_payload[MV_ACK_ENTER],
                                   escbus_gen_maint_payload_len[MV_ACK_ENTER], &ack), 1,
           "ACK ENTER 解码");
    eq_int(ack.request_seq, 0x52, "ACK ENTER 回显请求 SEQ");
    eq_int(ack.token, ESCBUS_GEN_MAINT_TOKEN, "ACK ENTER 携带会话 token");
    ok(memcmp(ack.uid, escbus_gen_maint_uid, 7) == 0, "ACK ENTER 携带 UID");

    eq_int(escbus_maint_decode_ack(escbus_gen_maint_payload[MV_ACK_CRC],
                                   escbus_gen_maint_payload_len[MV_ACK_CRC], &ack), 1,
           "ACK CRC_MATCHED 解码");
    eq_int(ack.status, ESCBUS_MAINT_STATUS_CRC_MATCHED, "ACK 状态是 CRC_MATCHED");
    eq_int(escbus_maint_status_is_failure(ack.status), 0, "CRC_MATCHED 不是失败");
    ok(ack.status < ESCBUS_MAINT_STATUS_VERIFIED, "CRC_MATCHED 不等于 VERIFIED");

    eq_int(escbus_maint_decode_ack(escbus_gen_maint_payload[MV_ACK_VERIF],
                                   escbus_gen_maint_payload_len[MV_ACK_VERIF], &ack), 1,
           "ACK VERIFIED 解码");
    eq_int(ack.status, ESCBUS_MAINT_STATUS_VERIFIED, "ACK 状态是 VERIFIED");

    eq_int(escbus_maint_decode_ack(escbus_gen_maint_payload[MV_ACK_DATA],
                                   escbus_gen_maint_payload_len[MV_ACK_DATA], &ack), 1,
           "ACK DATA 解码");
    eq_int(ack.request_seq, 0x54, "ACK DATA 回显请求 SEQ");
    eq_int(ack.series, 0x01, "ACK DATA 回显块序号低字节");
    eq_int(ack.token, ESCBUS_GEN_MAINT_TOKEN, "ACK DATA 回显会话 token");

    eq_int(escbus_maint_decode_ack(escbus_gen_maint_payload[MV_ACK_RUN],
                                   escbus_gen_maint_payload_len[MV_ACK_RUN], &ack), 1,
           "ACK RUN 解码");
    eq_int(ack.status, ESCBUS_MAINT_STATUS_COMMITTED, "ACK 状态是 COMMITTED");

    eq_int(escbus_maint_decode_ack(escbus_gen_maint_payload[MV_ACK_ERR],
                                   escbus_gen_maint_payload_len[MV_ACK_ERR], &ack), 1,
           "ACK 错误帧解码");
    eq_int(ack.status, ESCBUS_MAINT_ERR_TOKEN, "ACK 错误状态");
    eq_int(escbus_maint_status_is_failure(ack.status), 1, "ERR_TOKEN 是失败");

    /* 回环：解码生成器字节再编码，必须逐字节相等（验证 CRC 无关的字段顺序，
     * 也验证 ACK 编码函数与解码函数是同一套字段偏移）。 */
    for (i = 0u; i < ESCBUS_GEN_MAINT_COUNT; i++) {
        if (escbus_gen_maint_type[i] != ESCBUS_TYPE_MAINT_ACK) {
            continue;
        }
        eq_int(escbus_maint_decode_ack(escbus_gen_maint_payload[i],
                                       escbus_gen_maint_payload_len[i], &ack), 1,
               "ACK 语料可解码");
        eq_int(escbus_maint_encode_ack(&ack, out, ESCBUS_MAINT_ACK_LEN), 1,
               "ACK 可编码");
        ok(memcmp(out, escbus_gen_maint_payload[i], ESCBUS_MAINT_ACK_LEN) == 0,
           "ACK 编解码往返逐字节一致");
    }

    /* 拒绝：长度、未知 request、未知 status、node 越界。 */
    memcpy(buf, escbus_gen_maint_payload[MV_ACK_LOCK], ESCBUS_MAINT_ACK_LEN);
    eq_int(escbus_maint_decode_ack(buf, 13u, &ack), 0, "ACK 少一字节拒绝");
    eq_int(escbus_maint_decode_ack(buf, 15u, &ack), 0, "ACK 多一字节拒绝");
    buf[0] = ESCBUS_TYPE_CTRL;
    eq_int(escbus_maint_decode_ack(buf, ESCBUS_MAINT_ACK_LEN, &ack), 0,
           "ACK request=CTRL 拒绝");
    buf[0] = ESCBUS_TYPE_MAINT_ACK;
    eq_int(escbus_maint_decode_ack(buf, ESCBUS_MAINT_ACK_LEN, &ack), 0,
           "ACK request=ACK 拒绝");
    memcpy(buf, escbus_gen_maint_payload[MV_ACK_LOCK], ESCBUS_MAINT_ACK_LEN);
    buf[1] = 0x04u;
    eq_int(escbus_maint_decode_ack(buf, ESCBUS_MAINT_ACK_LEN, &ack), 0,
           "ACK 未知 status 0x04 拒绝");
    buf[1] = ESCBUS_MAINT_ERR_DECLARATION;
    eq_int(escbus_maint_decode_ack(buf, ESCBUS_MAINT_ACK_LEN, &ack), 1,
           "ACK status 0x1C 是已知错误");
    buf[1] = ESCBUS_MAINT_ERR_IO;
    eq_int(escbus_maint_decode_ack(buf, ESCBUS_MAINT_ACK_LEN, &ack), 1,
           "ACK status 0x1D 是已知错误");
    buf[1] = 0x1Eu;
    eq_int(escbus_maint_decode_ack(buf, ESCBUS_MAINT_ACK_LEN, &ack), 0,
           "ACK 未知 status 0x1E 拒绝");
    buf[1] = 0xFFu;
    eq_int(escbus_maint_decode_ack(buf, ESCBUS_MAINT_ACK_LEN, &ack), 0,
           "ACK status 0xFF 拒绝");
    memcpy(buf, escbus_gen_maint_payload[MV_ACK_LOCK], ESCBUS_MAINT_ACK_LEN);
    buf[2] = ESCBUS_ADDR_FC;
    eq_int(escbus_maint_decode_ack(buf, ESCBUS_MAINT_ACK_LEN, &ack), 0,
           "ACK node 0 拒绝");
    buf[2] = ESCBUS_ADDR_BROADCAST;
    eq_int(escbus_maint_decode_ack(buf, ESCBUS_MAINT_ACK_LEN, &ack), 0,
           "ACK 广播 node 拒绝");

    /* 编码器自己的入参校验。 */
    eq_int(escbus_maint_decode_ack(escbus_gen_maint_payload[MV_ACK_ENTER],
                                   escbus_gen_maint_payload_len[MV_ACK_ENTER], &ack), 1,
           "ACK ENTER 解码（供编码校验用）");
    eq_int(escbus_maint_encode_ack(&ack, out, (uint8_t)(ESCBUS_MAINT_ACK_LEN - 1u)), 0,
           "ACK 编码容量不足拒绝");
    ack.request = ESCBUS_TYPE_CTRL;
    eq_int(escbus_maint_encode_ack(&ack, out, ESCBUS_MAINT_ACK_LEN), 0,
           "ACK 编码拒绝非维护 request");
    ack.request = ESCBUS_TYPE_MAINT_ENTER;
    ack.status = 0x04u;
    eq_int(escbus_maint_encode_ack(&ack, out, ESCBUS_MAINT_ACK_LEN), 0,
           "ACK 编码拒绝未知 status");
    ack.status = ESCBUS_MAINT_STATUS_ACCEPTED;
    ack.node = ESCBUS_ADDR_FC;
    eq_int(escbus_maint_encode_ack(&ack, out, ESCBUS_MAINT_ACK_LEN), 0,
           "ACK 编码拒绝 node 0");
}

/* 状态阶梯与失败位：任何“ACCEPTED 就是完成了”的读法都必须失败。 */
static void test_maint_status_rule(void)
{
    eq_int(escbus_maint_status_is_failure(ESCBUS_MAINT_STATUS_ACCEPTED), 0, "ACCEPTED 不是失败");
    eq_int(escbus_maint_status_is_failure(ESCBUS_MAINT_STATUS_CRC_MATCHED), 0, "CRC_MATCHED 不是失败");
    eq_int(escbus_maint_status_is_failure(ESCBUS_MAINT_STATUS_VERIFIED), 0, "VERIFIED 不是失败");
    eq_int(escbus_maint_status_is_failure(ESCBUS_MAINT_STATUS_COMMITTED), 0, "COMMITTED 不是失败");
    eq_int(escbus_maint_status_is_failure(ESCBUS_MAINT_ERR_KIND), 1, "ERR_KIND 是失败");
    eq_int(escbus_maint_status_is_failure(ESCBUS_MAINT_ERR_NODE), 1, "ERR_NODE 是失败");
    eq_int(escbus_maint_status_is_failure(ESCBUS_MAINT_ERR_UID), 1, "ERR_UID 是失败");
    eq_int(escbus_maint_status_is_failure(ESCBUS_MAINT_ERR_STATE), 1, "ERR_STATE 是失败");
    eq_int(escbus_maint_status_is_failure(ESCBUS_MAINT_ERR_NONCE), 1, "ERR_NONCE 是失败");
    eq_int(escbus_maint_status_is_failure(ESCBUS_MAINT_ERR_TOKEN), 1, "ERR_TOKEN 是失败");
    eq_int(escbus_maint_status_is_failure(ESCBUS_MAINT_ERR_SEQUENCE), 1, "ERR_SEQUENCE 是失败");
    eq_int(escbus_maint_status_is_failure(ESCBUS_MAINT_ERR_OFFSET), 1, "ERR_OFFSET 是失败");
    eq_int(escbus_maint_status_is_failure(ESCBUS_MAINT_ERR_LENGTH), 1, "ERR_LENGTH 是失败");
    eq_int(escbus_maint_status_is_failure(ESCBUS_MAINT_ERR_RANGE), 1, "ERR_RANGE 是失败");
    eq_int(escbus_maint_status_is_failure(ESCBUS_MAINT_ERR_CRC), 1, "ERR_CRC 是失败");
    eq_int(escbus_maint_status_is_failure(ESCBUS_MAINT_ERR_MANIFEST), 1, "ERR_MANIFEST 是失败");
    eq_int(escbus_maint_status_is_failure(ESCBUS_MAINT_ERR_DECLARATION), 1,
           "ERR_DECLARATION 是失败");
    eq_int(escbus_maint_status_is_failure(ESCBUS_MAINT_ERR_IO), 1,
           "ERR_IO 是失败");

    eq_int(escbus_maint_status_known(0x04u), 0, "未知 status 0x04 不认识");
    eq_int(escbus_maint_status_known(0x0Fu), 0, "未知 status 0x0F 不认识");
    eq_int(escbus_maint_status_known(0x1Cu), 1, "status 0x1C 是已知错误");
    eq_int(escbus_maint_status_known(0x1Du), 1, "status 0x1D 是已知错误");
    eq_int(escbus_maint_status_known(0x1Eu), 0, "未知 status 0x1E 不认识");

    /* 只有 VERIFIED/COMMITTED 才越过“已提交”这条线；ACCEPTED 与 CRC_MATCHED 不越过。 */
    ok(ESCBUS_MAINT_STATUS_ACCEPTED < ESCBUS_MAINT_STATUS_VERIFIED,
       "ACCEPTED 不等于已验证");
    ok(ESCBUS_MAINT_STATUS_CRC_MATCHED < ESCBUS_MAINT_STATUS_VERIFIED,
       "CRC_MATCHED 不等于已验证");
    ok(ESCBUS_MAINT_STATUS_VERIFIED < ESCBUS_MAINT_STATUS_COMMITTED,
       "VERIFIED 与 COMMITTED 是两级");
}

/* 维护帧的寻址：只接受飞控发往本机的单播；广播维护不存在。 */
static void test_maint_addressing(void)
{
    eq_int(escbus_maint_request_for_me(ESCBUS_TYPE_MAINT_LOCK, ESCBUS_ADDR_FC, 3u, 3u), 1,
           "飞控单播到本机的 LOCK 有效");
    eq_int(escbus_maint_request_for_me(ESCBUS_TYPE_MAINT_LOCK, ESCBUS_ADDR_FC,
                                       ESCBUS_ADDR_BROADCAST, 3u), 0,
           "广播 LOCK 无效（全体锁死是飞控策略）");
    eq_int(escbus_maint_request_for_me(ESCBUS_TYPE_MAINT_LOCK, ESCBUS_ADDR_FC, 4u, 3u), 0,
           "发给别的节点的 LOCK 无效");
    eq_int(escbus_maint_request_for_me(ESCBUS_TYPE_MAINT_LOCK, 4u, 3u, 3u), 0,
           "节点发出的请求无效");
    eq_int(escbus_maint_request_for_me(ESCBUS_TYPE_CTRL, ESCBUS_ADDR_FC, 3u, 3u), 0,
           "CTRL 不是维护请求");
    eq_int(escbus_maint_request_for_me(ESCBUS_TYPE_MAINT_ACK, ESCBUS_ADDR_FC, 3u, 3u), 0,
           "ACK 不是维护请求");
    eq_int(escbus_maint_request_for_me(ESCBUS_TYPE_MAINT_LOCK, ESCBUS_ADDR_FC, 0u, 0u), 0,
           "飞控自己不接受维护请求");
}

/* 帧层：CRC 错、截断、错地址都在进入维护层之前被拒。 */
static void test_maint_frame_reject(void)
{
    escbus_rx_t rx;
    escbus_frame_t frame;
    uint8_t buf[32];
    uint8_t len;
    uint8_t i;
    int got;

    len = escbus_gen_maint_payload_len[MV_LOCK];
    memcpy(buf, escbus_gen_maint[MV_LOCK], (size_t)(len + 8u));

    /* CRC 变一位 */
    buf[len + 7u] ^= 0x01u;
    escbus_rx_reset(&rx);
    got = 0;
    for (i = 0u; i < (uint8_t)(len + 8u); i++) {
        if (escbus_feed(&rx, buf[i], &frame, 3u) == ESCBUS_OK) {
            got++;
        }
    }
    eq_int(got, 0, "维护帧 CRC 变一位后整帧拒绝");
    ok(rx.frames_bad_crc == 1u, "维护帧 CRC 错计入 bad_crc");

    /* 截断：少最后一个字节 */
    memcpy(buf, escbus_gen_maint[MV_LOCK], (size_t)(len + 8u));
    escbus_rx_reset(&rx);
    got = 0;
    for (i = 0u; i < (uint8_t)(len + 7u); i++) {
        if (escbus_feed(&rx, buf[i], &frame, 3u) == ESCBUS_OK) {
            got++;
        }
    }
    eq_int(got, 0, "截断的维护帧不产生帧");

    /* 发给别的节点：帧层按 dst 丢弃，且不产生帧 */
    memcpy(buf, escbus_gen_maint[MV_LOCK], (size_t)(len + 8u));
    frame_set_addressing(buf, len, ESCBUS_ADDR_FC, 4u);
    escbus_rx_reset(&rx);
    eq_int(escbus_feed(&rx, buf[0], &frame, 3u), ESCBUS_IN_PROGRESS, "改址后仍从头收");
    got = 0;
    for (i = 1u; i < (uint8_t)(len + 8u); i++) {
        if (escbus_feed(&rx, buf[i], &frame, 3u) == ESCBUS_OK) {
            got++;
        }
    }
    eq_int(got, 0, "发给别的节点的维护帧不被本机接受");

    /* 广播：帧层接受（它是通用广播规则），但维护入口必须拒绝 */
    memcpy(buf, escbus_gen_maint[MV_LOCK], (size_t)(len + 8u));
    frame_set_addressing(buf, len, ESCBUS_ADDR_FC, ESCBUS_ADDR_BROADCAST);
    escbus_rx_reset(&rx);
    got = 0;
    for (i = 0u; i < (uint8_t)(len + 8u); i++) {
        if (escbus_feed(&rx, buf[i], &frame, 3u) == ESCBUS_OK) {
            got++;
        }
    }
    eq_int(got, 1, "帧层按通用规则接受广播帧");
    eq_int(escbus_maint_request_for_me(frame.type, frame.src, frame.dst, 3u), 0,
           "维护入口拒绝广播帧");

    /* 本地回环：src == 本机，帧层静默丢弃 */
    memcpy(buf, escbus_gen_maint[MV_ACK_LOCK], (size_t)(escbus_gen_maint_len[MV_ACK_LOCK]));
    escbus_rx_reset(&rx);
    got = 0;
    for (i = 0u; i < escbus_gen_maint_len[MV_ACK_LOCK]; i++) {
        if (escbus_feed(&rx, buf[i], &frame, 3u) == ESCBUS_OK) {
            got++;
        }
    }
    eq_int(got, 0, "src==本机的维护帧被丢弃");
    eq_int(rx.frames_self, 1u, "维护帧回环计入 frames_self");
}

/* 紧凑格式与本语料的交叉观测。
 *
 * 注意：这里断言的是“本语料里的维护帧没有被紧凑解析器接受”，**不是**
 * 混合流隔离证明。§4.2.1 已确认：紧凑解析器没有 TYPE/dst/LEN，只要任意
 * 12 字节窗口满足 B5 EC + 保留位 0 + CRC 就会被当成一帧 CTRL。把
 * legacy 与 compact 放在同一条字节流上分派，属于运行期集成问题，必须由
 * 实际合并后的解析器测试来证明，本文件不声称已经证明。
 */
static void test_maint_compact_isolation(void)
{
    escbus_compact_rx_t crx;
    escbus_compact_ctrl_t ctrl;
    escbus_rx_t rx;
    escbus_frame_t frame;
    uint8_t i;
    int j;
    int accepted;

    /* 维护帧不能被紧凑解析器当成油门快照 */
    for (i = 0u; i < ESCBUS_GEN_MAINT_COUNT; i++) {
        accepted = 0;
        escbus_compact_rx_reset(&crx);
        for (j = 0; j < (int)escbus_gen_maint_len[i]; j++) {
            accepted += escbus_compact_feed(&crx, escbus_gen_maint[i][j], &ctrl) ? 1 : 0;
        }
        eq_int(accepted, 0, "本语料维护帧不被紧凑解析器接受（非隔离证明）");
        eq_int(escbus_decode_compact(escbus_gen_maint[i],
                                     escbus_gen_maint_len[i], &ctrl), 0,
               "本语料维护帧不能被紧凑解码器解成 CTRL");
    }

    /* 紧凑帧也进不了 legacy/maintenance 解析器 */
    escbus_rx_reset(&rx);
    accepted = 0;
    for (i = 0u; i < ESCBUS_GEN_COMPACT_LEN; i++) {
        if (escbus_feed(&rx, escbus_gen_compact[0][i], &frame, 3u) == ESCBUS_OK) {
            accepted++;
        }
    }
    eq_int(accepted, 0, "紧凑帧不产生 legacy 帧（因此进不了维护层）");

    /* 紧凑帧的字节也不能被维护载荷解码器当成请求 */
    eq_int(escbus_maint_decode_lock(escbus_gen_compact[0], 1u, &frame.type), 0,
           "紧凑帧首字节不是合法 LOCK node");
}

/* 每个 TYPE 的载荷长度都必须与文档 §6.4 的表逐项相等，且生成器语料里
 * 实际出现的 LEN 必须等于该类型的常量。ERASE 曾经写成 9（把 CRC 的两个
 * 字节算进去），这一组断言就是为了让那种错误在宿主测试里立即失败。 */
static void test_maint_payload_lengths(void)
{
    uint8_t i;
    uint8_t type;
    uint8_t want;

    eq_int(ESCBUS_MAINT_LOCK_LEN, 1u, "LOCK 载荷 1 字节");
    eq_int(ESCBUS_MAINT_HELLO_LEN, 8u, "HELLO 载荷 8 字节 (node1+uid7)");
    eq_int(ESCBUS_MAINT_ENTER_LEN, 10u, "ENTER 载荷 10 字节 (node1+uid7+nonce2)");
    eq_int(ESCBUS_MAINT_ERASE_LEN, 14u, "ERASE 载荷 14 字节 (token2+len2+crc4+origin4+abi2)");
    eq_int(ESCBUS_MAINT_TOKEN_LEN, 2u, "VERIFY/RUN 载荷 2 字节");
    eq_int(ESCBUS_MAINT_EMPTY_LEN, 0u, "ABORT/EXIT 载荷 0 字节");
    eq_int(ESCBUS_MAINT_ACK_LEN, 14u, "ACK 载荷 14 字节 (5+token2+uid7)");
    eq_int(ESCBUS_MAINT_DATA_HEADER_LEN, 8u, "DATA 头 8 字节");
    eq_int(ESCBUS_MAINT_DATA_MAX_CHUNK, 22u, "DATA 块上限 22 字节");
    eq_int(ESCBUS_MAINT_DATA_MAX_LEN, 30u, "DATA 最大载荷 30 字节");
    ok(ESCBUS_MAINT_DATA_MAX_LEN <= ESCBUS_MAX_PAYLOAD,
       "DATA 最大载荷不超过 ESCBUS_MAX_PAYLOAD");

    for (i = 0u; i < ESCBUS_GEN_MAINT_COUNT; i++) {
        type = escbus_gen_maint_type[i];
        switch (type) {
        case ESCBUS_TYPE_MAINT_LOCK:   want = ESCBUS_MAINT_LOCK_LEN;   break;
        case ESCBUS_TYPE_MAINT_HELLO:  want = ESCBUS_MAINT_HELLO_LEN;  break;
        case ESCBUS_TYPE_MAINT_ENTER:  want = ESCBUS_MAINT_ENTER_LEN;  break;
        case ESCBUS_TYPE_MAINT_ERASE:  want = ESCBUS_MAINT_ERASE_LEN;  break;
        case ESCBUS_TYPE_MAINT_DATA:
            want = (uint8_t)(ESCBUS_MAINT_DATA_HEADER_LEN +
                             escbus_gen_maint_payload[i][7]);
            break;
        case ESCBUS_TYPE_MAINT_VERIFY:
        case ESCBUS_TYPE_MAINT_RUN:    want = ESCBUS_MAINT_TOKEN_LEN;  break;
        case ESCBUS_TYPE_MAINT_ABORT:
        case ESCBUS_TYPE_MAINT_EXIT:   want = ESCBUS_MAINT_EMPTY_LEN;  break;
        case ESCBUS_TYPE_MAINT_ACK:    want = ESCBUS_MAINT_ACK_LEN;    break;
        default:                       want = 0xFFu;                   break;
        }
        eq_int(escbus_gen_maint_payload_len[i], want, "语料 LEN 等于该类型常量");
        ok(want <= ESCBUS_MAX_PAYLOAD, "该类型载荷不超过 32 字节");
    }
}

/* 每个操作只接受自己的终点状态：VERIFY 的 CRC_MATCHED 与 RUN 的 VERIFIED
 * 都不算成功，这是“CRC 相符不等于已刷写”在线格式上的落点。 */
static void test_maint_success_for(void)
{
    eq_int(escbus_maint_status_is_success_for(ESCBUS_TYPE_MAINT_LOCK,
                                              ESCBUS_MAINT_STATUS_ACCEPTED), 1,
           "LOCK 的成功状态是 ACCEPTED");
    eq_int(escbus_maint_status_is_success_for(ESCBUS_TYPE_MAINT_DATA,
                                              ESCBUS_MAINT_STATUS_ACCEPTED), 1,
           "DATA 的成功状态是 ACCEPTED");
    eq_int(escbus_maint_status_is_success_for(ESCBUS_TYPE_MAINT_ENTER,
                                              ESCBUS_MAINT_STATUS_ACCEPTED), 1,
           "ENTER 的成功状态是 ACCEPTED");
    eq_int(escbus_maint_status_is_success_for(ESCBUS_TYPE_MAINT_VERIFY,
                                              ESCBUS_MAINT_STATUS_VERIFIED), 1,
           "VERIFY 的成功状态是 VERIFIED");
    eq_int(escbus_maint_status_is_success_for(ESCBUS_TYPE_MAINT_VERIFY,
                                              ESCBUS_MAINT_STATUS_CRC_MATCHED), 0,
           "VERIFY 收到 CRC_MATCHED 还不算成功");
    eq_int(escbus_maint_status_is_success_for(ESCBUS_TYPE_MAINT_VERIFY,
                                              ESCBUS_MAINT_STATUS_ACCEPTED), 0,
           "VERIFY 收到 ACCEPTED 不算成功");
    eq_int(escbus_maint_status_is_success_for(ESCBUS_TYPE_MAINT_RUN,
                                              ESCBUS_MAINT_STATUS_COMMITTED), 1,
           "RUN 的成功状态是 COMMITTED");
    eq_int(escbus_maint_status_is_success_for(ESCBUS_TYPE_MAINT_RUN,
                                              ESCBUS_MAINT_STATUS_VERIFIED), 0,
           "RUN 收到 VERIFIED 还不算成功");
    eq_int(escbus_maint_status_is_success_for(ESCBUS_TYPE_MAINT_RUN,
                                              ESCBUS_MAINT_STATUS_ACCEPTED), 0,
           "RUN 收到 ACCEPTED 不算成功");
    eq_int(escbus_maint_status_is_success_for(ESCBUS_TYPE_MAINT_LOCK,
                                              ESCBUS_MAINT_STATUS_COMMITTED), 0,
           "LOCK 不接受 COMMITTED 作为自己的成功状态");

    /* 失败状态在任何操作下都不是成功。 */
    eq_int(escbus_maint_status_is_success_for(ESCBUS_TYPE_MAINT_VERIFY,
                                              ESCBUS_MAINT_ERR_CRC), 0,
           "VERIFY 的 ERR_CRC 不是成功");
    eq_int(escbus_maint_status_is_success_for(ESCBUS_TYPE_MAINT_DATA,
                                              ESCBUS_MAINT_ERR_TOKEN), 0,
           "DATA 的 ERR_TOKEN 不是成功");
    eq_int(escbus_maint_status_is_success_for(ESCBUS_TYPE_CTRL,
                                              ESCBUS_MAINT_STATUS_ACCEPTED), 0,
           "非维护请求没有维护成功状态");
}

/* ACK 字段组合：编码器必须拒绝会让飞控误判的组合。
 *
 * 这些规则是飞控侧匹配器的另一半：ENTER 成功签发新 token、HELLO/ENTER 成功
 * 才带 UID、LOCK/HELLO/ABORT/EXIT 不带 token、ERR_TOKEN 必须零 token。
 * 编码器只守它自己知道的规则；token 回显要由匹配器核对。 */
static void test_maint_ack_context_rules(void)
{
    escbus_maint_ack_t ack;
    uint8_t out[ESCBUS_MAINT_ACK_LEN];
    uint8_t i;

    for (i = 0u; i < ESCBUS_MAINT_ACK_LEN; i++) {
        out[i] = 0u;
    }
    memset(&ack, 0, sizeof(ack));
    ack.node = ESCBUS_GEN_MAINT_NODE;
    ack.status = ESCBUS_MAINT_STATUS_ACCEPTED;

    /* ENTER 成功必须签发新的非零 token。 */
    ack.request = ESCBUS_TYPE_MAINT_ENTER;
    memcpy(ack.uid, escbus_gen_maint_uid, 7);
    ack.token = 0u;
    eq_int(escbus_maint_encode_ack(&ack, out, ESCBUS_MAINT_ACK_LEN), 0,
           "ENTER 成功但 token 为 0 拒绝编码");
    ack.token = ESCBUS_GEN_MAINT_TOKEN;
    eq_int(escbus_maint_encode_ack(&ack, out, ESCBUS_MAINT_ACK_LEN), 1,
           "ENTER 成功且 token 非 0 可编码");

    /* HELLO 成功必须带 UID，且不带 token。 */
    ack.request = ESCBUS_TYPE_MAINT_HELLO;
    ack.token = 0u;
    memset(ack.uid, 0, 7);
    eq_int(escbus_maint_encode_ack(&ack, out, ESCBUS_MAINT_ACK_LEN), 0,
           "HELLO 成功但 UID 全 0 拒绝编码");
    memcpy(ack.uid, escbus_gen_maint_uid, 7);
    eq_int(escbus_maint_encode_ack(&ack, out, ESCBUS_MAINT_ACK_LEN), 1,
           "HELLO 成功带 UID 可编码");
    ack.token = ESCBUS_GEN_MAINT_TOKEN;
    eq_int(escbus_maint_encode_ack(&ack, out, ESCBUS_MAINT_ACK_LEN), 0,
           "HELLO 应答带 token 拒绝编码");

    /* ENTER 失败不得泄露 UID（UID 只在成功时出现）。 */
    ack.request = ESCBUS_TYPE_MAINT_ENTER;
    ack.status = ESCBUS_MAINT_ERR_UID;
    ack.token = 0u;
    memcpy(ack.uid, escbus_gen_maint_uid, 7);
    eq_int(escbus_maint_encode_ack(&ack, out, ESCBUS_MAINT_ACK_LEN), 0,
           "ENTER 失败带 UID 拒绝编码");
    memset(ack.uid, 0, 7);
    eq_int(escbus_maint_encode_ack(&ack, out, ESCBUS_MAINT_ACK_LEN), 1,
           "ENTER 失败不带 UID 可编码");

    /* LOCK / ABORT / EXIT 不带 token，也不带 UID。 */
    ack.status = ESCBUS_MAINT_STATUS_ACCEPTED;
    ack.request = ESCBUS_TYPE_MAINT_LOCK;
    ack.token = ESCBUS_GEN_MAINT_TOKEN;
    eq_int(escbus_maint_encode_ack(&ack, out, ESCBUS_MAINT_ACK_LEN), 0,
           "LOCK 应答带 token 拒绝编码");
    ack.token = 0u;
    memcpy(ack.uid, escbus_gen_maint_uid, 7);
    eq_int(escbus_maint_encode_ack(&ack, out, ESCBUS_MAINT_ACK_LEN), 0,
           "LOCK 应答带 UID 拒绝编码");
    memset(ack.uid, 0, 7);
    eq_int(escbus_maint_encode_ack(&ack, out, ESCBUS_MAINT_ACK_LEN), 1,
           "LOCK 应答不带 token/UID 可编码");
    ack.request = ESCBUS_TYPE_MAINT_EXIT;
    ack.token = ESCBUS_GEN_MAINT_TOKEN;
    eq_int(escbus_maint_encode_ack(&ack, out, ESCBUS_MAINT_ACK_LEN), 0,
           "EXIT 应答带 token 拒绝编码");

    /* 会话请求的有效应答可以回显非零 token。 */
    ack.request = ESCBUS_TYPE_MAINT_DATA;
    ack.token = ESCBUS_GEN_MAINT_TOKEN;
    ack.series = 0x01u;
    eq_int(escbus_maint_encode_ack(&ack, out, ESCBUS_MAINT_ACK_LEN), 1,
           "DATA 有效应答可回显 token");

    /* ERR_TOKEN 必须零 token，否则就是自相矛盾的应答。 */
    ack.request = ESCBUS_TYPE_MAINT_DATA;
    ack.status = ESCBUS_MAINT_ERR_TOKEN;
    ack.token = ESCBUS_GEN_MAINT_TOKEN;
    eq_int(escbus_maint_encode_ack(&ack, out, ESCBUS_MAINT_ACK_LEN), 0,
           "ERR_TOKEN 带非零 token 拒绝编码");
    ack.token = 0u;
    eq_int(escbus_maint_encode_ack(&ack, out, ESCBUS_MAINT_ACK_LEN), 1,
           "ERR_TOKEN 零 token 可编码");
}

/* --------------------------------------------------------------------------
 * 节点配发通道（PROV，文档 §6.5）
 *
 * 权威字节同样来自 gen_vectors.py。这一组测试覆盖三件事：
 *   1. 未配发节点（ESCBUS_SELF_UNASSIGNED）的地址规则；
 *   2. 五种载荷的解码/编码与生成器逐字节一致；
 *   3. 槽位哈希与延迟公式。
 * 节点侧的“谁应答、什么状态”不在这一层，见 bootloader_runtime.c /
 * bootapp_runtime_maint.c 的宿主测试。
 * -------------------------------------------------------------------------- */

#define PV_DISCOVER     0
#define PV_ANNOUNCE_0   1
#define PV_ANNOUNCE_3   2
#define PV_IDENTIFY     3
#define PV_ASSIGN       4
#define PV_ACK_IDENT    5
#define PV_ACK_ASSIGN   6
#define PV_ACK_REFUSED  7

/* 一帧生成器语料的接收方：请求是广播（收方是一个未配发节点），
 * ANNOUNCE/ACK 发给飞控（收方是 0）。 */
static uint8_t prov_receiver(uint8_t index)
{
    if (escbus_gen_prov_dst[index] == ESCBUS_ADDR_BROADCAST) {
        return (uint8_t)ESCBUS_SELF_UNASSIGNED;
    }
    return (uint8_t)ESCBUS_ADDR_FC;
}

static int feed_prov(uint8_t index, uint8_t self_addr, escbus_frame_t *out)
{
    escbus_rx_t rx;
    escbus_frame_t frame;
    int i;
    int got = 0;

    escbus_rx_reset(&rx);
    for (i = 0; i < (int)escbus_gen_prov_len[index]; i++) {
        if (escbus_feed(&rx, escbus_gen_prov[index][i], &frame, self_addr)
            == ESCBUS_OK) {
            *out = frame;
            got++;
        }
    }
    return got;
}

static void test_prov_corpus(void)
{
    escbus_frame_t frame;
    uint8_t i;

    eq_int(ESCBUS_GEN_PROV_COUNT, 8, "配发语料帧数");
    for (i = 0u; i < (uint8_t)ESCBUS_GEN_PROV_COUNT; i++) {
        eq_int(feed_prov(i, prov_receiver(i), &frame), 1, "配发语料恰好解出一帧");
        eq_int(frame.type, escbus_gen_prov_type[i], "配发语料 TYPE");
        eq_int(frame.src, escbus_gen_prov_src[i], "配发语料 src");
        eq_int(frame.dst, escbus_gen_prov_dst[i], "配发语料 dst");
        eq_int(frame.seq, escbus_gen_prov_seq[i], "配发语料 seq");
        eq_int(frame.len, escbus_gen_prov_payload_len[i], "配发语料 LEN");
        ok(memcmp(frame.payload, escbus_gen_prov_payload[i],
                  (size_t)frame.len) == 0, "配发语料载荷逐字节一致");
        eq_int(escbus_prov_is_type((uint8_t)frame.type), 1, "TYPE 落在配发区间");
        ok(frame.len <= ESCBUS_MAX_PAYLOAD, "配发载荷不超过 32 字节");
    }

    /* TYPE 区间必须与维护区间分开：任何一边的 is_* 都不能覆盖另一边。 */
    for (i = 0u; i < (uint8_t)ESCBUS_GEN_PROV_COUNT; i++) {
        eq_int(escbus_maint_is_type(escbus_gen_prov_type[i]), 0,
               "配发 TYPE 不属于维护区间");
    }
    eq_int(escbus_prov_is_type(ESCBUS_TYPE_MAINT_ACK), 0, "维护 ACK 不属于配发区间");
    eq_int(escbus_prov_is_type(ESCBUS_TYPE_CTRL), 0, "CTRL 不属于配发区间");
    eq_int(escbus_prov_is_request(ESCBUS_TYPE_PROV_ACK), 0, "ACK 不是请求");
    eq_int(escbus_prov_is_request(ESCBUS_TYPE_PROV_DISCOVER), 1, "DISCOVER 是请求");
    eq_int(escbus_prov_is_request(ESCBUS_TYPE_PROV_ASSIGN), 1, "ASSIGN 是请求");
}

/* 未配发节点的地址规则：只收飞控的广播，单播与 0x0E 回环一律丢弃。 */
static void test_prov_unassigned_addressing(void)
{
    escbus_rx_t rx;
    escbus_frame_t frame;
    uint8_t unicast[ESCBUS_GEN_PROV_MAX_LEN];
    uint8_t echo[ESCBUS_GEN_PROV_MAX_LEN];
    uint8_t len;
    escbus_status_t status;

    /* 1. 飞控广播被接受 */
    eq_int(feed_prov(PV_DISCOVER, (uint8_t)ESCBUS_SELF_UNASSIGNED, &frame), 1,
           "未配发节点接受飞控的 PROV_DISCOVER 广播");

    /* 2. 单播（哪怕是发给 0x0E）被丢弃，且不是被当成回环 */
    len = escbus_gen_prov_len[PV_DISCOVER];
    memcpy(unicast, escbus_gen_prov[PV_DISCOVER], (size_t)len);
    frame_set_addressing(unicast, escbus_gen_prov_payload_len[PV_DISCOVER],
                         ESCBUS_ADDR_FC, ESCBUS_ADDR_UNASSIGNED);
    escbus_rx_reset(&rx);
    status = ESCBUS_IN_PROGRESS;
    {
        int i;
        for (i = 0; i < (int)len; i++) {
            status = escbus_feed(&rx, unicast[i], &frame,
                                 (uint8_t)ESCBUS_SELF_UNASSIGNED);
        }
    }
    eq_int(status, ESCBUS_ERR_ADDRESS, "未配发节点丢弃单播");

    /* 3. 单播给某个真实节点也被丢弃 */
    memcpy(unicast, escbus_gen_prov[PV_DISCOVER], (size_t)len);
    frame_set_addressing(unicast, escbus_gen_prov_payload_len[PV_DISCOVER],
                         ESCBUS_ADDR_FC, 3u);
    escbus_rx_reset(&rx);
    for (frame.len = 0u, status = ESCBUS_IN_PROGRESS;
         frame.len < len; frame.len++) {
        status = escbus_feed(&rx, unicast[frame.len], &frame,
                             (uint8_t)ESCBUS_SELF_UNASSIGNED);
    }
    eq_int(status, ESCBUS_ERR_ADDRESS, "未配发节点丢弃指向节点 3 的单播");

    /* 4. src=0x0E 的自身回环：广播也一样丢弃，并计入 frames_self */
    len = escbus_gen_prov_len[PV_ANNOUNCE_0];
    memcpy(echo, escbus_gen_prov[PV_ANNOUNCE_0], (size_t)len);
    frame_set_addressing(echo, escbus_gen_prov_payload_len[PV_ANNOUNCE_0],
                         ESCBUS_ADDR_UNASSIGNED, ESCBUS_ADDR_BROADCAST);
    escbus_rx_reset(&rx);
    for (frame.len = 0u, status = ESCBUS_IN_PROGRESS;
         frame.len < len; frame.len++) {
        status = escbus_feed(&rx, echo[frame.len], &frame,
                             (uint8_t)ESCBUS_SELF_UNASSIGNED);
    }
    eq_int(status, ESCBUS_ERR_SELF, "未配发节点把 src=0x0E 当自身回环");
    eq_int(rx.frames_self, 1, "未配发节点的 frames_self 计数");

    /* 5. 飞控侧接收（self=0）不受影响：dst=0 的单播照样接受 */
    eq_int(feed_prov(PV_ACK_IDENT, (uint8_t)ESCBUS_ADDR_FC, &frame), 1,
           "飞控侧接收仍然接受 dst=0 的 PROV_ACK");
    eq_int(frame.type, ESCBUS_TYPE_PROV_ACK, "飞控侧收到的 TYPE 是 PROV_ACK");

    /* 6. 已配发节点不接受广播的 DISCOVER 之外的地址：节点 3 收到
     *    指向节点 4 的报警帧时丢弃。 */
    len = escbus_gen_prov_len[PV_ASSIGN];
    memcpy(unicast, escbus_gen_prov[PV_ASSIGN], (size_t)len);
    frame_set_addressing(unicast, escbus_gen_prov_payload_len[PV_ASSIGN],
                         ESCBUS_ADDR_FC, 4u);
    escbus_rx_reset(&rx);
    for (frame.len = 0u, status = ESCBUS_IN_PROGRESS;
         frame.len < len; frame.len++) {
        status = escbus_feed(&rx, unicast[frame.len], &frame, 3u);
    }
    eq_int(status, ESCBUS_ERR_ADDRESS, "节点 3 丢弃指向节点 4 的单播");
}

static void test_prov_decoders(void)
{
    escbus_prov_discover_t discover;
    escbus_prov_identify_t identify;
    escbus_prov_assign_t assign;
    escbus_prov_ack_t ack;
    escbus_prov_announce_t announce;
    uint8_t i;

    /* DISCOVER */
    eq_int(escbus_prov_decode_discover(escbus_gen_prov_payload[PV_DISCOVER],
                                       ESCBUS_GEN_PROV_DISCOVER_LEN, &discover),
           1, "DISCOVER 解码");
    eq_int(discover.seed, ESCBUS_GEN_PROV_SEED, "DISCOVER seed");
    eq_int(discover.slot_count, ESCBUS_GEN_PROV_SLOT_COUNT, "DISCOVER slot_count");
    eq_int(discover.slot_ms, ESCBUS_GEN_PROV_SLOT_MS, "DISCOVER slot_ms");

    /* ANNOUNCE：未配发（current_node 0, mode 1）与已配发（3, mode 2）两态 */
    eq_int(escbus_prov_decode_announce(escbus_gen_prov_payload[PV_ANNOUNCE_0],
                                       ESCBUS_GEN_PROV_ANNOUNCE_LEN, &announce),
           1, "ANNOUNCE 解码（未配发）");
    eq_int(announce.current_node, 0, "ANNOUNCE current_node 0");
    eq_int(announce.mode, ESCBUS_GEN_PROV_MODE_BOOTLOADER, "ANNOUNCE mode=1");
    for (i = 0u; i < 7u; i++) {
        eq_int(announce.uid[i], escbus_gen_prov_uid[i], "ANNOUNCE uid 逐字节");
    }
    eq_int(escbus_prov_decode_announce(escbus_gen_prov_payload[PV_ANNOUNCE_3],
                                       ESCBUS_GEN_PROV_ANNOUNCE_LEN, &announce),
           1, "ANNOUNCE 解码（已配发）");
    eq_int(announce.current_node, ESCBUS_GEN_MAINT_NODE, "ANNOUNCE current_node 3");
    eq_int(announce.mode, ESCBUS_GEN_PROV_MODE_BOOTAPP, "ANNOUNCE mode=2");

    /* IDENTIFY */
    eq_int(escbus_prov_decode_identify(escbus_gen_prov_payload[PV_IDENTIFY],
                                       ESCBUS_GEN_PROV_IDENTIFY_LEN, &identify),
           1, "IDENTIFY 解码");
    eq_int(identify.duration_100ms, ESCBUS_GEN_PROV_DURATION, "IDENTIFY duration");
    for (i = 0u; i < 7u; i++) {
        eq_int(identify.uid[i], escbus_gen_prov_uid[i], "IDENTIFY uid 逐字节");
    }

    /* ASSIGN */
    eq_int(escbus_prov_decode_assign(escbus_gen_prov_payload[PV_ASSIGN],
                                     ESCBUS_GEN_PROV_ASSIGN_LEN, &assign),
           1, "ASSIGN 解码");
    eq_int(assign.new_node, ESCBUS_GEN_PROV_NEW_NODE, "ASSIGN new_node");
    for (i = 0u; i < 7u; i++) {
        eq_int(assign.uid[i], escbus_gen_prov_uid[i], "ASSIGN uid 逐字节");
    }

    /* ACK 三态：identify ok / assign ok / assign refused */
    eq_int(escbus_prov_decode_ack(escbus_gen_prov_payload[PV_ACK_IDENT],
                                  ESCBUS_GEN_PROV_ACK_LEN, &ack), 1,
           "PROV_ACK identify 解码");
    eq_int(ack.request, ESCBUS_TYPE_PROV_IDENTIFY, "ACK request=IDENTIFY");
    eq_int(ack.status, ESCBUS_PROV_STATUS_OK, "ACK status=OK");
    eq_int(ack.request_seq, 0x73, "ACK request_seq 回显");
    eq_int(ack.assigned_node, 0, "ACK assigned_node 0");

    eq_int(escbus_prov_decode_ack(escbus_gen_prov_payload[PV_ACK_ASSIGN],
                                  ESCBUS_GEN_PROV_ACK_LEN, &ack), 1,
           "PROV_ACK assign ok 解码");
    eq_int(ack.request, ESCBUS_TYPE_PROV_ASSIGN, "ACK request=ASSIGN");
    eq_int(ack.status, ESCBUS_PROV_STATUS_OK, "ACK assign status=OK");
    eq_int(ack.assigned_node, ESCBUS_GEN_PROV_NEW_NODE, "ACK assigned_node 4");

    eq_int(escbus_prov_decode_ack(escbus_gen_prov_payload[PV_ACK_REFUSED],
                                  ESCBUS_GEN_PROV_ACK_LEN, &ack), 1,
           "PROV_ACK assign refused 解码");
    eq_int(ack.status, ESCBUS_PROV_ERR_STATE, "ACK refused status=ERR_STATE");
    eq_int(ack.assigned_node, 0, "ACK refused assigned_node 0");

    /* 状态码：0..3 已知，其余一律拒绝 */
    eq_int(escbus_prov_status_known(ESCBUS_PROV_STATUS_OK), 1, "status 0 已知");
    eq_int(escbus_prov_status_known(ESCBUS_PROV_ERR_ARG), 1, "status 1 已知");
    eq_int(escbus_prov_status_known(ESCBUS_PROV_ERR_STATE), 1, "status 2 已知");
    eq_int(escbus_prov_status_known(ESCBUS_PROV_ERR_FLASH), 1, "status 3 已知");
    eq_int(escbus_prov_status_known(4u), 0, "status 4 未知");
    eq_int(escbus_prov_status_known(0x10u), 0, "维护失败位不是配发状态");
}

static void test_prov_encoders(void)
{
    escbus_prov_announce_t announce;
    escbus_prov_ack_t ack;
    uint8_t out[ESCBUS_MAX_PAYLOAD];
    uint8_t i;

    for (i = 0u; i < 7u; i++) {
        announce.uid[i] = escbus_gen_prov_uid[i];
    }
    announce.current_node = 0u;
    announce.mode = (uint8_t)ESCBUS_GEN_PROV_MODE_BOOTLOADER;
    eq_int(escbus_prov_encode_announce(&announce, out, ESCBUS_PROV_ANNOUNCE_LEN),
           1, "ANNOUNCE 编码");
    ok(memcmp(out, escbus_gen_prov_payload[PV_ANNOUNCE_0],
              (size_t)ESCBUS_GEN_PROV_ANNOUNCE_LEN) == 0,
       "ANNOUNCE 编码与生成器逐字节一致");
    announce.current_node = ESCBUS_GEN_MAINT_NODE;
    announce.mode = (uint8_t)ESCBUS_GEN_PROV_MODE_BOOTAPP;
    eq_int(escbus_prov_encode_announce(&announce, out, ESCBUS_PROV_ANNOUNCE_LEN),
           1, "ANNOUNCE 编码（已配发）");
    ok(memcmp(out, escbus_gen_prov_payload[PV_ANNOUNCE_3],
              (size_t)ESCBUS_GEN_PROV_ANNOUNCE_LEN) == 0,
       "ANNOUNCE（已配发）与生成器逐字节一致");

    for (i = 0u; i < 7u; i++) {
        ack.uid[i] = escbus_gen_prov_uid[i];
    }
    ack.request = ESCBUS_TYPE_PROV_IDENTIFY;
    ack.status = ESCBUS_PROV_STATUS_OK;
    ack.request_seq = 0x73u;
    ack.assigned_node = 0u;
    eq_int(escbus_prov_encode_ack(&ack, out, ESCBUS_PROV_ACK_LEN), 1,
           "PROV_ACK 编码（identify）");
    ok(memcmp(out, escbus_gen_prov_payload[PV_ACK_IDENT],
              (size_t)ESCBUS_GEN_PROV_ACK_LEN) == 0,
       "PROV_ACK（identify）与生成器逐字节一致");

    ack.request = ESCBUS_TYPE_PROV_ASSIGN;
    ack.request_seq = 0x74u;
    ack.assigned_node = (uint8_t)ESCBUS_GEN_PROV_NEW_NODE;
    eq_int(escbus_prov_encode_ack(&ack, out, ESCBUS_PROV_ACK_LEN), 1,
           "PROV_ACK 编码（assign ok）");
    ok(memcmp(out, escbus_gen_prov_payload[PV_ACK_ASSIGN],
              (size_t)ESCBUS_GEN_PROV_ACK_LEN) == 0,
       "PROV_ACK（assign ok）与生成器逐字节一致");

    ack.status = ESCBUS_PROV_ERR_STATE;
    ack.assigned_node = 0u;
    eq_int(escbus_prov_encode_ack(&ack, out, ESCBUS_PROV_ACK_LEN), 1,
           "PROV_ACK 编码（refused）");
    ok(memcmp(out, escbus_gen_prov_payload[PV_ACK_REFUSED],
              (size_t)ESCBUS_GEN_PROV_ACK_LEN) == 0,
       "PROV_ACK（refused）与生成器逐字节一致");
}

static void test_prov_reject_fields(void)
{
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    escbus_prov_discover_t discover;
    escbus_prov_identify_t identify;
    escbus_prov_assign_t assign;
    escbus_prov_announce_t announce;
    escbus_prov_ack_t ack;
    uint8_t out[ESCBUS_MAX_PAYLOAD];
    uint8_t i;

    /* DISCOVER：长度不对、范围越界、全 0 都是非法 */
    memcpy(payload, escbus_gen_prov_payload[PV_DISCOVER],
           (size_t)ESCBUS_GEN_PROV_DISCOVER_LEN);
    eq_int(escbus_prov_decode_discover(payload,
                                       ESCBUS_GEN_PROV_DISCOVER_LEN - 1u,
                                       &discover), 0, "DISCOVER 长度少 1 被拒");
    eq_int(escbus_prov_decode_discover(payload,
                                       ESCBUS_GEN_PROV_DISCOVER_LEN + 1u,
                                       &discover), 0, "DISCOVER 长度多 1 被拒");
    payload[2] = 0u;
    eq_int(escbus_prov_decode_discover(payload, ESCBUS_GEN_PROV_DISCOVER_LEN,
                                       &discover), 0, "slot_count 0 被拒");
    payload[2] = 33u;
    eq_int(escbus_prov_decode_discover(payload, ESCBUS_GEN_PROV_DISCOVER_LEN,
                                       &discover), 0, "slot_count 33 被拒");
    payload[2] = (uint8_t)ESCBUS_PROV_SLOT_MAX;
    eq_int(escbus_prov_decode_discover(payload, ESCBUS_GEN_PROV_DISCOVER_LEN,
                                       &discover), 1, "slot_count 32 接受");
    payload[3] = 0u;
    eq_int(escbus_prov_decode_discover(payload, ESCBUS_GEN_PROV_DISCOVER_LEN,
                                       &discover), 0, "slot_ms 0 被拒");
    payload[3] = 21u;
    eq_int(escbus_prov_decode_discover(payload, ESCBUS_GEN_PROV_DISCOVER_LEN,
                                       &discover), 0, "slot_ms 21 被拒");

    /* IDENTIFY：全 0 UID、时长越界、保留字节非 0 */
    memcpy(payload, escbus_gen_prov_payload[PV_IDENTIFY],
           (size_t)ESCBUS_GEN_PROV_IDENTIFY_LEN);
    payload[0] = payload[1] = payload[2] = payload[3] = 0u;
    payload[4] = payload[5] = payload[6] = 0u;
    eq_int(escbus_prov_decode_identify(payload, ESCBUS_GEN_PROV_IDENTIFY_LEN,
                                       &identify), 0, "IDENTIFY 全 0 UID 被拒");
    memcpy(payload, escbus_gen_prov_payload[PV_IDENTIFY],
           (size_t)ESCBUS_GEN_PROV_IDENTIFY_LEN);
    payload[7] = 0u;
    eq_int(escbus_prov_decode_identify(payload, ESCBUS_GEN_PROV_IDENTIFY_LEN,
                                       &identify), 0, "IDENTIFY duration 0 被拒");
    payload[7] = 51u;
    eq_int(escbus_prov_decode_identify(payload, ESCBUS_GEN_PROV_IDENTIFY_LEN,
                                       &identify), 0, "IDENTIFY duration 51 被拒");
    payload[7] = (uint8_t)ESCBUS_PROV_DURATION_MAX;
    eq_int(escbus_prov_decode_identify(payload, ESCBUS_GEN_PROV_IDENTIFY_LEN,
                                       &identify), 1, "IDENTIFY duration 50 接受");
    payload[8] = 1u;
    eq_int(escbus_prov_decode_identify(payload, ESCBUS_GEN_PROV_IDENTIFY_LEN,
                                       &identify), 0, "IDENTIFY 保留字节非 0 被拒");

    /* ASSIGN：new_node 0 / 7、全 0 UID */
    memcpy(payload, escbus_gen_prov_payload[PV_ASSIGN],
           (size_t)ESCBUS_GEN_PROV_ASSIGN_LEN);
    payload[7] = 0u;
    eq_int(escbus_prov_decode_assign(payload, ESCBUS_GEN_PROV_ASSIGN_LEN,
                                     &assign), 0, "ASSIGN new_node 0 被拒");
    payload[7] = 7u;
    eq_int(escbus_prov_decode_assign(payload, ESCBUS_GEN_PROV_ASSIGN_LEN,
                                     &assign), 0, "ASSIGN new_node 7 被拒");
    payload[7] = 6u;
    eq_int(escbus_prov_decode_assign(payload, ESCBUS_GEN_PROV_ASSIGN_LEN,
                                     &assign), 1, "ASSIGN new_node 6 接受");
    payload[8] = 1u;
    eq_int(escbus_prov_decode_assign(payload, ESCBUS_GEN_PROV_ASSIGN_LEN,
                                     &assign), 0, "ASSIGN 保留字节非 0 被拒");

    /* ANNOUNCE：mode 0/3、current_node 7、保留字节非 0 */
    memcpy(payload, escbus_gen_prov_payload[PV_ANNOUNCE_3],
           (size_t)ESCBUS_GEN_PROV_ANNOUNCE_LEN);
    payload[8] = 0u;
    eq_int(escbus_prov_decode_announce(payload, ESCBUS_GEN_PROV_ANNOUNCE_LEN,
                                       &announce), 0, "ANNOUNCE mode 0 被拒");
    payload[8] = 3u;
    eq_int(escbus_prov_decode_announce(payload, ESCBUS_GEN_PROV_ANNOUNCE_LEN,
                                       &announce), 0, "ANNOUNCE mode 3 被拒");
    memcpy(payload, escbus_gen_prov_payload[PV_ANNOUNCE_3],
           (size_t)ESCBUS_GEN_PROV_ANNOUNCE_LEN);
    payload[7] = 7u;
    eq_int(escbus_prov_decode_announce(payload, ESCBUS_GEN_PROV_ANNOUNCE_LEN,
                                       &announce), 0, "ANNOUNCE current_node 7 被拒");
    memcpy(payload, escbus_gen_prov_payload[PV_ANNOUNCE_3],
           (size_t)ESCBUS_GEN_PROV_ANNOUNCE_LEN);
    payload[9] = 1u;
    eq_int(escbus_prov_decode_announce(payload, ESCBUS_GEN_PROV_ANNOUNCE_LEN,
                                       &announce), 0, "ANNOUNCE 保留字节非 0 被拒");

    /* ACK：DISCOVER 不可被应答、未知状态、assigned_node 越界 */
    memcpy(payload, escbus_gen_prov_payload[PV_ACK_ASSIGN],
           (size_t)ESCBUS_GEN_PROV_ACK_LEN);
    payload[0] = ESCBUS_TYPE_PROV_DISCOVER;
    eq_int(escbus_prov_decode_ack(payload, ESCBUS_GEN_PROV_ACK_LEN, &ack), 0,
           "ACK request=DISCOVER 被拒");
    payload[0] = ESCBUS_TYPE_PROV_ASSIGN;
    payload[1] = 4u;
    eq_int(escbus_prov_decode_ack(payload, ESCBUS_GEN_PROV_ACK_LEN, &ack), 0,
           "ACK status 4 被拒");
    payload[1] = ESCBUS_PROV_STATUS_OK;
    payload[10] = 7u;
    eq_int(escbus_prov_decode_ack(payload, ESCBUS_GEN_PROV_ACK_LEN, &ack), 0,
           "ACK assigned_node 7 被拒");

    /* 编码器同样守门：容量不足、非法组合一律不编码 */
    for (i = 0u; i < 7u; i++) {
        announce.uid[i] = escbus_gen_prov_uid[i];
    }
    announce.current_node = 0u;
    announce.mode = (uint8_t)ESCBUS_PROV_MODE_BOOTLOADER;
    eq_int(escbus_prov_encode_announce(&announce, out,
                                       ESCBUS_PROV_ANNOUNCE_LEN - 1u), 0,
           "ANNOUNCE 编码容量不足被拒");
    announce.mode = 0u;
    eq_int(escbus_prov_encode_announce(&announce, out, ESCBUS_PROV_ANNOUNCE_LEN),
           0, "ANNOUNCE 编码拒绝 mode 0");
    announce.mode = (uint8_t)ESCBUS_PROV_MODE_BOOTAPP;
    announce.current_node = 7u;
    eq_int(escbus_prov_encode_announce(&announce, out, ESCBUS_PROV_ANNOUNCE_LEN),
           0, "ANNOUNCE 编码拒绝 current_node 7");

    for (i = 0u; i < 7u; i++) {
        ack.uid[i] = escbus_gen_prov_uid[i];
    }
    ack.request = ESCBUS_TYPE_PROV_ASSIGN;
    ack.status = ESCBUS_PROV_STATUS_OK;
    ack.request_seq = 0u;
    ack.assigned_node = 0u;
    eq_int(escbus_prov_encode_ack(&ack, out, ESCBUS_PROV_ACK_LEN - 1u), 0,
           "PROV_ACK 编码容量不足被拒");
    ack.request = ESCBUS_TYPE_PROV_DISCOVER;
    eq_int(escbus_prov_encode_ack(&ack, out, ESCBUS_PROV_ACK_LEN), 0,
           "PROV_ACK 编码拒绝 DISCOVER");
    ack.request = ESCBUS_TYPE_PROV_ASSIGN;
    ack.uid[0] = 0u;
    for (i = 1u; i < 7u; i++) {
        ack.uid[i] = 0u;
    }
    eq_int(escbus_prov_encode_ack(&ack, out, ESCBUS_PROV_ACK_LEN), 0,
           "PROV_ACK 编码拒绝全 0 UID");
}

static void test_prov_slot(void)
{
    /* Two fixture identities that differ only in the last UID byte.  A hash
     * that degenerated to a constant would give them the same slot. */
    static const uint8_t uid_b[7] = {
        0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u, 0x78u
    };

    eq_int(escbus_prov_slot(escbus_gen_prov_uid, ESCBUS_GEN_PROV_SEED,
                            ESCBUS_GEN_PROV_SLOT_COUNT),
           ESCBUS_GEN_PROV_SLOT, "槽位哈希与生成器一致");
    eq_int(escbus_prov_slot(escbus_gen_prov_uid, ESCBUS_GEN_PROV_SEED, 32u),
           ESCBUS_GEN_PROV_SLOT32, "32 槽的槽位与生成器一致");
    eq_int(escbus_prov_slot(escbus_gen_prov_uid, ESCBUS_GEN_PROV_SEED, 1u), 0,
           "1 槽只有 0 号");
    eq_int(escbus_prov_slot(escbus_gen_prov_uid, ESCBUS_GEN_PROV_SEED, 0u), 0,
           "0 槽返回 0");
    eq_int(escbus_prov_slot(NULL, ESCBUS_GEN_PROV_SEED, 6u), 0,
           "空 UID 指针返回 0");

    eq_int(escbus_prov_announce_delay_us(escbus_gen_prov_uid,
                                         ESCBUS_GEN_PROV_SEED,
                                         ESCBUS_GEN_PROV_SLOT_COUNT,
                                         ESCBUS_GEN_PROV_SLOT_MS),
           (long)ESCBUS_GEN_PROV_DELAY_US, "ANNOUNCE 延迟与生成器一致");
    eq_int(escbus_prov_announce_delay_us(escbus_gen_prov_uid,
                                         ESCBUS_GEN_PROV_SEED, 1u, 20u),
           1000, "0 号槽的延迟是 1000 us");

    /* 槽位必须随 UID 变化：同一 seed 下不同 UID 不应落在同一个槽。
     * 只断言“不是常量”，不断言具体分布（分布没有实测依据）。 */
    ok(escbus_prov_slot(escbus_gen_prov_uid, ESCBUS_GEN_PROV_SEED, 32u)
       != escbus_prov_slot(uid_b, ESCBUS_GEN_PROV_SEED, 32u),
       "不同 UID 得到不同槽位");
}

int main(void)
{
    test_crc();
    test_ctrl_frame();
    test_ctrl_disarm();
    test_throttle();
    test_self_loopback();
    test_broadcast();
    test_bad_crc();
    test_bad_length();
    test_resync();
    test_bad_version();
    test_reserved_flags();
    test_poll_budget();
    test_back_to_back();
    test_zero_length();
    test_tel_encode();
    test_tel_encode_fields();
    test_tel_last_seq_wins();
    test_tel_bad_address();
    test_tx_segmented();
    test_tx_waits_for_can_write();
    test_tx_slow_uart();
    test_tx_idle();

    test_compact_decode();
    test_compact_flags();
    test_compact_crc();
    test_compact_stream();
    test_compact_noise();
    test_compact_seq_policy();
    test_compact_inside_legacy_mgmt();
    test_compact_for_node();

    test_maint_corpus();
    test_maint_payload_lengths();
    test_maint_decode_requests();
    test_maint_reject_lengths();
    test_maint_reject_fields();
    test_maint_ack();
    test_maint_ack_context_rules();
    test_maint_status_rule();
    test_maint_success_for();
    test_maint_addressing();
    test_maint_frame_reject();
    test_maint_compact_isolation();

    test_prov_corpus();
    test_prov_unassigned_addressing();
    test_prov_decoders();
    test_prov_encoders();
    test_prov_reject_fields();
    test_prov_slot();

    printf("\n%d checks, %d failure(s)\n", checks, failures);
    return failures ? 1 : 0;
}
