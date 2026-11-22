/*
 * Host tests for the running application's maintenance entry.
 *
 * These tests compile firmware/BootApp/Src/bootapp_runtime_maint.c itself,
 * together with the real legacy ESC Bus parser/encoder (firmware/Src/escbus.c).
 * Requests are built as wire bytes and fed one byte at a time through the real
 * escbus_feed() state machine, so the frame check, the version bits, the
 * src/dst packing and the R30 own-echo rule are all exercised.  The ACK the
 * module transmits is parsed back with a second real parser and decoded with
 * escbus_maint_decode_ack(), so the reply bytes are proven end to end rather
 * than by inspecting the module's own structures.
 *
 * The three hardware actions are fixtures: the safe-output confirmation, the
 * frame transport and the mailbox-plus-reset hand-off.  That is the whole
 * point of the injected boundary -- the decision logic runs unchanged on the
 * host and on the C251 target.
 */

#include <stdio.h>

#include "bootapp_runtime_maint.h"

#define LOCAL_NODE          3u
#define OTHER_NODE          4u
#define SESSION_NONCE       0x1234u
#define IMAGE_LENGTH        64u
#define IMAGE_CRC32         0xDEADBEEFul

static uint8_t local_uid[7] = {
    0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u, 0x77u
};

static uint8_t other_uid[7] = {
    0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u, 0x78u
};

static int checks;
static int failures;

static void check_impl(int condition, const char *text, int line)
{
    checks++;
    if (!condition) {
        failures++;
        printf("FAIL line %d: %s\n", line, text);
    }
}

static void check_value(unsigned long actual, unsigned long expected,
                        int line)
{
    checks++;
    if (actual != expected) {
        failures++;
        printf("FAIL line %d: %lu, expected %lu\n", line, actual, expected);
    }
}

#define CHECK(condition) check_impl((condition), #condition, __LINE__)
/* Compare through unsigned long so the check accepts a uint8_t field, a
 * uint16_t ACK token and an int fixture counter without a narrowing cast. */
#define CHECK_U8(actual, expected) \
    check_value((unsigned long)(actual), (unsigned long)(expected), __LINE__)

/* ---- Fixtures for the injected hardware boundary ---- */

static struct {
    int tx_count;
    int tx_fail;
    int safe_calls;
    uint8_t safe_result;
    int save_calls;
    uint8_t save_result;
    uint8_t save_node;
    int led_calls;
    uint8_t led_state;
    uint8_t save_node_was_set;   /* 1 when a save was requested */
    int enter_count;
    uint8_t enter_node;
    uint8_t enter_uid[7];
    uint16_t enter_nonce;
    uint8_t enter_seq;
    uint8_t bytes[BOOTAPP_RUNTIME_MAINT_FRAME_LEN];
    uint8_t length;
} fixture;

static void fixture_reset(void)
{
    uint8_t index;

    fixture.tx_count = 0;
    fixture.tx_fail = 0;
    fixture.safe_calls = 0;
    fixture.safe_result = 1u;
    fixture.save_calls = 0;
    fixture.save_result = 1u;
    fixture.save_node = 0u;
    fixture.save_node_was_set = 0u;
    fixture.led_calls = 0;
    fixture.led_state = 0u;
    fixture.enter_count = 0;
    fixture.enter_node = 0u;
    fixture.enter_nonce = 0u;
    fixture.enter_seq = 0u;
    fixture.length = 0u;
    for (index = 0u; index < 7u; index++) {
        fixture.enter_uid[index] = 0u;
    }
    for (index = 0u; index < (uint8_t)BOOTAPP_RUNTIME_MAINT_FRAME_LEN;
         index++) {
        fixture.bytes[index] = 0u;
    }
}

static uint8_t fixture_safe_outputs(void *context)
{
    (void)context;
    fixture.safe_calls++;
    return fixture.safe_result;
}

static uint8_t fixture_tx_frame(void *context, const uint8_t *bytes,
                                uint8_t length)
{
    uint8_t index;

    (void)context;
    fixture.tx_count++;
    fixture.length = length;
    for (index = 0u; index < length; index++) {
        fixture.bytes[index] = bytes[index];
    }
    return (uint8_t)(fixture.tx_fail != 0 ? 0u : 1u);
}

static void fixture_enter(void *context, uint8_t node, const uint8_t uid[7],
                          uint16_t nonce, uint8_t frame_seq)
{
    uint8_t index;

    (void)context;
    fixture.enter_count++;
    fixture.enter_node = node;
    fixture.enter_nonce = nonce;
    fixture.enter_seq = frame_seq;
    for (index = 0u; index < 7u; index++) {
        fixture.enter_uid[index] = uid[index];
    }
}

/* PROV_ASSIGN: the identity page write.  One flag makes it fail so the
 * PROV_ERR_FLASH path can be asserted. */
static uint8_t fixture_save_node_id(void *context, uint8_t node_id)
{
    (void)context;
    fixture.save_calls++;
    fixture.save_node = node_id;
    fixture.save_node_was_set = 1u;
    return fixture.save_result;
}

static void fixture_led_set(void *context, uint8_t on)
{
    (void)context;
    fixture.led_calls++;
    fixture.led_state = on;
}

static bootapp_runtime_maint_ops_t make_ops(void)
{
    bootapp_runtime_maint_ops_t ops;

    ops.context = 0;
    ops.confirm_safe_outputs = fixture_safe_outputs;
    ops.tx_frame = fixture_tx_frame;
    ops.write_mailbox_and_reset = fixture_enter;
    ops.save_node_id = fixture_save_node_id;
    ops.led_set = fixture_led_set;
    return ops;
}

static uint8_t fail_safe_outputs(void *context)
{
    (void)context;
    fixture.safe_calls++;
    return 0u;
}

static bootapp_runtime_maint_ops_t make_failing_safe_ops(void)
{
    bootapp_runtime_maint_ops_t ops;

    ops = make_ops();
    ops.confirm_safe_outputs = fail_safe_outputs;
    return ops;
}

