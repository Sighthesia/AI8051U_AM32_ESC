/*
 * Host tests for the typed maintenance-request adapter.
 *
 * These tests compile the real escbus.c decoders, the pure Task 2 session,
 * the pure maintenance gate and the adapter itself.  The IAP model is used
 * only as a fixture behind the injected callbacks; the adapter never calls it
 * directly.  No UART, flash register, reset, jump or motor path is touched.
 *
 * The compact CTRL limitation is not exercised here because compact frames
 * have no TYPE/dst/LEN and therefore cannot reach this typed dispatch layer.
 */

#include <stdio.h>

#include "escupdate_maint_adapter.h"
#include "bootloader_iap.h"
#include "iap_model.h"

#define LOCAL_NODE          3u
#define OTHER_NODE          4u
#define SESSION_NONCE       0x1234u
#define SECOND_NONCE        0x2345u
#define IMAGE_LENGTH        ((uint16_t)ESCUPDATE_IMAGE_MIN_BYTES)
#define FIRST_CHUNK         22u
#define SECOND_CHUNK        22u
#define THIRD_CHUNK         22u

static const uint8_t local_uid[7] = {
    0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u, 0x77u
};

static const uint8_t other_uid[7] = {
    0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u, 0x78u
};

static uint8_t test_image[IMAGE_LENGTH];

typedef struct adapter_fixture {
    iap_model_t model;
    escupdate_manifest_t pending;
    uint16_t generation;
    uint8_t safe_ok;
    uint8_t erase_ok;
    uint8_t erase_fault_mode;  /* 1 command rejected, 2 post-erase readback */
    uint8_t write_ok;
    uint8_t verify_ok;
    uint8_t commit_ok;
    uint8_t run_ok;
    uint16_t safe_calls;
    uint16_t erase_calls;
    uint16_t write_calls;
    uint16_t verify_calls;
    uint16_t commit_calls;
    uint16_t run_calls;
    uint16_t last_image_length;
    uint32_t last_image_crc32;
} adapter_fixture_t;

static adapter_fixture_t fixture;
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

static void check_u16(uint16_t actual, uint16_t expected, int line)
{
    checks++;
    if (actual != expected) {
        failures++;
        printf("FAIL line %d: 0x%04X, expected 0x%04X\n",
               line, (unsigned int)actual, (unsigned int)expected);
    }
}

#define CHECK(condition) check_impl((condition), #condition, __LINE__)
#define CHECK_U8(actual, expected) check_u8((actual), (expected), __LINE__)
#define CHECK_U16(actual, expected) check_u16((actual), (expected), __LINE__)

static void fixture_init(void)
{
    uint32_t crc;

    iap_model_init(&fixture.model);
    fixture.generation = 1u;
    fixture.safe_ok = 1u;
    fixture.erase_ok = 1u;
    fixture.erase_fault_mode = 0u;
    fixture.write_ok = 1u;
    fixture.verify_ok = 1u;
    fixture.commit_ok = 1u;
    fixture.run_ok = 1u;
    fixture.safe_calls = 0u;
    fixture.erase_calls = 0u;
    fixture.write_calls = 0u;
    fixture.verify_calls = 0u;
    fixture.commit_calls = 0u;
    fixture.run_calls = 0u;
    fixture.last_image_length = 0u;
    fixture.last_image_crc32 = 0ul;
    crc = escupdate_crc32(test_image, IMAGE_LENGTH);
    fixture.pending.magic = ESCUPDATE_MANIFEST_MAGIC;
    fixture.pending.abi = ESCUPDATE_MANIFEST_ABI;
    fixture.pending.image_length = IMAGE_LENGTH;
    fixture.pending.crc32 = crc;
    fixture.pending.generation = fixture.generation;
    fixture.pending.target_origin = ESCUPDATE_APP_ORIGIN;
    fixture.pending.image_abi = ESCUPDATE_IMAGE_ABI;
}

static escupdate_maint_io_result_t fixture_safe_outputs(void *context)
{
    adapter_fixture_t *state;

    state = (adapter_fixture_t *)context;
    state->safe_calls++;
    return (escupdate_maint_io_result_t)(state->safe_ok != 0u
        ? ESCUPDATE_MAINT_IO_DURABLE : ESCUPDATE_MAINT_IO_FAILED);
}

