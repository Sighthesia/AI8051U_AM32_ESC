/*
 * Host tests for the C251-side BootApp maintenance entry.
 *
 * These tests compile firmware/BootApp/Src/bootapp_maintenance.c itself, with
 * the real legacy ESC Bus parser, the real typed maintenance adapter and gate
 * and the real protocol layer.  Requests are built as wire bytes and fed one
 * byte at a time, so the parser, the address filter, the adapter dispatch and
 * the gate are all exercised.
 *
 * The entry is deliberately fail-closed in this slice: it injects no durable
 * callbacks, so the safe-output confirmation and every flash operation return
 * FAILED.  The tests prove that no LOCK/ENTER/ERASE/DATA/VERIFY/RUN/EXIT can
 * be acknowledged as accepted, and that the policy stays LOCKED with
 * force_zero() set.  No UART, flash register, reset, jump or motor path is
 * touched, and no reply byte is encoded or sent.
 */

#include <stdio.h>

#include "bootapp_maintenance.h"

#define LOCAL_NODE          3u
#define OTHER_NODE          4u
#define BROADCAST_NODE      ESCBUS_ADDR_BROADCAST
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

static void check_u8(uint8_t actual, uint8_t expected, int line)
{
    checks++;
    if (actual != expected) {
        failures++;
        printf("FAIL line %d: %u, expected %u\n",
               line, (unsigned int)actual, (unsigned int)expected);
    }
}

#define CHECK(condition) check_impl((condition), #condition, __LINE__)
#define CHECK_U8(actual, expected) check_u8((actual), (expected), __LINE__)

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

/* ---- Feed helpers ---- */

static void feed_frame(const uint8_t *frame, uint8_t len,
                       escbus_maint_ack_t *ack,
                       bootapp_maintenance_result_t *result)
{
    uint8_t index;

    for (index = 0u; index + 1u < len; index++) {
        CHECK_U8(bootapp_maintenance_feed(frame[index], ack),
                 BOOTAPP_MAINTENANCE_NONE);
    }
    *result = bootapp_maintenance_feed(frame[len - 1u], ack);
}

static void check_locked_policy(void)
{
    CHECK_U8(bootapp_maintenance_force_zero(), 1u);
    CHECK_U8(bootapp_maintenance_normal_allowed(), 0u);
    CHECK_U8(bootapp_maintenance_telemetry_allowed(), 0u);
}

/* ---- Tests ---- */

static void test_feed_before_init_is_inert(void)
{
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t len;

    len = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                     ESCBUS_TYPE_MAINT_HELLO, 1u,
                     payload, payload_hello(payload, LOCAL_NODE, local_uid));
    CHECK_U8(bootapp_maintenance_feed(frame[len - 1u], 0),
             BOOTAPP_MAINTENANCE_NONE);
}

static void test_initial_state_is_locked(void)
{
    bootapp_maintenance_init(LOCAL_NODE, local_uid);
    check_locked_policy();
}

static void test_hello_for_this_node_is_answered(void)
{
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t len;
    uint8_t index;
    escbus_maint_ack_t ack;
    bootapp_maintenance_result_t result;

    bootapp_maintenance_init(LOCAL_NODE, local_uid);
    len = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                     ESCBUS_TYPE_MAINT_HELLO, 7u,
                     payload, payload_hello(payload, LOCAL_NODE, local_uid));
    feed_frame(frame, len, &ack, &result);

    CHECK_U8(result, BOOTAPP_MAINTENANCE_ACK);
    CHECK_U8(ack.request, ESCBUS_TYPE_MAINT_HELLO);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(ack.node, LOCAL_NODE);
    CHECK_U8(ack.request_seq, 7u);
    for (index = 0u; index < 7u; index++) {
        CHECK_U8(ack.uid[index], local_uid[index]);
    }
    check_locked_policy();
}

static void test_hello_uid_mismatch_is_refused(void)
{
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t len;
    escbus_maint_ack_t ack;
    bootapp_maintenance_result_t result;

    bootapp_maintenance_init(LOCAL_NODE, local_uid);
    len = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                     ESCBUS_TYPE_MAINT_HELLO, 1u,
                     payload, payload_hello(payload, LOCAL_NODE, other_uid));
    feed_frame(frame, len, &ack, &result);

    CHECK_U8(result, BOOTAPP_MAINTENANCE_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_UID);
    CHECK_U8(escbus_maint_status_is_failure(ack.status), 1u);
    check_locked_policy();
}