static bootapp_runtime_maint_ops_t make_no_tx_ops(void)
{
    bootapp_runtime_maint_ops_t ops;

    ops = make_ops();
    ops.tx_frame = 0;
    return ops;
}

/* ---- Peer (flight-controller side) wire encoder ---- */

static uint8_t peer_build(uint8_t *frame, uint8_t src, uint8_t dst,
                          uint8_t type, uint8_t seq,
                          const uint8_t *payload, uint8_t len)
{
    uint16_t crc;
    uint8_t index;

    frame[0] = ESCBUS_SYNC0;
    frame[1] = ESCBUS_SYNC1;
    frame[2] = (uint8_t)((ESCBUS_VERSION << ESCBUS_VERSION_SHIFT) | type);
    frame[3] = (uint8_t)(((src & 0x0Fu) << 4) | (dst & 0x0Fu));
    frame[4] = seq;
    frame[5] = len;
    for (index = 0u; index < len; index++) {
        frame[ESCBUS_HEADER_LEN + index] = payload[index];
    }
    crc = escbus_crc16(&frame[2], (uint8_t)(4u + len));
    frame[ESCBUS_HEADER_LEN + len] = (uint8_t)(crc >> 8);
    frame[ESCBUS_HEADER_LEN + len + 1u] = (uint8_t)(crc & 0xFFu);
    return (uint8_t)(ESCBUS_HEADER_LEN + len + ESCBUS_CRC_LEN);
}

static uint8_t payload_lock(uint8_t *out, uint8_t node)
{
    out[0] = node;
    return ESCBUS_MAINT_LOCK_LEN;
}

static uint8_t payload_hello(uint8_t *out, uint8_t node, const uint8_t *uid)
{
    uint8_t index;

    out[0] = node;
    for (index = 0u; index < 7u; index++) {
        out[1u + index] = uid[index];
    }
    return ESCBUS_MAINT_HELLO_LEN;
}

static uint8_t payload_enter(uint8_t *out, uint8_t node, const uint8_t *uid,
                             uint16_t nonce)
{
    (void)payload_hello(out, node, uid);
    out[8] = (uint8_t)(nonce & 0xFFu);
    out[9] = (uint8_t)(nonce >> 8);
    return ESCBUS_MAINT_ENTER_LEN;
}

static uint8_t payload_erase(uint8_t *out, uint16_t token, uint16_t length,
                             uint32_t crc32)
{
    out[0] = (uint8_t)(token & 0xFFu);
    out[1] = (uint8_t)(token >> 8);
    out[2] = (uint8_t)(length & 0xFFu);
    out[3] = (uint8_t)(length >> 8);
    out[4] = (uint8_t)(crc32 & 0xFFul);
    out[5] = (uint8_t)((crc32 >> 8) & 0xFFul);
    out[6] = (uint8_t)((crc32 >> 16) & 0xFFul);
    out[7] = (uint8_t)((crc32 >> 24) & 0xFFul);
    return ESCBUS_MAINT_ERASE_LEN;
}

static uint8_t payload_data(uint8_t *out, uint16_t token, uint16_t sequence,
                            uint32_t offset, uint8_t chunk_len)
{
    uint8_t index;

    out[0] = (uint8_t)(token & 0xFFu);
    out[1] = (uint8_t)(token >> 8);
    out[2] = (uint8_t)(sequence & 0xFFu);
    out[3] = (uint8_t)(sequence >> 8);
    out[4] = (uint8_t)(offset & 0xFFul);
    out[5] = (uint8_t)((offset >> 8) & 0xFFul);
    out[6] = (uint8_t)((offset >> 16) & 0xFFul);
    out[7] = chunk_len;
    for (index = 0u; index < chunk_len; index++) {
        out[8u + index] = index;
    }
    return (uint8_t)(ESCBUS_MAINT_DATA_HEADER_LEN + chunk_len);
}

static uint8_t payload_token(uint8_t *out, uint16_t token)
{
    out[0] = (uint8_t)(token & 0xFFu);
    out[1] = (uint8_t)(token >> 8);
    return ESCBUS_MAINT_TOKEN_LEN;
}

/* ---- Receive side: real parser in, real parser out ---- */

/*
 * The address the receiver is registered with.  A node without an identity
 * passes the sentinel, not 0: 0 is the flight controller's own address (see
 * escbus_feed).
 */
static uint8_t receiver_address(const bootapp_runtime_maint_t *maint)
{
    if (maint->local_node == 0u) {
        return (uint8_t)ESCBUS_SELF_UNASSIGNED;
    }
    return maint->local_node;
}

/*
 * Feed one encoded frame to the receive state machine and hand the completed
 * escbus_frame_t to the module.  Every byte before the last must report
 * IN_PROGRESS; the last one must complete a frame.
 */
static bootapp_runtime_maint_result_t deliver(bootapp_runtime_maint_t *maint,
                                              const uint8_t *bytes,
                                              uint8_t length)
{
    escbus_rx_t rx;
    escbus_frame_t frame;
    escbus_status_t status;
    uint8_t index;

    escbus_rx_reset(&rx);
    for (index = 0u; index + 1u < length; index++) {
        status = escbus_feed(&rx, bytes[index], &frame,
                             receiver_address(maint));
        CHECK_U8((uint8_t)(status == ESCBUS_IN_PROGRESS ? 1u : 0u), 1u);
    }
    status = escbus_feed(&rx, bytes[length - 1u], &frame,
                         receiver_address(maint));
    if (status != ESCBUS_OK) {
        return BOOTAPP_RUNTIME_MAINT_IGNORED;
    }
    return bootapp_runtime_maint_handle(maint, &frame);
}

/*
 * Parse the frame the module transmitted with a second real parser.  The
 * parser runs as the flight controller: its own address is 0x0, so the ACK's
 * dst = 0x0 is accepted and a node-sourced frame is not mistaken for an echo.
 * Returns 1 only when exactly one whole frame was produced.
 */