static escupdate_maint_io_result_t fixture_erase_app(void *context,
                                                     uint16_t image_length,
                                                     uint32_t image_crc32,
                                                     uint32_t target_origin,
                                                     uint16_t image_abi,
                                                     uint8_t *done)
{
    adapter_fixture_t *state;

    iap_result_t result;

    state = (adapter_fixture_t *)context;
    if (done == 0) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    *done = 0u;
    state->erase_calls++;
    state->last_image_length = image_length;
    state->last_image_crc32 = image_crc32;
    if (state->erase_ok == 0u) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    state->pending.image_length = image_length;
    state->pending.crc32 = image_crc32;
    state->pending.target_origin = target_origin;
    state->pending.image_abi = image_abi;
    if (iap_manifest_invalidate(&state->model, &state->pending) != IAP_OK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    if (state->erase_fault_mode == 1u) {
        iap_model_cut_erases_after(&state->model, 0ul);
    } else if (state->erase_fault_mode == 2u) {
        iap_model_fail_erase_readback_after(&state->model, 0ul);
    }
    result = iap_erase_app(&state->model);
    if (result == IAP_ERR_FAULT) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    if (result == IAP_ERR_READBACK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    if (result != IAP_OK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    *done = 1u;
    return ESCUPDATE_MAINT_IO_DURABLE;
}

static escupdate_maint_io_result_t fixture_write_chunk(void *context,
                                                       uint32_t address,
                                                       const uint8_t *bytes,
                                                       uint16_t length)
{
    adapter_fixture_t *state;
    uint32_t crc;

    state = (adapter_fixture_t *)context;
    state->write_calls++;
    if (state->write_ok == 0u) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    if (iap_write_chunk(&state->model, address, bytes, length) != IAP_OK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    crc = 0ul;
    if (iap_read_crc(&state->model, address, length, &crc) != IAP_OK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    if (crc != escupdate_crc32(bytes, length)) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    return ESCUPDATE_MAINT_IO_DURABLE;
}

static escupdate_maint_io_result_t fixture_verify_app(void *context,
                                                      uint16_t image_length,
                                                      uint32_t *actual_crc32)
{
    adapter_fixture_t *state;
    uint32_t crc;

    state = (adapter_fixture_t *)context;
    state->verify_calls++;
    if (state->verify_ok == 0u) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    crc = 0ul;
    if (iap_read_crc(&state->model, ESCUPDATE_APP_ORIGIN, image_length,
                     &crc) != IAP_OK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    *actual_crc32 = crc;
    return ESCUPDATE_MAINT_IO_DURABLE;
}

static escupdate_maint_io_result_t fixture_commit_manifest(
    void *context, uint16_t image_length, uint32_t image_crc32,
    uint32_t target_origin, uint16_t image_abi)
{
    adapter_fixture_t *state;
    escupdate_manifest_t manifest;

    state = (adapter_fixture_t *)context;
    state->commit_calls++;
    if (state->commit_ok == 0u) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    manifest.magic = ESCUPDATE_MANIFEST_MAGIC;
    manifest.abi = ESCUPDATE_MANIFEST_ABI;
    manifest.image_length = image_length;
    manifest.crc32 = image_crc32;
    manifest.generation = state->generation;
    manifest.target_origin = target_origin;
    manifest.image_abi = image_abi;
    if (iap_manifest_commit(&state->model, &manifest) != IAP_OK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    return ESCUPDATE_MAINT_IO_DURABLE;
}

static escupdate_maint_io_result_t fixture_confirm_run(void *context)
{
    adapter_fixture_t *state;
    escupdate_manifest_t manifest;

    state = (adapter_fixture_t *)context;
    state->run_calls++;
    if (state->run_ok == 0u) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    if (iap_manifest_valid(&state->model, &manifest) != IAP_OK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    return ESCUPDATE_MAINT_IO_DURABLE;
}

static escupdate_maint_ops_t fixture_ops(void)
{
    escupdate_maint_ops_t ops;

    ops.context = &fixture;
    ops.safe_outputs = fixture_safe_outputs;
    ops.erase_app = fixture_erase_app;
    ops.write_chunk = fixture_write_chunk;
    ops.verify_app = fixture_verify_app;
    ops.commit_manifest = fixture_commit_manifest;
    ops.confirm_run = fixture_confirm_run;
    return ops;
}

static void frame_init(escbus_frame_t *frame, uint8_t type, uint8_t dst,
                       uint8_t seq, uint8_t *payload, uint8_t len)
{
    frame->type = type;
    frame->src = ESCBUS_ADDR_FC;
    frame->dst = dst;
    frame->seq = seq;
    frame->len = len;
    frame->payload = payload;
}

static void put_le16(uint8_t *raw, uint16_t value)
{
    raw[0] = (uint8_t)(value & 0xFFu);
    raw[1] = (uint8_t)(value >> 8);
}

static void put_le32(uint8_t *raw, uint32_t value)
{
    raw[0] = (uint8_t)(value & 0xFFul);
    raw[1] = (uint8_t)((value >> 8) & 0xFFul);
    raw[2] = (uint8_t)((value >> 16) & 0xFFul);
    raw[3] = (uint8_t)((value >> 24) & 0xFFul);
}

static uint8_t build_lock(uint8_t *payload, uint8_t node)
{
    payload[0] = node;
    return ESCBUS_MAINT_LOCK_LEN;
}

static uint8_t build_hello(uint8_t *payload, uint8_t node,
                           const uint8_t *uid)
{
    uint8_t index;

    payload[0] = node;
    for (index = 0u; index < 7u; index++) {
        payload[1u + index] = uid[index];
    }
    return ESCBUS_MAINT_HELLO_LEN;
}

static uint8_t build_enter(uint8_t *payload, uint8_t node, const uint8_t *uid,
                           uint16_t nonce)
{
    (void)build_hello(payload, node, uid);
    put_le16(&payload[8], nonce);
    return ESCBUS_MAINT_ENTER_LEN;
}

static uint8_t build_erase_declared(uint8_t *payload, uint16_t token,
                                    uint16_t image_length, uint32_t image_crc32,
                                    uint32_t target_origin,
                                    uint16_t image_abi)
{
    put_le16(&payload[0], token);
    put_le16(&payload[2], image_length);
    put_le32(&payload[4], image_crc32);
    put_le32(&payload[8], target_origin);
    put_le16(&payload[12], image_abi);
    return ESCBUS_MAINT_ERASE_LEN;
}

static uint8_t build_erase(uint8_t *payload, uint16_t token,
                           uint16_t image_length, uint32_t image_crc32)
{
    return build_erase_declared(payload, token, image_length, image_crc32,
                                ESCUPDATE_APP_ORIGIN, ESCUPDATE_IMAGE_ABI);
}

static uint8_t build_data(uint8_t *payload, uint16_t token, uint16_t sequence,
                          uint32_t offset, const uint8_t *chunk,
                          uint8_t chunk_len)
{
    uint8_t index;

    put_le16(&payload[0], token);
    put_le16(&payload[2], sequence);
    payload[4] = (uint8_t)(offset & 0xFFul);
    payload[5] = (uint8_t)((offset >> 8) & 0xFFul);
    payload[6] = (uint8_t)((offset >> 16) & 0xFFul);
    payload[7] = chunk_len;
    for (index = 0u; index < chunk_len; index++) {
        payload[8u + index] = chunk[index];
    }
    return (uint8_t)(ESCBUS_MAINT_DATA_HEADER_LEN + chunk_len);
}

static uint8_t build_token(uint8_t *payload, uint16_t token)
{
    put_le16(payload, token);
    return ESCBUS_MAINT_TOKEN_LEN;
}

static int uid_is_zero(const uint8_t *uid)
{
    uint8_t index;
    uint8_t any;

    any = 0u;
    for (index = 0u; index < 7u; index++) {
        any = (uint8_t)(any | uid[index]);
    }
    return any == 0u;
}

static int ack_encodes(const escbus_maint_ack_t *ack)
{
    uint8_t raw[ESCBUS_MAINT_ACK_LEN];

    return escbus_maint_encode_ack(ack, raw, (uint8_t)sizeof(raw)) == 1u;
}

static void expect_ack_shape(const escbus_maint_ack_t *ack, uint8_t request,
                             uint8_t seq)
{
    CHECK_U8(ack->request, request);
    CHECK_U8(ack->node, LOCAL_NODE);
    CHECK_U8(ack->request_seq, seq);
    CHECK(ack_encodes(ack));
}

static void expect_uid_zero(const escbus_maint_ack_t *ack)
{
    CHECK(uid_is_zero(ack->uid));
}

static void expect_uid_local(const escbus_maint_ack_t *ack)
{
    uint8_t index;

    for (index = 0u; index < 7u; index++) {
        CHECK_U8(ack->uid[index], local_uid[index]);
    }
}

static void init_default(void)
{
    escupdate_maint_adapter_init(LOCAL_NODE, local_uid, 0);
}

static void init_fixture(int full_iap)
{
    escupdate_maint_ops_t ops;

    fixture_init();
    if (full_iap != 0) {
        ops = fixture_ops();
        escupdate_maint_adapter_init(LOCAL_NODE, local_uid, &ops);
    } else {
        ops.context = &fixture;
        ops.safe_outputs = fixture_safe_outputs;
        ops.erase_app = 0;
        ops.write_chunk = 0;
        ops.verify_app = 0;
        ops.commit_manifest = 0;
        ops.confirm_run = 0;
        escupdate_maint_adapter_init(LOCAL_NODE, local_uid, &ops);
    }
}

static void test_non_maint_and_addressing_are_ignored(void)
{
    escbus_frame_t frame;
    escbus_maint_ack_t ack;
    uint8_t payload[ESCBUS_MAINT_DATA_MAX_LEN];

    init_default();

    frame_init(&frame, ESCBUS_TYPE_CTRL, LOCAL_NODE, 1u, payload, 0u);
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_IGNORED);

    frame_init(&frame, ESCBUS_TYPE_MAINT_LOCK, OTHER_NODE, 2u,
               payload, build_lock(payload, OTHER_NODE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_IGNORED);

    frame_init(&frame, ESCBUS_TYPE_MAINT_LOCK, ESCBUS_ADDR_BROADCAST, 3u,
               payload, build_lock(payload, LOCAL_NODE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_IGNORED);

    frame_init(&frame, ESCBUS_TYPE_MAINT_LOCK, LOCAL_NODE, 4u,
               payload, build_lock(payload, LOCAL_NODE));
    frame.src = LOCAL_NODE;
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_IGNORED);

    frame_init(&frame, ESCBUS_TYPE_MAINT_ACK, LOCAL_NODE, 5u,
               payload, 0u);
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_IGNORED);

    /* Malformed MAINT payloads are dropped without an ACK (section 6.4.2). */
    frame_init(&frame, ESCBUS_TYPE_MAINT_LOCK, LOCAL_NODE, 6u, payload, 0u);
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_IGNORED);

    frame_init(&frame, ESCBUS_TYPE_MAINT_DATA, LOCAL_NODE, 7u, payload, 8u);
    payload[7] = 0u;
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_IGNORED);
}

static void test_payload_node_mismatch_is_refused(void)
{
    escbus_frame_t frame;
    escbus_maint_ack_t ack;
    uint8_t payload[ESCBUS_MAINT_DATA_MAX_LEN];

    init_default();

    frame_init(&frame, ESCBUS_TYPE_MAINT_LOCK, LOCAL_NODE, 0x21u,
               payload, build_lock(payload, OTHER_NODE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_LOCK, 0x21u);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_NODE);

    frame_init(&frame, ESCBUS_TYPE_MAINT_HELLO, LOCAL_NODE, 0x22u,
               payload, build_hello(payload, OTHER_NODE, local_uid));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_HELLO, 0x22u);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_NODE);
    expect_uid_zero(&ack);

    frame_init(&frame, ESCBUS_TYPE_MAINT_ENTER, LOCAL_NODE, 0x23u,
               payload, build_enter(payload, OTHER_NODE, local_uid,
                                    SESSION_NONCE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_ENTER, 0x23u);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_NODE);
    expect_uid_zero(&ack);
}

static void test_default_stubs_fail_closed(void)
{
    escbus_frame_t frame;
    escbus_maint_ack_t ack;
    uint8_t payload[ESCBUS_MAINT_DATA_MAX_LEN];

    init_default();
    CHECK_U8(escupdate_maint_adapter_normal_allowed(), 0u);
    CHECK_U8(escupdate_maint_adapter_telemetry_allowed(), 0u);
    CHECK_U8(escupdate_maint_adapter_force_zero(), 1u);

    frame_init(&frame, ESCBUS_TYPE_MAINT_LOCK, LOCAL_NODE, 0x31u,
               payload, build_lock(payload, LOCAL_NODE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_LOCK, 0x31u);
    /* A missing safe-output callback is a durable-callback failure, not a
     * state violation: the gate is LOCKED but cannot confirm the outputs. */
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_IO);
    CHECK_U16(ack.token, 0u);
    expect_uid_zero(&ack);
    CHECK_U8(escupdate_maint_adapter_normal_allowed(), 0u);
    CHECK_U8(escupdate_maint_adapter_force_zero(), 1u);

    /* HELLO is an identity probe and needs no output callback. */
    frame_init(&frame, ESCBUS_TYPE_MAINT_HELLO, LOCAL_NODE, 0x32u,
               payload, build_hello(payload, LOCAL_NODE, local_uid));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_HELLO, 0x32u);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    expect_uid_local(&ack);

    /* A stale UID is refused and the ACK carries no identity. */
    frame_init(&frame, ESCBUS_TYPE_MAINT_HELLO, LOCAL_NODE, 0x36u,
               payload, build_hello(payload, LOCAL_NODE, other_uid));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_HELLO, 0x36u);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_UID);
    expect_uid_zero(&ack);

    /* ENTER can reach the session, but no update callback exists. */
    frame_init(&frame, ESCBUS_TYPE_MAINT_ENTER, LOCAL_NODE, 0x33u,
               payload, build_enter(payload, LOCAL_NODE, local_uid,
                                    SESSION_NONCE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_ENTER, 0x33u);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK(ack.token != 0u);
    expect_uid_local(&ack);

    frame_init(&frame, ESCBUS_TYPE_MAINT_ERASE, LOCAL_NODE, 0x34u,
               payload, build_erase(payload, ack.token, IMAGE_LENGTH,
                                    escupdate_crc32(test_image, IMAGE_LENGTH)));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_ERASE, 0x34u);
    /* No erase callback exists, so the refusal is ERR_IO, not a state error. */
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_IO);
    CHECK_U16(ack.token, 0u);
    CHECK_U8(escupdate_maint_adapter_force_zero(), 1u);

    /* EXIT also requires the safe-output callback, so it cannot unlock. */
    frame_init(&frame, ESCBUS_TYPE_MAINT_EXIT, LOCAL_NODE, 0x35u,
               payload, 0u);
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_EXIT, 0x35u);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_STATE);
    CHECK_U8(escupdate_maint_adapter_normal_allowed(), 0u);
}