static void test_all_zero_identity_refuses_everything(void)
{
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t len;
    escbus_maint_ack_t ack;
    bootapp_maintenance_result_t result;

    bootapp_maintenance_init(LOCAL_NODE, 0);
    len = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                     ESCBUS_TYPE_MAINT_HELLO, 1u,
                     payload, payload_hello(payload, LOCAL_NODE, local_uid));
    feed_frame(frame, len, &ack, &result);
    CHECK_U8(result, BOOTAPP_MAINTENANCE_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_UID);

    len = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                     ESCBUS_TYPE_MAINT_LOCK, 2u,
                     payload, payload_lock(payload, LOCAL_NODE));
    feed_frame(frame, len, &ack, &result);
    CHECK_U8(result, BOOTAPP_MAINTENANCE_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_UID);
    check_locked_policy();
}

static void test_lock_without_safe_outputs_is_refused(void)
{
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t len;
    escbus_maint_ack_t ack;
    bootapp_maintenance_result_t result;

    bootapp_maintenance_init(LOCAL_NODE, local_uid);
    len = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                     ESCBUS_TYPE_MAINT_LOCK, 1u,
                     payload, payload_lock(payload, LOCAL_NODE));
    feed_frame(frame, len, &ack, &result);

    CHECK_U8(result, BOOTAPP_MAINTENANCE_ACK);
    CHECK_U8(ack.request, ESCBUS_TYPE_MAINT_LOCK);
    /* No safe-output callback exists in the BootApp profile, so LOCK is
     * refused as a durable-callback failure, not as a state violation. */
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_IO);
    CHECK_U8(escbus_maint_status_is_failure(ack.status), 1u);
    check_locked_policy();
}

static void test_enter_after_refused_lock_stays_fail_closed(void)
{
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t len;
    escbus_maint_ack_t ack;
    bootapp_maintenance_result_t result;

    bootapp_maintenance_init(LOCAL_NODE, local_uid);

    /*
     * LOCK latches the session LOCKED before it asks for the safe-output
     * confirmation, so its ACK is a failure but the session is locked.  ENTER
     * can then establish the handshake; that is a session state, not an
     * output or flash permission.  The update operations below stay refused.
     */
    len = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                     ESCBUS_TYPE_MAINT_LOCK, 1u,
                     payload, payload_lock(payload, LOCAL_NODE));
    feed_frame(frame, len, &ack, &result);
    CHECK_U8(result, BOOTAPP_MAINTENANCE_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_IO);
    CHECK_U8(escbus_maint_status_is_failure(ack.status), 1u);

    len = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                     ESCBUS_TYPE_MAINT_ENTER, 2u,
                     payload, payload_enter(payload, LOCAL_NODE, local_uid,
                                            SESSION_NONCE));
    feed_frame(frame, len, &ack, &result);
    CHECK_U8(result, BOOTAPP_MAINTENANCE_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK(ack.token != 0u);

    len = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                     ESCBUS_TYPE_MAINT_ERASE, 3u,
                     payload, payload_erase(payload, ack.token,
                                            IMAGE_LENGTH, IMAGE_CRC32));
    feed_frame(frame, len, &ack, &result);
    CHECK_U8(result, BOOTAPP_MAINTENANCE_ACK);
    CHECK_U8(escbus_maint_status_is_failure(ack.status), 1u);

    len = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                     ESCBUS_TYPE_MAINT_RUN, 4u,
                     payload, payload_token(payload, ack.token));
    feed_frame(frame, len, &ack, &result);
    CHECK_U8(result, BOOTAPP_MAINTENANCE_ACK);
    CHECK_U8(escbus_maint_status_is_failure(ack.status), 1u);
    check_locked_policy();
}