static uint8_t decode_sent(escbus_maint_ack_t *ack)
{
    escbus_rx_t rx;
    escbus_frame_t frame;
    uint8_t produced;
    uint8_t index;

    produced = 0u;
    escbus_rx_reset(&rx);
    for (index = 0u; index < fixture.length; index++) {
        if (escbus_feed(&rx, fixture.bytes[index], &frame, ESCBUS_ADDR_FC)
            == ESCBUS_OK) {
            produced++;
            CHECK_U8(frame.type, ESCBUS_TYPE_MAINT_ACK);
            CHECK_U8(frame.src, LOCAL_NODE);
            CHECK_U8(frame.dst, ESCBUS_ADDR_FC);
            CHECK_U8(escbus_maint_decode_ack(frame.payload, frame.len, ack),
                     1u);
        }
    }
    CHECK_U8(produced, 1u);
    return produced;
}

/* ---- Request helpers ---- */

static void send_lock(bootapp_runtime_maint_t *maint, uint8_t node,
                      uint8_t seq)
{
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;

    length = peer_build(frame, ESCBUS_ADDR_FC, node, ESCBUS_TYPE_MAINT_LOCK,
                        seq, payload, payload_lock(payload, node));
    (void)deliver(maint, frame, length);
}

/* ---- Tests ---- */

static void test_lock_accepts_and_latches(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    escbus_maint_ack_t ack;
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;

    fixture_reset();
    ops = make_ops();
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);

    /* A running application starts normal: it may apply CTRL and send TEL. */
    CHECK_U8(bootapp_runtime_maint_normal_allowed(&maint), 1u);
    CHECK_U8(bootapp_runtime_maint_is_locked(&maint), 0u);

    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_LOCK, 5u, payload,
                        payload_lock(payload, LOCAL_NODE));
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_ACK_SENT);
    CHECK_U8(fixture.safe_calls, 1u);
    CHECK_U8(fixture.tx_count, 1u);
    CHECK_U8(decode_sent(&ack), 1u);
    CHECK_U8(ack.request, ESCBUS_TYPE_MAINT_LOCK);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(ack.node, LOCAL_NODE);
    CHECK_U8(ack.request_seq, 5u);
    CHECK_U8(ack.series, 0u);
    CHECK_U8(ack.token, 0u);
    CHECK_U8(escbus_maint_status_is_success_for(ESCBUS_TYPE_MAINT_LOCK,
                                               ack.status), 1u);

    /* locked: the caller must stop applying CTRL and stop sending TEL. */
    CHECK_U8(bootapp_runtime_maint_is_locked(&maint), 1u);
    CHECK_U8(bootapp_runtime_maint_normal_allowed(&maint), 0u);
}

static void test_lock_without_safe_outputs_still_locks(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    escbus_maint_ack_t ack;
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;

    fixture_reset();
    ops = make_failing_safe_ops();
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);

    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_LOCK, 1u, payload,
                        payload_lock(payload, LOCAL_NODE));
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_ACK_SENT);
    CHECK_U8(fixture.safe_calls, 1u);
    CHECK_U8(decode_sent(&ack), 1u);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_STATE);
    CHECK_U8(escbus_maint_status_is_failure(ack.status), 1u);
    /* Fail-closed direction: an unconfirmed output state does not hand the
     * node back to the throttle path. */
    CHECK_U8(bootapp_runtime_maint_is_locked(&maint), 1u);
    CHECK_U8(bootapp_runtime_maint_normal_allowed(&maint), 0u);
}

static void test_lock_for_another_node_is_refused(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    escbus_maint_ack_t ack;
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;

    fixture_reset();
    ops = make_ops();
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);

    /* dst is this node, but the payload names another one. */
    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_LOCK, 1u, payload,
                        payload_lock(payload, OTHER_NODE));
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_ACK_SENT);
    CHECK_U8(decode_sent(&ack), 1u);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_NODE);
    CHECK_U8(bootapp_runtime_maint_is_locked(&maint), 0u);
    CHECK_U8(bootapp_runtime_maint_normal_allowed(&maint), 1u);
}

static void test_hello_echoes_local_uid(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    escbus_maint_ack_t ack;
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;
    uint8_t index;

    fixture_reset();
    ops = make_ops();
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);

    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_HELLO, 9u, payload,
                        payload_hello(payload, LOCAL_NODE, local_uid));
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_ACK_SENT);
    CHECK_U8(decode_sent(&ack), 1u);
    CHECK_U8(ack.request, ESCBUS_TYPE_MAINT_HELLO);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(ack.request_seq, 9u);
    CHECK_U8(ack.token, 0u);
    for (index = 0u; index < 7u; index++) {
        CHECK_U8(ack.uid[index], local_uid[index]);
    }
    /* HELLO is an identity probe: it does not lock. */
    CHECK_U8(bootapp_runtime_maint_is_locked(&maint), 0u);
}

static void test_hello_with_wrong_uid_is_refused(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    escbus_maint_ack_t ack;
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;

    fixture_reset();
    ops = make_ops();
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);

    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_HELLO, 1u, payload,
                        payload_hello(payload, LOCAL_NODE, other_uid));
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_ACK_SENT);
    CHECK_U8(decode_sent(&ack), 1u);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_UID);
    CHECK_U8(escbus_maint_status_is_failure(ack.status), 1u);
}

static void test_all_zero_identity_refuses_hello_and_enter(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    escbus_maint_ack_t ack;
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;

    fixture_reset();
    ops = make_ops();
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, 0, &ops);

    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_HELLO, 1u, payload,
                        payload_hello(payload, LOCAL_NODE, local_uid));
    (void)deliver(&maint, frame, length);
    CHECK_U8(decode_sent(&ack), 1u);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_UID);

    /* A LOCK still works: it needs no identity. */
    send_lock(&maint, LOCAL_NODE, 2u);
    CHECK_U8(bootapp_runtime_maint_is_locked(&maint), 1u);

    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_ENTER, 3u, payload,
                        payload_enter(payload, LOCAL_NODE, local_uid,
                                      SESSION_NONCE));
    (void)deliver(&maint, frame, length);
    CHECK_U8(decode_sent(&ack), 1u);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_UID);
    CHECK_U8(fixture.enter_count, 0);
}