static void test_missing_iap_callbacks_refuse_update(void)
{
    escbus_frame_t frame;
    escbus_maint_ack_t ack;
    uint8_t payload[ESCBUS_MAINT_DATA_MAX_LEN];
    uint16_t token;
    uint32_t crc;

    init_fixture(0);
    crc = escupdate_crc32(test_image, IMAGE_LENGTH);

    frame_init(&frame, ESCBUS_TYPE_MAINT_LOCK, LOCAL_NODE, 0x41u,
               payload, build_lock(payload, LOCAL_NODE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);

    frame_init(&frame, ESCBUS_TYPE_MAINT_ENTER, LOCAL_NODE, 0x42u,
               payload, build_enter(payload, LOCAL_NODE, local_uid,
                                    SESSION_NONCE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    token = ack.token;
    CHECK(token != 0u);

    frame_init(&frame, ESCBUS_TYPE_MAINT_ERASE, LOCAL_NODE, 0x43u,
               payload, build_erase(payload, token, IMAGE_LENGTH, crc));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_ERASE, 0x43u);
    /* A missing durable erase callback is not a state violation: the gate is
     * LOCKED and the handshake stands, so the wire says ERR_IO, not 0x13. */
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_IO);
    CHECK_U16(ack.token, 0u);
    CHECK_U16(fixture.erase_calls, 0u);

    frame_init(&frame, ESCBUS_TYPE_MAINT_DATA, LOCAL_NODE, 0x44u,
               payload, build_data(payload, token, 1u, 0ul, test_image,
                                   FIRST_CHUNK));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    /* That failure did lock the gate down, so the next request is a real state
     * refusal. */
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_STATE);
    CHECK_U16(ack.token, 0u);
    CHECK_U8(escupdate_maint_adapter_force_zero(), 1u);
    CHECK_U8(escupdate_maint_adapter_normal_allowed(), 0u);
}