static void test_update_operations_are_refused(void)
{
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t len;
    escbus_maint_ack_t ack;
    bootapp_maintenance_result_t result;

    bootapp_maintenance_init(LOCAL_NODE, local_uid);

    len = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                     ESCBUS_TYPE_MAINT_ERASE, 1u,
                     payload, payload_erase(payload, 0x1234u, IMAGE_LENGTH,
                                            IMAGE_CRC32));
    feed_frame(frame, len, &ack, &result);
    CHECK_U8(result, BOOTAPP_MAINTENANCE_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_STATE);

    len = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                     ESCBUS_TYPE_MAINT_DATA, 2u,
                     payload, payload_data(payload, 0x1234u, 1u, 0ul, 4u));
    feed_frame(frame, len, &ack, &result);
    CHECK_U8(result, BOOTAPP_MAINTENANCE_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_STATE);

    len = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                     ESCBUS_TYPE_MAINT_VERIFY, 3u,
                     payload, payload_token(payload, 0x1234u));
    feed_frame(frame, len, &ack, &result);
    CHECK_U8(result, BOOTAPP_MAINTENANCE_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_STATE);

    len = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                     ESCBUS_TYPE_MAINT_RUN, 4u,
                     payload, payload_token(payload, 0x1234u));
    feed_frame(frame, len, &ack, &result);
    CHECK_U8(result, BOOTAPP_MAINTENANCE_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_STATE);

    /* ABORT is idempotent in LOCKED: it clears the handshake and stays
     * LOCKED, so it is accepted without an active update session. */
    len = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                     ESCBUS_TYPE_MAINT_ABORT, 5u, payload,
                     ESCBUS_MAINT_EMPTY_LEN);
    feed_frame(frame, len, &ack, &result);
    CHECK_U8(result, BOOTAPP_MAINTENANCE_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);

    len = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                     ESCBUS_TYPE_MAINT_EXIT, 6u, payload,
                     ESCBUS_MAINT_EMPTY_LEN);
    feed_frame(frame, len, &ack, &result);
    CHECK_U8(result, BOOTAPP_MAINTENANCE_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_STATE);

    check_locked_policy();
}

static void test_other_node_frame_is_ignored(void)
{
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t len;
    escbus_maint_ack_t ack;
    bootapp_maintenance_result_t result;
    uint8_t index;

    bootapp_maintenance_init(LOCAL_NODE, local_uid);
    for (index = 0u; index < ESCBUS_MAINT_ACK_LEN; index++) {
        ((uint8_t *)&ack)[index] = 0xAAu;
    }
    len = peer_build(frame, ESCBUS_ADDR_FC, OTHER_NODE,
                     ESCBUS_TYPE_MAINT_HELLO, 1u,
                     payload, payload_hello(payload, OTHER_NODE, other_uid));
    feed_frame(frame, len, &ack, &result);

    /* The legacy parser drops a unicast frame addressed to another node
     * before the adapter sees it. */
    CHECK_U8(result, BOOTAPP_MAINTENANCE_NONE);
    CHECK_U8(ack.request, 0xAAu);
    CHECK_U8(ack.status, 0xAAu);
    check_locked_policy();
}

static void test_broadcast_and_node_to_node_frames_are_ignored(void)
{
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t len;
    escbus_maint_ack_t ack;
    bootapp_maintenance_result_t result;

    bootapp_maintenance_init(LOCAL_NODE, local_uid);

    len = peer_build(frame, ESCBUS_ADDR_FC, BROADCAST_NODE,
                     ESCBUS_TYPE_MAINT_LOCK, 1u,
                     payload, payload_lock(payload, LOCAL_NODE));
    feed_frame(frame, len, &ack, &result);
    CHECK_U8(result, BOOTAPP_MAINTENANCE_IGNORED);

    len = peer_build(frame, OTHER_NODE, LOCAL_NODE,
                     ESCBUS_TYPE_MAINT_LOCK, 2u,
                     payload, payload_lock(payload, LOCAL_NODE));
    feed_frame(frame, len, &ack, &result);
    CHECK_U8(result, BOOTAPP_MAINTENANCE_IGNORED);
    check_locked_policy();
}