static void test_enter_after_lock_requests_mailbox(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;
    uint8_t index;

    fixture_reset();
    ops = make_ops();
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);
    send_lock(&maint, LOCAL_NODE, 1u);
    fixture.tx_count = 0;

    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_ENTER, 6u, payload,
                        payload_enter(payload, LOCAL_NODE, local_uid,
                                      SESSION_NONCE));
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_ENTER_REQUESTED);
    /* ENTER is answered by the bootloader, not here. */
    CHECK_U8(fixture.tx_count, 0);
    CHECK_U8(fixture.enter_count, 1);
    CHECK_U8(fixture.enter_node, LOCAL_NODE);
    CHECK_U8(fixture.enter_nonce, SESSION_NONCE);
    CHECK_U8(fixture.enter_seq, 6u);
    for (index = 0u; index < 7u; index++) {
        CHECK_U8(fixture.enter_uid[index], local_uid[index]);
    }
    /* The hand-off does not unlock: if the reset never happens the node must
     * stay with its outputs owned by maintenance. */
    CHECK_U8(bootapp_runtime_maint_is_locked(&maint), 1u);
}

static void test_enter_before_lock_is_refused(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    escbus_maint_ack_t ack;
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;

    fixture_reset();
    ops = make_ops();
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);

    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_ENTER, 1u, payload,
                        payload_enter(payload, LOCAL_NODE, local_uid,
                                      SESSION_NONCE));
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_ACK_SENT);
    CHECK_U8(decode_sent(&ack), 1u);
    CHECK_U8(ack.request, ESCBUS_TYPE_MAINT_ENTER);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_STATE);
    CHECK_U8(ack.token, 0u);
    CHECK_U8(fixture.enter_count, 0);
}

static void test_enter_with_wrong_uid_is_refused(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    escbus_maint_ack_t ack;
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;

    fixture_reset();
    ops = make_ops();
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);
    send_lock(&maint, LOCAL_NODE, 1u);

    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_ENTER, 2u, payload,
                        payload_enter(payload, LOCAL_NODE, other_uid,
                                      SESSION_NONCE));
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_ACK_SENT);
    CHECK_U8(decode_sent(&ack), 1u);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_UID);
    CHECK_U8(fixture.enter_count, 0);
}

static void test_enter_with_zero_nonce_is_refused(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    escbus_maint_ack_t ack;
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;

    fixture_reset();
    ops = make_ops();
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);
    send_lock(&maint, LOCAL_NODE, 1u);

    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_ENTER, 2u, payload,
                        payload_enter(payload, LOCAL_NODE, local_uid, 0u));
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_ACK_SENT);
    CHECK_U8(decode_sent(&ack), 1u);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_NONCE);
    CHECK_U8(fixture.enter_count, 0);
}

static void test_enter_without_mailbox_callback_is_refused(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    escbus_maint_ack_t ack;
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;

    fixture_reset();
    ops = make_ops();
    ops.write_mailbox_and_reset = 0;
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);
    send_lock(&maint, LOCAL_NODE, 1u);

    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_ENTER, 2u, payload,
                        payload_enter(payload, LOCAL_NODE, local_uid,
                                      SESSION_NONCE));
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_ACK_SENT);
    CHECK_U8(decode_sent(&ack), 1u);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_STATE);
    CHECK_U8(bootapp_runtime_maint_is_locked(&maint), 1u);
}

static void test_abort_stays_locked(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    escbus_maint_ack_t ack;
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;

    fixture_reset();
    ops = make_ops();
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);
    send_lock(&maint, LOCAL_NODE, 1u);
    fixture.tx_count = 0;
    fixture.safe_calls = 0;

    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_ABORT, 2u, payload,
                        ESCBUS_MAINT_EMPTY_LEN);
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_ACK_SENT);
    CHECK_U8(fixture.safe_calls, 1u);
    CHECK_U8(decode_sent(&ack), 1u);
    CHECK_U8(ack.request, ESCBUS_TYPE_MAINT_ABORT);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(ack.token, 0u);
    CHECK_U8(bootapp_runtime_maint_is_locked(&maint), 1u);
    CHECK_U8(bootapp_runtime_maint_normal_allowed(&maint), 0u);

    /* ABORT before any LOCK also leaves the node locked. */
    bootapp_runtime_maint_reset(&maint);
    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_ABORT, 3u, payload,
                        ESCBUS_MAINT_EMPTY_LEN);
    (void)deliver(&maint, frame, length);
    CHECK_U8(bootapp_runtime_maint_is_locked(&maint), 1u);
}

static void test_update_operations_are_refused(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    escbus_maint_ack_t ack;
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;

    fixture_reset();
    ops = make_ops();
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);
    send_lock(&maint, LOCAL_NODE, 1u);
    fixture.tx_count = 0;

    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_ERASE, 2u, payload,
                        payload_erase(payload, 0x1234u, IMAGE_LENGTH,
                                      IMAGE_CRC32));
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_ACK_SENT);
    CHECK_U8(decode_sent(&ack), 1u);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_STATE);
    CHECK_U8(escbus_maint_status_is_failure(ack.status), 1u);

    fixture.tx_count = 0;
    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_DATA, 3u, payload,
                        payload_data(payload, 0x1234u, 1u, 0ul, 4u));
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_ACK_SENT);
    CHECK_U8(decode_sent(&ack), 1u);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_STATE);

    fixture.tx_count = 0;
    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_VERIFY, 4u, payload,
                        payload_token(payload, 0x1234u));
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_ACK_SENT);
    CHECK_U8(decode_sent(&ack), 1u);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_STATE);

    fixture.tx_count = 0;
    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_RUN, 5u, payload,
                        payload_token(payload, 0x1234u));
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_ACK_SENT);
    CHECK_U8(decode_sent(&ack), 1u);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_STATE);

    fixture.tx_count = 0;
    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_EXIT, 6u, payload,
                        ESCBUS_MAINT_EMPTY_LEN);
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_ACK_SENT);
    CHECK_U8(decode_sent(&ack), 1u);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_STATE);

    /* None of them may touch the hand-off, and the node stays locked. */
    CHECK_U8(fixture.enter_count, 0);
    CHECK_U8(bootapp_runtime_maint_is_locked(&maint), 1u);
}