static void send_remaining_chunks(escbus_frame_t *frame,
                                    escbus_maint_ack_t *ack,
                                    uint8_t *payload, uint16_t token,
                                    uint8_t *seq, uint16_t relative)
{
    uint16_t chunk;
    uint16_t sequence;

    sequence = 4u;
    while (relative < IMAGE_LENGTH) {
        chunk = (uint16_t)(IMAGE_LENGTH - relative);
        if (chunk > (uint16_t)ESCBUS_MAINT_DATA_MAX_CHUNK) {
            chunk = (uint16_t)ESCBUS_MAINT_DATA_MAX_CHUNK;
        }
        frame_init(frame, ESCBUS_TYPE_MAINT_DATA, LOCAL_NODE, *seq, payload,
                   build_data(payload, token, sequence, (uint32_t)relative,
                              &test_image[relative], (uint8_t)chunk));
        CHECK_U8(escupdate_maint_adapter_handle(frame, ack),
                 ESCUPDATE_MAINT_ADAPTER_ACK);
        CHECK_U8(ack->status, ESCBUS_MAINT_STATUS_ACCEPTED);
        (*seq)++;
        sequence++;
        relative = (uint16_t)(relative + chunk);
    }
}

/* ERASE is exactly 14 bytes and the declaration is checked before the
 * session moves or a durable callback runs.  A corrected frame in the same
 * ACTIVE session is accepted. */