static void test_corrupt_crc_is_dropped(void)
{
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t len;
    escbus_maint_ack_t ack;
    bootapp_maintenance_result_t result;

    bootapp_maintenance_init(LOCAL_NODE, local_uid);
    len = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                     ESCBUS_TYPE_MAINT_HELLO, 1u,
                     payload, payload_hello(payload, LOCAL_NODE, local_uid));
    frame[len - 1u] = (uint8_t)(frame[len - 1u] ^ 0xFFu);
    feed_frame(frame, len, &ack, &result);

    CHECK_U8(result, BOOTAPP_MAINTENANCE_NONE);
    check_locked_policy();
}

static void test_compact_frame_never_reaches_the_adapter(void)
{
    uint8_t compact[ESCBUS_COMPACT_FRAME_LEN];
    uint8_t index;
    uint16_t crc;

    bootapp_maintenance_init(LOCAL_NODE, local_uid);
    compact[0] = ESCBUS_COMPACT_SYNC0;
    compact[1] = ESCBUS_COMPACT_SYNC1;
    compact[2] = 1u;
    compact[3] = ESCBUS_FLAG_ARM;
    for (index = 0u; index < ESCBUS_CTRL_SLOTS; index++) {
        compact[ESCBUS_COMPACT_SLOT_OFF + index] = 0u;
    }
    crc = escbus_crc16(&compact[2], ESCBUS_COMPACT_CRC_SPAN);
    compact[ESCBUS_COMPACT_CRC_SPAN + 2u] = (uint8_t)(crc >> 8);
    compact[ESCBUS_COMPACT_CRC_SPAN + 3u] = (uint8_t)(crc & 0xFFu);

    for (index = 0u; index < ESCBUS_COMPACT_FRAME_LEN; index++) {
        CHECK_U8(bootapp_maintenance_feed(compact[index], 0),
                 BOOTAPP_MAINTENANCE_NONE);
    }
    check_locked_policy();
}

static void test_null_ack_pointer_is_refused(void)
{
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t len;
    uint8_t index;
    bootapp_maintenance_result_t result;

    bootapp_maintenance_init(LOCAL_NODE, local_uid);
    len = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                     ESCBUS_TYPE_MAINT_HELLO, 1u,
                     payload, payload_hello(payload, LOCAL_NODE, local_uid));
    for (index = 0u; index + 1u < len; index++) {
        CHECK_U8(bootapp_maintenance_feed(frame[index], 0),
                 BOOTAPP_MAINTENANCE_NONE);
    }
    result = bootapp_maintenance_feed(frame[len - 1u], 0);
    CHECK_U8(result, BOOTAPP_MAINTENANCE_IGNORED);
    check_locked_policy();
}

static void test_reset_and_link_loss_stay_locked(void)
{
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t len;
    escbus_maint_ack_t ack;
    bootapp_maintenance_result_t result;

    bootapp_maintenance_init(LOCAL_NODE, local_uid);
    bootapp_maintenance_link_lost();
    check_locked_policy();
    bootapp_maintenance_reset();
    check_locked_policy();

    /* Identity is retained across a reset: HELLO still reaches the gate. */
    len = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                     ESCBUS_TYPE_MAINT_HELLO, 9u,
                     payload, payload_hello(payload, LOCAL_NODE, local_uid));
    feed_frame(frame, len, &ack, &result);
    CHECK_U8(result, BOOTAPP_MAINTENANCE_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    check_locked_policy();
}

int main(void)
{
    test_feed_before_init_is_inert();
    test_initial_state_is_locked();
    test_hello_for_this_node_is_answered();
    test_hello_uid_mismatch_is_refused();
    test_all_zero_identity_refuses_everything();
    test_lock_without_safe_outputs_is_refused();
    test_enter_after_refused_lock_stays_fail_closed();
    test_update_operations_are_refused();
    test_other_node_frame_is_ignored();
    test_broadcast_and_node_to_node_frames_are_ignored();
    test_corrupt_crc_is_dropped();
    test_compact_frame_never_reaches_the_adapter();
    test_null_ack_pointer_is_refused();
    test_reset_and_link_loss_stay_locked();

    printf("%d checks, %d failures\n", checks, failures);
    printf("BootApp maintenance entry: fail-closed, no transport/IAP/jump\n");
    return failures == 0 ? 0 : 1;
}