static void test_own_echo_and_foreign_frames_are_ignored(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;

    fixture_reset();
    ops = make_ops();
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);

    /* src == this node: the R30 echo of our own frame.  The parser drops it
     * before dispatch; the module also refuses it on its own, so a caller that
     * hands over a frame without the parser's filter is still safe. */
    length = peer_build(frame, LOCAL_NODE, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_LOCK, 1u, payload,
                        payload_lock(payload, LOCAL_NODE));
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_IGNORED);
    {
        escbus_frame_t echo;

        echo.type = ESCBUS_TYPE_MAINT_LOCK;
        echo.src = LOCAL_NODE;
        echo.dst = LOCAL_NODE;
        echo.seq = 1u;
        echo.len = payload_lock(payload, LOCAL_NODE);
        echo.payload = payload;
        CHECK_U8((uint8_t)bootapp_runtime_maint_handle(&maint, &echo),
                 (uint8_t)BOOTAPP_RUNTIME_MAINT_IGNORED);
    }

    /* Broadcast is not a maintenance request. */
    length = peer_build(frame, ESCBUS_ADDR_FC, ESCBUS_ADDR_BROADCAST,
                        ESCBUS_TYPE_MAINT_LOCK, 2u, payload,
                        payload_lock(payload, LOCAL_NODE));
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_IGNORED);

    /* Another node's address. */
    length = peer_build(frame, ESCBUS_ADDR_FC, OTHER_NODE,
                        ESCBUS_TYPE_MAINT_LOCK, 3u, payload,
                        payload_lock(payload, LOCAL_NODE));
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_IGNORED);

    /* A node-to-node frame is not a flight-controller request. */
    length = peer_build(frame, OTHER_NODE, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_LOCK, 4u, payload,
                        payload_lock(payload, LOCAL_NODE));
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_IGNORED);

    /* A CTRL frame is not maintenance. */
    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_CTRL, 5u, payload,
                        ESCBUS_CTRL_PAYLOAD_LEN);
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_IGNORED);

    CHECK_U8(fixture.tx_count, 0);
    CHECK_U8(fixture.safe_calls, 0);
    CHECK_U8(bootapp_runtime_maint_is_locked(&maint), 0u);
}

static void test_malformed_payload_is_dropped_without_ack(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;

    fixture_reset();
    ops = make_ops();
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);

    /* LOCK with a two-byte payload: wrong length, so no answer at all. */
    payload[0] = LOCAL_NODE;
    payload[1] = 0u;
    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_LOCK, 1u, payload, 2u);
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_IGNORED);

    /* HELLO with a truncated UID. */
    (void)payload_hello(payload, LOCAL_NODE, local_uid);
    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_HELLO, 2u, payload, 5u);
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_IGNORED);

    CHECK_U8(fixture.tx_count, 0);
    CHECK_U8(bootapp_runtime_maint_is_locked(&maint), 0u);
}

static void test_ack_requires_a_transport(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;

    fixture_reset();
    ops = make_no_tx_ops();
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);

    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_LOCK, 1u, payload,
                        payload_lock(payload, LOCAL_NODE));
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_ACK_FAILED);
    CHECK_U8(fixture.tx_count, 0);
    /* The lock still latched: an unanswerable LOCK must not resume driving. */
    CHECK_U8(bootapp_runtime_maint_is_locked(&maint), 1u);
}

static void test_transmit_failure_still_leaves_locked(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;

    fixture_reset();
    fixture.tx_fail = 1;
    ops = make_ops();
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);

    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_LOCK, 1u, payload,
                        payload_lock(payload, LOCAL_NODE));
    CHECK_U8((uint8_t)deliver(&maint, frame, length),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_ACK_FAILED);
    CHECK_U8(fixture.tx_count, 1);
    CHECK_U8(bootapp_runtime_maint_is_locked(&maint), 1u);
}

static void test_ack_sequence_advances(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;
    uint8_t first;

    fixture_reset();
    ops = make_ops();
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);

    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_HELLO, 1u, payload,
                        payload_hello(payload, LOCAL_NODE, local_uid));
    (void)deliver(&maint, frame, length);
    first = fixture.bytes[4];
    CHECK_U8(first, 0u);

    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_HELLO, 2u, payload,
                        payload_hello(payload, LOCAL_NODE, local_uid));
    (void)deliver(&maint, frame, length);
    CHECK(fixture.bytes[4] != first);

    /* A reset restarts the sequence; it is this node's own frame counter. */
    bootapp_runtime_maint_reset(&maint);
    length = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                        ESCBUS_TYPE_MAINT_HELLO, 3u, payload,
                        payload_hello(payload, LOCAL_NODE, local_uid));
    (void)deliver(&maint, frame, length);
    CHECK_U8(fixture.bytes[4], first);
}

static void test_missing_gate_is_locked(void)
{
    CHECK_U8(bootapp_runtime_maint_is_locked(0), 1u);
    CHECK_U8(bootapp_runtime_maint_normal_allowed(0), 0u);
    CHECK_U8((uint8_t)bootapp_runtime_maint_handle(0, 0),
             (uint8_t)BOOTAPP_RUNTIME_MAINT_IGNORED);
}

/* --------------------------------------------------------------------------
 * Node provisioning (document §6.5)
 *
 * The requests are broadcast from the flight controller, so they are fed with
 * the node's own address: a broadcast frame addressed to 0x0F is accepted by
 * every node receiver.
 * -------------------------------------------------------------------------- */