static void test_erase_exact_length_and_declaration(void)
{
    escbus_frame_t frame;
    escbus_maint_ack_t ack;
    uint8_t payload[ESCBUS_MAINT_DATA_MAX_LEN];
    uint16_t token;
    uint32_t crc;

    init_fixture(1);
    crc = escupdate_crc32(test_image, IMAGE_LENGTH);

    frame_init(&frame, ESCBUS_TYPE_MAINT_LOCK, LOCAL_NODE, 0xA1u,
               payload, build_lock(payload, LOCAL_NODE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    frame_init(&frame, ESCBUS_TYPE_MAINT_ENTER, LOCAL_NODE, 0xA2u,
               payload, build_enter(payload, LOCAL_NODE, local_uid,
                                    SESSION_NONCE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    token = ack.token;
    CHECK(token != 0u);

    /* Legacy 8-byte payload and the adjacent lengths are dropped, not ACKed. */
    build_erase_declared(payload, token, IMAGE_LENGTH, crc,
                         ESCUPDATE_APP_ORIGIN, ESCUPDATE_IMAGE_ABI);
    frame_init(&frame, ESCBUS_TYPE_MAINT_ERASE, LOCAL_NODE, 0xA3u, payload,
               (uint8_t)(ESCBUS_MAINT_ERASE_LEN - 6u));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_IGNORED);

    frame_init(&frame, ESCBUS_TYPE_MAINT_ERASE, LOCAL_NODE, 0xA4u, payload,
               (uint8_t)(ESCBUS_MAINT_ERASE_LEN - 1u));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_IGNORED);

    frame_init(&frame, ESCBUS_TYPE_MAINT_ERASE, LOCAL_NODE, 0xA5u, payload,
               (uint8_t)(ESCBUS_MAINT_ERASE_LEN + 1u));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_IGNORED);
    CHECK_U16(fixture.erase_calls, 0u);

    /* Wrong literal origin and wrong image ABI map to ERR_DECLARATION. */
    frame_init(&frame, ESCBUS_TYPE_MAINT_ERASE, LOCAL_NODE, 0xA6u, payload,
               build_erase_declared(payload, token, IMAGE_LENGTH, crc,
                                    ESCUPDATE_APP_ORIGIN + 1ul,
                                    ESCUPDATE_IMAGE_ABI));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_DECLARATION);
    CHECK_U16(fixture.erase_calls, 0u);

    frame_init(&frame, ESCBUS_TYPE_MAINT_ERASE, LOCAL_NODE, 0xA7u, payload,
               build_erase_declared(payload, token, IMAGE_LENGTH, crc,
                                    ESCUPDATE_APP_ORIGIN,
                                    (uint16_t)(ESCUPDATE_IMAGE_ABI + 1u)));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_DECLARATION);
    CHECK_U16(fixture.erase_calls, 0u);

    /* The session is still ACTIVE: the corrected frame erases exactly once. */
    frame_init(&frame, ESCBUS_TYPE_MAINT_ERASE, LOCAL_NODE, 0xA8u, payload,
               build_erase(payload, token, IMAGE_LENGTH, crc));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U16(fixture.erase_calls, 1u);
}

