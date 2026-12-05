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
    /* DMA 路径的两个计时字段必须被复位清掉：一个残留的 stall 计数会在
     * 上电后第一次诊断里被误读成“DMA 没跑起来”。 */
    eq_int(tx.stalled, 0, "reset 清 stalled");
    eq_int(tx.wait_ticks, 0, "reset 清 wait_ticks");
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

    printf("\n%d checks, %d failure(s)\n", checks, failures);
    return failures ? 1 : 0;
}