static uint8_t payload_prov_discover(uint8_t *out, uint16_t seed,
                                     uint8_t slot_count, uint8_t slot_ms)
{
    out[0] = (uint8_t)(seed & 0xFFu);
    out[1] = (uint8_t)(seed >> 8);
    out[2] = slot_count;
    out[3] = slot_ms;
    return (uint8_t)ESCBUS_PROV_DISCOVER_LEN;
}

static uint8_t payload_prov_uid(uint8_t *out, const uint8_t *uid, uint8_t tail)
{
    uint8_t index;

    for (index = 0u; index < 7u; index++) {
        out[index] = uid[index];
    }
    out[7] = tail;
    out[8] = 0u;
    return 9u;
}

/* Feed one broadcast PROV request through the real parser, then hand it to the
 * module at `now_us`. */
static bootapp_runtime_maint_result_t deliver_prov(
    bootapp_runtime_maint_t *maint, const uint8_t *bytes, uint8_t length,
    uint32_t now_us)
{
    escbus_rx_t rx;
    escbus_frame_t frame;
    escbus_status_t status;
    uint8_t index;

    escbus_rx_reset(&rx);
    for (index = 0u; index + 1u < length; index++) {
        status = escbus_feed(&rx, bytes[index], &frame,
                             receiver_address(maint));
        CHECK_U8((uint8_t)(status == ESCBUS_IN_PROGRESS ? 1u : 0u), 1u);
    }
    status = escbus_feed(&rx, bytes[length - 1u], &frame,
                         receiver_address(maint));
    if (status != ESCBUS_OK) {
        return BOOTAPP_RUNTIME_MAINT_IGNORED;
    }
    return bootapp_runtime_maint_handle_prov(maint, &frame, now_us);
}

/* Parse the PROV frame the module transmitted, as the flight controller. */
static uint8_t decode_sent_prov(escbus_prov_ack_t *ack,
                                escbus_prov_announce_t *announce)
{
    escbus_rx_t rx;
    escbus_frame_t frame;
    uint8_t produced;
    uint8_t index;

    produced = 0u;
    escbus_rx_reset(&rx);
    for (index = 0u; index < fixture.length; index++) {
        if (escbus_feed(&rx, fixture.bytes[index], &frame, ESCBUS_ADDR_FC)
            == ESCBUS_OK) {
            produced++;
            if (frame.type == ESCBUS_TYPE_PROV_ACK) {
                CHECK_U8(escbus_prov_decode_ack(frame.payload, frame.len, ack),
                         1u);
            } else if (frame.type == ESCBUS_TYPE_PROV_ANNOUNCE) {
                CHECK_U8(escbus_prov_decode_announce(frame.payload, frame.len,
                                                    announce), 1u);
            } else {
                CHECK(0);
            }
        }
    }
    CHECK_U8(produced, 1u);
    return produced;
}

static void send_prov_identify(bootapp_runtime_maint_t *maint,
                               const uint8_t *uid, uint8_t duration,
                               uint8_t seq, uint32_t now_us)
{
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;

    length = peer_build(frame, ESCBUS_ADDR_FC, ESCBUS_ADDR_BROADCAST,
                        ESCBUS_TYPE_PROV_IDENTIFY, seq, payload,
                        payload_prov_uid(payload, uid, duration));
    (void)deliver_prov(maint, frame, length, now_us);
}

static void send_prov_assign(bootapp_runtime_maint_t *maint,
                             const uint8_t *uid, uint8_t new_node, uint8_t seq,
                             uint32_t now_us)
{
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;

    length = peer_build(frame, ESCBUS_ADDR_FC, ESCBUS_ADDR_BROADCAST,
                        ESCBUS_TYPE_PROV_ASSIGN, seq, payload,
                        payload_prov_uid(payload, uid, new_node));
    (void)deliver_prov(maint, frame, length, now_us);
}

static void test_prov_identify_blinks_and_acks(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    escbus_prov_ack_t ack;
    uint32_t now;

    fixture_reset();
    ops = make_ops();
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);
    bootapp_runtime_maint_set_state(&maint, 0u, 0u);

    now = 1000ul;
    send_prov_identify(&maint, local_uid, 3u, 0x40u, now);
    CHECK_U8(fixture.tx_count, 1);
    (void)decode_sent_prov(&ack, 0);
    CHECK_U8(ack.request, ESCBUS_TYPE_PROV_IDENTIFY);
    CHECK_U8(ack.status, ESCBUS_PROV_STATUS_OK);
    CHECK_U8(ack.request_seq, 0x40u);
    CHECK_U8(ack.assigned_node, LOCAL_NODE);
    CHECK_U8(bootapp_runtime_maint_identifying(&maint), 1u);
    CHECK_U8(fixture.led_state, 1u);

    /* 10 Hz: the LED changes state every 50 ms while the window is open. */
    bootapp_runtime_maint_tick(&maint, now + 60000ul);
    CHECK_U8(fixture.led_state, 0u);
    bootapp_runtime_maint_tick(&maint, now + 110000ul);
    CHECK_U8(fixture.led_state, 1u);

    /* 3 x 100 ms = 300 ms; one microsecond past it the blink is over and the
     * LED is off. */
    bootapp_runtime_maint_tick(&maint, now + 300000ul);
    CHECK_U8(bootapp_runtime_maint_identifying(&maint), 1u);
    bootapp_runtime_maint_tick(&maint, now + 300001ul);
    CHECK_U8(bootapp_runtime_maint_identifying(&maint), 0u);
    CHECK_U8(fixture.led_state, 0u);
    CHECK_U8(fixture.save_calls, 0);

    /* The blink runs on the injected clock only: polling again is idempotent. */
    bootapp_runtime_maint_tick(&maint, now + 900000ul);
    CHECK_U8(fixture.led_state, 0u);
}