static void test_full_session_and_ack_context(void)
{
    escbus_frame_t frame;
    escbus_maint_ack_t ack;
    uint8_t payload[ESCBUS_MAINT_DATA_MAX_LEN];
    uint16_t token;
    uint32_t crc;
    uint8_t seq;

    init_fixture(1);
    crc = escupdate_crc32(test_image, IMAGE_LENGTH);
    seq = 0x50u;

    frame_init(&frame, ESCBUS_TYPE_MAINT_LOCK, LOCAL_NODE, seq,
               payload, build_lock(payload, LOCAL_NODE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_LOCK, seq);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U16(ack.token, 0u);
    expect_uid_zero(&ack);
    CHECK_U8(escupdate_maint_adapter_normal_allowed(), 0u);
    CHECK_U8(escupdate_maint_adapter_force_zero(), 1u);

    seq++;
    frame_init(&frame, ESCBUS_TYPE_MAINT_HELLO, LOCAL_NODE, seq,
               payload, build_hello(payload, LOCAL_NODE, local_uid));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_HELLO, seq);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    expect_uid_local(&ack);

    seq++;
    frame_init(&frame, ESCBUS_TYPE_MAINT_ENTER, LOCAL_NODE, seq,
               payload, build_enter(payload, LOCAL_NODE, local_uid,
                                    SESSION_NONCE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_ENTER, seq);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    token = ack.token;
    CHECK(token != 0u);
    expect_uid_local(&ack);

    /* A second ENTER while ACTIVE is refused and carries no identity. */
    seq++;
    frame_init(&frame, ESCBUS_TYPE_MAINT_ENTER, LOCAL_NODE, seq,
               payload, build_enter(payload, LOCAL_NODE, local_uid,
                                    SESSION_NONCE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_ENTER, seq);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_STATE);
    CHECK_U16(ack.token, 0u);
    expect_uid_zero(&ack);

    /* Wrong token is refused and the ACK carries no token. */
    seq++;
    frame_init(&frame, ESCBUS_TYPE_MAINT_ERASE, LOCAL_NODE, seq,
               payload, build_erase(payload, (uint16_t)(token ^ 0xFFFFu),
                                    IMAGE_LENGTH, crc));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_ERASE, seq);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_TOKEN);
    CHECK_U16(ack.token, 0u);

    seq++;
    frame_init(&frame, ESCBUS_TYPE_MAINT_ERASE, LOCAL_NODE, seq,
               payload, build_erase(payload, token, IMAGE_LENGTH, crc));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_ERASE, seq);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U16(ack.token, token);
    CHECK_U16(fixture.erase_calls, 1u);
    CHECK_U16(fixture.last_image_length, IMAGE_LENGTH);
    CHECK_U16((uint16_t)fixture.last_image_crc32,
              (uint16_t)(crc & 0xFFFFu));

    /* The wire sequence starts at one and maps to Task 2's zero-based
     * internal counter. Zero and jumps are refused. */
    seq++;
    frame_init(&frame, ESCBUS_TYPE_MAINT_DATA, LOCAL_NODE, seq,
               payload, build_data(payload, token, 0u, 0ul, test_image,
                                   FIRST_CHUNK));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_DATA, seq);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_SEQUENCE);
    CHECK_U8(ack.series, 0u);
    CHECK_U16(ack.token, 0u);

    seq++;
    frame_init(&frame, ESCBUS_TYPE_MAINT_DATA, LOCAL_NODE, seq,
               payload, build_data(payload, token, 1u, 4ul, test_image,
                                   FIRST_CHUNK));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_DATA, seq);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_OFFSET);
    CHECK_U8(ack.series, 1u);
    CHECK_U16(ack.token, token);

    seq++;
    frame_init(&frame, ESCBUS_TYPE_MAINT_DATA, LOCAL_NODE, seq,
               payload, build_data(payload, token, 1u, 0ul, test_image,
                                   FIRST_CHUNK));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_DATA, seq);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(ack.series, 1u);
    CHECK_U16(ack.token, token);

    seq++;
    frame_init(&frame, ESCBUS_TYPE_MAINT_DATA, LOCAL_NODE, seq,
               payload, build_data(payload, token, 2u, FIRST_CHUNK,
                                   &test_image[FIRST_CHUNK], SECOND_CHUNK));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_DATA, seq);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(ack.series, 2u);
    CHECK_U16(ack.token, token);

    seq++;
    frame_init(&frame, ESCBUS_TYPE_MAINT_DATA, LOCAL_NODE, seq,
               payload, build_data(payload, token, 3u,
                                   FIRST_CHUNK + SECOND_CHUNK,
                                   &test_image[FIRST_CHUNK + SECOND_CHUNK],
                                   THIRD_CHUNK));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_DATA, seq);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(ack.series, 3u);
    CHECK_U16(ack.token, token);

    seq++;
    send_remaining_chunks(&frame, &ack, payload, token, &seq,
                          (uint16_t)(FIRST_CHUNK + SECOND_CHUNK
                                     + THIRD_CHUNK));
    CHECK_U16(fixture.write_calls, (uint16_t)(IMAGE_LENGTH
                                              / ESCUPDATE_MAX_CHUNK_BYTES));

    frame_init(&frame, ESCBUS_TYPE_MAINT_VERIFY, LOCAL_NODE, seq,
               payload, build_token(payload, (uint16_t)(token ^ 0xFFFFu)));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_VERIFY, seq);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_TOKEN);
    CHECK_U16(ack.token, 0u);

    seq++;
    frame_init(&frame, ESCBUS_TYPE_MAINT_VERIFY, LOCAL_NODE, seq,
               payload, build_token(payload, token));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_VERIFY, seq);
    /* Progress only: reading the image and committing the manifest happen in
     * the poll loop, which answers the same request again. */
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U16(ack.token, token);
    CHECK_U8(escupdate_maint_adapter_verify_step(&ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_VERIFY, seq);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_VERIFIED);
    CHECK_U16(ack.token, token);
    CHECK_U16(fixture.verify_calls, 1u);
    CHECK_U16(fixture.commit_calls, 1u);

    seq++;
    frame_init(&frame, ESCBUS_TYPE_MAINT_RUN, LOCAL_NODE, seq,
               payload, build_token(payload, token));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_RUN, seq);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_COMMITTED);
    CHECK_U16(ack.token, token);
    CHECK_U16(fixture.run_calls, 1u);

    /* ABORT clears the handshake but preserves the last nonce.  Reusing that
     * nonce after a fresh LOCK is refused. */
    seq++;
    frame_init(&frame, ESCBUS_TYPE_MAINT_ABORT, LOCAL_NODE, seq, payload, 0u);
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_ABORT, seq);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U16(ack.token, 0u);

    seq++;
    frame_init(&frame, ESCBUS_TYPE_MAINT_LOCK, LOCAL_NODE, seq,
               payload, build_lock(payload, LOCAL_NODE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);

    seq++;
    frame_init(&frame, ESCBUS_TYPE_MAINT_ENTER, LOCAL_NODE, seq,
               payload, build_enter(payload, LOCAL_NODE, local_uid,
                                    SESSION_NONCE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_ENTER, seq);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_NONCE);
    CHECK_U16(ack.token, 0u);
    expect_uid_zero(&ack);

    /* RUN leaves the session COMMITTED, not ACTIVE, so EXIT is refused. */
    seq++;
    frame_init(&frame, ESCBUS_TYPE_MAINT_EXIT, LOCAL_NODE, seq, payload, 0u);
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_EXIT, seq);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_STATE);
    CHECK_U8(escupdate_maint_adapter_normal_allowed(), 0u);
    CHECK_U8(escupdate_maint_adapter_force_zero(), 1u);
}