static void test_prov_identify_refused_while_armed(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    escbus_prov_ack_t ack;

    fixture_reset();
    ops = make_ops();
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);
    bootapp_runtime_maint_set_state(&maint, 1u, 0u);
    send_prov_identify(&maint, local_uid, 3u, 0x41u, 0ul);
    CHECK_U8(fixture.tx_count, 1);
    (void)decode_sent_prov(&ack, 0);
    CHECK_U8(ack.status, ESCBUS_PROV_ERR_STATE);
    CHECK_U8(ack.assigned_node, 0u);
    CHECK_U8(bootapp_runtime_maint_identifying(&maint), 0u);
    CHECK_U8(fixture.led_calls, 0);

    /* Running, disarmed, is the same refusal. */
    fixture_reset();
    bootapp_runtime_maint_set_state(&maint, 0u, 1u);
    send_prov_identify(&maint, local_uid, 3u, 0x42u, 0ul);
    CHECK_U8(fixture.tx_count, 1);
    (void)decode_sent_prov(&ack, 0);
    CHECK_U8(ack.status, ESCBUS_PROV_ERR_STATE);
    CHECK_U8(fixture.led_calls, 0);
}

static void test_prov_identify_foreign_uid_is_silent(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;

    fixture_reset();
    ops = make_ops();
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);
    send_prov_identify(&maint, other_uid, 3u, 0x43u, 0ul);
    CHECK_U8(fixture.tx_count, 0);
    CHECK_U8(fixture.led_calls, 0);
}

static void test_prov_assign_writes_identity_then_acks(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    escbus_prov_ack_t ack;
    escbus_maint_ack_t lock_ack;
    escbus_frame_t frame;

    fixture_reset();
    ops = make_ops();
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);
    bootapp_runtime_maint_set_state(&maint, 0u, 0u);

    send_prov_assign(&maint, local_uid, OTHER_NODE, 0x44u, 0ul);
    CHECK_U8(fixture.save_calls, 1);
    CHECK_U8(fixture.save_node, OTHER_NODE);
    CHECK_U8(fixture.safe_calls, 1);
    CHECK_U8(fixture.tx_count, 1);
    (void)decode_sent_prov(&ack, 0);
    CHECK_U8(ack.request, ESCBUS_TYPE_PROV_ASSIGN);
    CHECK_U8(ack.status, ESCBUS_PROV_STATUS_OK);
    CHECK_U8(ack.assigned_node, OTHER_NODE);
    /* The ACK's source is already the new address. */
    CHECK_U8((uint8_t)(((fixture.bytes[3] >> 4) & 0x0Fu)), OTHER_NODE);
    CHECK_U8(maint.local_node, OTHER_NODE);
    CHECK_U8(maint.identity_ok, 1u);

    /* The new address is live: a unicast LOCK for it is answered. */
    fixture.tx_count = 0;
    send_lock(&maint, OTHER_NODE, 0x45u);
    CHECK_U8(fixture.tx_count, 1);
    CHECK_U8(escbus_maint_decode_ack(fixture.bytes + ESCBUS_HEADER_LEN,
                                     (uint8_t)(fixture.length
                                               - ESCBUS_HEADER_LEN
                                               - (uint8_t)ESCBUS_CRC_LEN),
                                     &lock_ack), 1u);
    CHECK_U8(lock_ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(lock_ack.node, OTHER_NODE);

    /* The old address is dead: a LOCK for it is not answered. */
    fixture.tx_count = 0;
    frame.type = ESCBUS_TYPE_MAINT_LOCK;
    frame.src = ESCBUS_ADDR_FC;
    frame.dst = LOCAL_NODE;
    frame.seq = 0x46u;
    frame.len = ESCBUS_MAINT_LOCK_LEN;
    frame.payload = &frame.len;
    {
        uint8_t payload[1];
        escbus_maint_ack_t ignored;
        payload[0] = LOCAL_NODE;
        frame.payload = payload;
        CHECK_U8(bootapp_runtime_maint_handle(&maint, &frame),
                 BOOTAPP_RUNTIME_MAINT_IGNORED);
        CHECK_U8(fixture.tx_count, 0);
        (void)ignored;
    }
}

static void test_prov_assign_refused_while_armed(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    escbus_prov_ack_t ack;

    fixture_reset();
    ops = make_ops();
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);
    bootapp_runtime_maint_set_state(&maint, 0u, 1u);
    send_prov_assign(&maint, local_uid, OTHER_NODE, 0x47u, 0ul);
    CHECK_U8(fixture.save_calls, 0);
    CHECK_U8(fixture.tx_count, 1);
    (void)decode_sent_prov(&ack, 0);
    CHECK_U8(ack.status, ESCBUS_PROV_ERR_STATE);
    CHECK_U8(ack.assigned_node, 0u);
    CHECK_U8(maint.local_node, LOCAL_NODE);
}

static void test_prov_assign_flash_failure_is_reported(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    escbus_prov_ack_t ack;

    fixture_reset();
    ops = make_ops();
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);
    bootapp_runtime_maint_set_state(&maint, 0u, 0u);
    fixture.save_result = 0u;
    send_prov_assign(&maint, local_uid, OTHER_NODE, 0x48u, 0ul);
    CHECK_U8(fixture.save_calls, 1);
    CHECK_U8(fixture.tx_count, 1);
    (void)decode_sent_prov(&ack, 0);
    CHECK_U8(ack.status, ESCBUS_PROV_ERR_FLASH);
    CHECK_U8(ack.assigned_node, 0u);
    /* A failed write leaves the node where it was. */
    CHECK_U8(maint.local_node, LOCAL_NODE);

    /* No callback at all is the same refusal, not a reported success. */
    fixture_reset();
    ops.save_node_id = 0;
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);
    send_prov_assign(&maint, local_uid, OTHER_NODE, 0x49u, 0ul);
    CHECK_U8(fixture.tx_count, 1);
    (void)decode_sent_prov(&ack, 0);
    CHECK_U8(ack.status, ESCBUS_PROV_ERR_FLASH);
}