static void test_exit_requires_fresh_handshake(void)
{
    escbus_frame_t frame;
    escbus_maint_ack_t ack;
    uint8_t payload[ESCBUS_MAINT_DATA_MAX_LEN];

    init_fixture(1);

    frame_init(&frame, ESCBUS_TYPE_MAINT_LOCK, LOCAL_NODE, 0x61u,
               payload, build_lock(payload, LOCAL_NODE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);

    /* EXIT before ENTER is refused (no handshake). */
    frame_init(&frame, ESCBUS_TYPE_MAINT_EXIT, LOCAL_NODE, 0x62u, payload, 0u);
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_STATE);

    frame_init(&frame, ESCBUS_TYPE_MAINT_ENTER, LOCAL_NODE, 0x63u,
               payload, build_enter(payload, LOCAL_NODE, local_uid,
                                    SESSION_NONCE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);

    frame_init(&frame, ESCBUS_TYPE_MAINT_EXIT, LOCAL_NODE, 0x64u, payload, 0u);
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(escupdate_maint_adapter_normal_allowed(), 1u);
    CHECK_U8(escupdate_maint_adapter_telemetry_allowed(), 1u);
    CHECK_U8(escupdate_maint_adapter_force_zero(), 0u);

    /* A normal-mode LOCK wins and forces zero again. */
    frame_init(&frame, ESCBUS_TYPE_MAINT_LOCK, LOCAL_NODE, 0x65u,
               payload, build_lock(payload, LOCAL_NODE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(escupdate_maint_adapter_normal_allowed(), 0u);
    CHECK_U8(escupdate_maint_adapter_force_zero(), 1u);
}

static void test_reset_link_loss_and_timeout_stay_locked(void)
{
    escbus_frame_t frame;
    escbus_maint_ack_t ack;
    uint8_t payload[ESCBUS_MAINT_DATA_MAX_LEN];

    init_fixture(1);

    frame_init(&frame, ESCBUS_TYPE_MAINT_LOCK, LOCAL_NODE, 0x71u,
               payload, build_lock(payload, LOCAL_NODE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    frame_init(&frame, ESCBUS_TYPE_MAINT_ENTER, LOCAL_NODE, 0x72u,
               payload, build_enter(payload, LOCAL_NODE, local_uid,
                                    SESSION_NONCE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);

    escupdate_maint_adapter_link_lost();
    CHECK_U8(escupdate_maint_adapter_normal_allowed(), 0u);
    CHECK_U8(escupdate_maint_adapter_force_zero(), 1u);
    frame_init(&frame, ESCBUS_TYPE_MAINT_EXIT, LOCAL_NODE, 0x73u, payload, 0u);
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_STATE);

    /* Re-handshake, then a timeout must lock again. */
    frame_init(&frame, ESCBUS_TYPE_MAINT_LOCK, LOCAL_NODE, 0x74u,
               payload, build_lock(payload, LOCAL_NODE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    frame_init(&frame, ESCBUS_TYPE_MAINT_ENTER, LOCAL_NODE, 0x75u,
               payload, build_enter(payload, LOCAL_NODE, local_uid,
                                    SECOND_NONCE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    escupdate_maint_adapter_timeout();
    CHECK_U8(escupdate_maint_adapter_force_zero(), 1u);
    frame_init(&frame, ESCBUS_TYPE_MAINT_EXIT, LOCAL_NODE, 0x76u, payload, 0u);
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_STATE);

    /* A reboot never restores normal control. */
    frame_init(&frame, ESCBUS_TYPE_MAINT_LOCK, LOCAL_NODE, 0x77u,
               payload, build_lock(payload, LOCAL_NODE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    frame_init(&frame, ESCBUS_TYPE_MAINT_ENTER, LOCAL_NODE, 0x78u,
               payload, build_enter(payload, LOCAL_NODE, local_uid,
                                    SESSION_NONCE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    frame_init(&frame, ESCBUS_TYPE_MAINT_EXIT, LOCAL_NODE, 0x79u, payload, 0u);
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(escupdate_maint_adapter_normal_allowed(), 1u);

    escupdate_maint_adapter_reset();
    CHECK_U8(escupdate_maint_adapter_normal_allowed(), 0u);
    CHECK_U8(escupdate_maint_adapter_force_zero(), 1u);
    frame_init(&frame, ESCBUS_TYPE_MAINT_EXIT, LOCAL_NODE, 0x7Au, payload, 0u);
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_STATE);

    frame_init(&frame, ESCBUS_TYPE_MAINT_ENTER, LOCAL_NODE, 0x7Bu,
               payload, build_enter(payload, LOCAL_NODE, local_uid,
                                    SESSION_NONCE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_STATE);
}

static void test_ack_encoder_roundtrip(void)
{
    escbus_frame_t frame;
    escbus_maint_ack_t ack;
    escbus_maint_ack_t decoded;
    uint8_t raw[ESCBUS_MAINT_ACK_LEN];
    uint8_t payload[ESCBUS_MAINT_DATA_MAX_LEN];
    uint16_t token;
    uint32_t crc;

    init_fixture(1);
    crc = escupdate_crc32(test_image, IMAGE_LENGTH);

    frame_init(&frame, ESCBUS_TYPE_MAINT_HELLO, LOCAL_NODE, 0x81u,
               payload, build_hello(payload, LOCAL_NODE, local_uid));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    CHECK_U8(escbus_maint_encode_ack(&ack, raw, (uint8_t)sizeof(raw)), 1u);
    CHECK_U8(escbus_maint_decode_ack(raw, (uint8_t)sizeof(raw), &decoded), 1u);
    CHECK_U8(decoded.request, ESCBUS_TYPE_MAINT_HELLO);
    CHECK_U8(decoded.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(decoded.request_seq, 0x81u);
    CHECK_U8(decoded.uid[0], local_uid[0]);
    CHECK_U8(decoded.uid[6], local_uid[6]);

    frame_init(&frame, ESCBUS_TYPE_MAINT_LOCK, LOCAL_NODE, 0x82u,
               payload, build_lock(payload, LOCAL_NODE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    frame_init(&frame, ESCBUS_TYPE_MAINT_ENTER, LOCAL_NODE, 0x83u,
               payload, build_enter(payload, LOCAL_NODE, local_uid,
                                    SESSION_NONCE));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    token = ack.token;
    CHECK(token != 0u);
    CHECK_U8(escbus_maint_encode_ack(&ack, raw, (uint8_t)sizeof(raw)), 1u);
    CHECK_U8(escbus_maint_decode_ack(raw, (uint8_t)sizeof(raw), &decoded), 1u);
    CHECK_U16(decoded.token, token);
    CHECK_U8(decoded.uid[0], local_uid[0]);

    frame_init(&frame, ESCBUS_TYPE_MAINT_ERASE, LOCAL_NODE, 0x84u,
               payload, build_erase(payload, token, IMAGE_LENGTH, crc));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    CHECK_U8(escbus_maint_encode_ack(&ack, raw, (uint8_t)sizeof(raw)), 1u);
    CHECK_U8(escbus_maint_decode_ack(raw, (uint8_t)sizeof(raw), &decoded), 1u);
    CHECK_U16(decoded.token, token);
    CHECK_U8(decoded.series, 0u);
    CHECK(uid_is_zero(decoded.uid));
}


static void test_zero_uid_identity_fails_closed(void)
{
    static const uint8_t zero_uid[7] = { 0u, 0u, 0u, 0u, 0u, 0u, 0u };
    escbus_frame_t frame;
    escbus_maint_ack_t ack;
    uint8_t payload[ESCBUS_MAINT_DATA_MAX_LEN];

    escupdate_maint_adapter_init(LOCAL_NODE, zero_uid, 0);

    frame_init(&frame, ESCBUS_TYPE_MAINT_HELLO, LOCAL_NODE, 0x91u,
               payload, build_hello(payload, LOCAL_NODE, local_uid));
    CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
             ESCUPDATE_MAINT_ADAPTER_ACK);
    CHECK_U8(ack.status, ESCBUS_MAINT_ERR_UID);
    expect_uid_zero(&ack);
}

/* The adapter only reports the binary durable/failed result.  The step code
 * itself is added by the loader runtime, which has the flash byte; these two
 * model faults prove the fixture reaches both failure modes. */
static void test_erase_failure_step_code(void)
{
    static const uint8_t modes[2] = { 1u, 2u };
    escbus_frame_t frame;
    escbus_maint_ack_t ack;
    uint8_t payload[ESCBUS_MAINT_DATA_MAX_LEN];
    uint32_t crc;
    uint16_t token;
    uint8_t seq;
    uint8_t index;

    crc = escupdate_crc32(test_image, IMAGE_LENGTH);
    for (index = 0u; index < 2u; index++) {
        init_fixture(1);
        seq = 0x70u;

        frame_init(&frame, ESCBUS_TYPE_MAINT_LOCK, LOCAL_NODE, seq,
                   payload, build_lock(payload, LOCAL_NODE));
        CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
                 ESCUPDATE_MAINT_ADAPTER_ACK);
        CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);

        seq++;
        frame_init(&frame, ESCBUS_TYPE_MAINT_ENTER, LOCAL_NODE, seq,
                   payload, build_enter(payload, LOCAL_NODE, local_uid,
                                        SESSION_NONCE));
        CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
                 ESCUPDATE_MAINT_ADAPTER_ACK);
        CHECK_U8(ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
        token = ack.token;
        CHECK(token != 0u);

        fixture.erase_fault_mode = modes[index];
        seq++;
        frame_init(&frame, ESCBUS_TYPE_MAINT_ERASE, LOCAL_NODE, seq,
                   payload, build_erase(payload, token, IMAGE_LENGTH, crc));
        CHECK_U8(escupdate_maint_adapter_handle(&frame, &ack),
                 ESCUPDATE_MAINT_ADAPTER_ACK);
        expect_ack_shape(&ack, ESCBUS_TYPE_MAINT_ERASE, seq);
        CHECK_U8(ack.status, ESCBUS_MAINT_ERR_IO);
        CHECK_U8(ack.series, 0u);
        CHECK_U16(fixture.erase_calls, 1u);
    }
}

int main(void)
{
    uint16_t index;

    for (index = 0u; index < IMAGE_LENGTH; index++) {
        test_image[index] = (uint8_t)(((uint16_t)index * 11u + 7u) & 0xFFu);
    }

    test_non_maint_and_addressing_are_ignored();
    test_payload_node_mismatch_is_refused();
    test_default_stubs_fail_closed();
    test_missing_iap_callbacks_refuse_update();
    test_erase_exact_length_and_declaration();
    test_full_session_and_ack_context();
    test_exit_requires_fresh_handshake();
    test_reset_link_loss_and_timeout_stay_locked();
    test_ack_encoder_roundtrip();
    test_zero_uid_identity_fails_closed();
    test_erase_failure_step_code();

    printf("%d checks, %d failure(s)\n", checks, failures);
    printf("host-only adapter: no BootApp runtime, IAP, reset or jump integration\n");
    return failures == 0 ? 0 : 1;
}