static void test_prov_assign_requires_safe_outputs(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    escbus_prov_ack_t ack;

    fixture_reset();
    ops = make_ops();
    ops.confirm_safe_outputs = fail_safe_outputs;
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);
    bootapp_runtime_maint_set_state(&maint, 0u, 0u);
    send_prov_assign(&maint, local_uid, OTHER_NODE, 0x4Au, 0ul);
    CHECK_U8(fixture.save_calls, 0);
    CHECK_U8(fixture.tx_count, 1);
    (void)decode_sent_prov(&ack, 0);
    CHECK_U8(ack.status, ESCBUS_PROV_ERR_STATE);
    CHECK_U8(maint.local_node, LOCAL_NODE);
}

static void test_prov_discover_announces_in_its_slot(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    escbus_prov_announce_t announce;
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;
    uint32_t now;
    uint32_t delay;

    fixture_reset();
    ops = make_ops();
    bootapp_runtime_maint_init(&maint, LOCAL_NODE, local_uid, &ops);
    now = 500000ul;

    length = peer_build(frame, ESCBUS_ADDR_FC, ESCBUS_ADDR_BROADCAST,
                        ESCBUS_TYPE_PROV_DISCOVER, 0x4Bu, payload,
                        payload_prov_discover(payload, 0x1234u, 6u, 3u));
    (void)deliver_prov(&maint, frame, length, now);

    /* Nothing is transmitted on receipt: the announcement is scheduled. */
    CHECK_U8(fixture.tx_count, 0);

    delay = escbus_prov_announce_delay_us(local_uid, 0x1234u, 6u, 3u);
    bootapp_runtime_maint_tick(&maint, (uint32_t)(now + delay - 1ul));
    CHECK_U8(fixture.tx_count, 0);
    bootapp_runtime_maint_tick(&maint, (uint32_t)(now + delay));
    CHECK_U8(fixture.tx_count, 1);
    (void)decode_sent_prov(0, &announce);
    CHECK_U8(announce.current_node, LOCAL_NODE);
    CHECK_U8(announce.mode, ESCBUS_PROV_MODE_BOOTAPP);
    CHECK_U8((uint8_t)(((fixture.bytes[3] >> 4) & 0x0Fu)), LOCAL_NODE);

    /* One announcement per request. */
    bootapp_runtime_maint_tick(&maint, now + delay + 100000ul);
    CHECK_U8(fixture.tx_count, 1);
}

static void test_prov_unassigned_node_can_be_assigned(void)
{
    bootapp_runtime_maint_t maint;
    bootapp_runtime_maint_ops_t ops;
    escbus_prov_announce_t announce;
    escbus_prov_ack_t ack;
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;

    fixture_reset();
    ops = make_ops();
    bootapp_runtime_maint_init(&maint, 0u, local_uid, &ops);
    bootapp_runtime_maint_set_state(&maint, 0u, 0u);
    CHECK_U8(maint.identity_ok, 0u);

    /* It announces from 0x0E and says it has no address yet. */
    length = peer_build(frame, ESCBUS_ADDR_FC, ESCBUS_ADDR_BROADCAST,
                        ESCBUS_TYPE_PROV_DISCOVER, 0x4Cu, payload,
                        payload_prov_discover(payload, 0x1234u, 6u, 3u));
    (void)deliver_prov(&maint, frame, length, 0ul);
    bootapp_runtime_maint_tick(&maint,
                               escbus_prov_announce_delay_us(local_uid, 0x1234u,
                                                            6u, 3u));
    CHECK_U8(fixture.tx_count, 1);
    (void)decode_sent_prov(0, &announce);
    CHECK_U8(announce.current_node, 0u);
    CHECK_U8(announce.mode, ESCBUS_PROV_MODE_BOOTAPP);
    CHECK_U8((uint8_t)(((fixture.bytes[3] >> 4) & 0x0Fu)),
             ESCBUS_ADDR_UNASSIGNED);

    /* Assignment is the one thing an unassigned node must be able to do. */
    fixture_reset();
    send_prov_assign(&maint, local_uid, LOCAL_NODE, 0x4Du, 0ul);
    CHECK_U8(fixture.save_calls, 1);
    CHECK_U8(fixture.tx_count, 1);
    (void)decode_sent_prov(&ack, 0);
    CHECK_U8(ack.status, ESCBUS_PROV_STATUS_OK);
    CHECK_U8(ack.assigned_node, LOCAL_NODE);
    CHECK_U8(maint.local_node, LOCAL_NODE);
    CHECK_U8(maint.identity_ok, 1u);
}

/* ---- Tests ---- */

int main(void)
{
    test_lock_accepts_and_latches();
    test_lock_without_safe_outputs_still_locks();
    test_lock_for_another_node_is_refused();
    test_hello_echoes_local_uid();
    test_hello_with_wrong_uid_is_refused();
    test_all_zero_identity_refuses_hello_and_enter();
    test_enter_after_lock_requests_mailbox();
    test_enter_before_lock_is_refused();
    test_enter_with_wrong_uid_is_refused();
    test_enter_with_zero_nonce_is_refused();
    test_enter_without_mailbox_callback_is_refused();
    test_abort_stays_locked();
    test_update_operations_are_refused();
    test_own_echo_and_foreign_frames_are_ignored();
    test_malformed_payload_is_dropped_without_ack();
    test_ack_requires_a_transport();
    test_transmit_failure_still_leaves_locked();
    test_ack_sequence_advances();
    test_missing_gate_is_locked();

    test_prov_identify_blinks_and_acks();
    test_prov_identify_refused_while_armed();
    test_prov_identify_foreign_uid_is_silent();
    test_prov_assign_writes_identity_then_acks();
    test_prov_assign_refused_while_armed();
    test_prov_assign_flash_failure_is_reported();
    test_prov_assign_requires_safe_outputs();
    test_prov_discover_announces_in_its_slot();
    test_prov_unassigned_node_can_be_assigned();

    printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
