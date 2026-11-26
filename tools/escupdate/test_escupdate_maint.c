/*
 * Host tests for the pure maintenance-mode gate.
 *
 * These tests compile firmware/Src/escupdate_maint.c and the real Task 2
 * firmware/Src/escupdate_protocol.c, and use tools/escupdate/iap_model.c as the
 * durable-operation fixture.  No UART, flash register, reset or motor path is
 * touched.
 *
 * The compact CTRL limitation is not exercised here because compact frames
 * carry no TYPE or node and therefore never reach this typed layer.  See
 * escupdate_maint.h and docs/ESC_BUS_PROTOCOL.md section 6.4.7.
 */

#include <stdio.h>

#include "escupdate_maint.h"
#include "iap_model.h"

#define LOCAL_NODE          3u
#define SESSION_NONCE       0x1234u
#define SECOND_NONCE        0x2345u
#define SESSION_TOKEN       0x5A5Au
#define IMAGE_LENGTH        ((uint16_t)ESCUPDATE_IMAGE_MIN_BYTES)
#define FIRST_CHUNK         22u
#define SECOND_CHUNK        22u
#define THIRD_CHUNK         22u

#define ORDER_SAFE          1
#define ORDER_ERASE         2
#define ORDER_WRITE         3
#define ORDER_VERIFY        4
#define ORDER_COMMIT        5
#define ORDER_RUN           6

static const uint8_t local_uid[7] = {
    0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u, 0x77u
};

static const uint8_t other_uid[7] = {
    0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u, 0x78u
};

static uint8_t test_image[IMAGE_LENGTH];

typedef struct maint_fixture {
    escupdate_maint_t gate;
    iap_model_t model;
    escupdate_manifest_t pending;
    uint16_t generation;
    uint32_t image_crc32;
    uint16_t last_image_length;
    uint32_t last_image_crc32;
    uint32_t last_address;
    uint8_t last_chunk[ESCUPDATE_MAX_CHUNK_BYTES];
    uint16_t last_chunk_len;
    uint32_t verify_override;
    uint8_t verify_override_active;
    uint8_t safe_ok;
    uint8_t erase_ok;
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
    uint8_t order[64];
    uint8_t order_len;
} maint_fixture_t;

static maint_fixture_t fixture;
static uint32_t fixture_image_crc32;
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

static void check_result(escupdate_maint_result_t actual,
                         escupdate_maint_result_t expected,
                         int line)
{
    checks++;
    if (actual != expected) {
        failures++;
        printf("FAIL line %d: result %d, expected %d\n",
               line, (int)actual, (int)expected);
    }
}

static void check_session_state(const escupdate_session_t *session,
                                escupdate_state_t expected,
                                int line)
{
    checks++;
    if (session->state != expected) {
        failures++;
        printf("FAIL line %d: session state %d, expected %d\n",
               line, (int)session->state, (int)expected);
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

static void check_u32(uint32_t actual, uint32_t expected, int line)
{
    checks++;
    if (actual != expected) {
        failures++;
        printf("FAIL line %d: 0x%08lX, expected 0x%08lX\n",
               line, (unsigned long)actual, (unsigned long)expected);
    }
}

#define CHECK(condition) check_impl((condition), #condition, __LINE__)
#define CHECK_RESULT(actual, expected) check_result((actual), (expected), __LINE__)
#define CHECK_SESSION(session, expected) \
    check_session_state((session), (expected), __LINE__)
#define CHECK_U8(actual, expected) check_u8((actual), (expected), __LINE__)
#define CHECK_U16(actual, expected) check_u16((actual), (expected), __LINE__)
#define CHECK_U32(actual, expected) check_u32((actual), (expected), __LINE__)

static void fixture_order(uint8_t value)
{
    if (fixture.order_len < (uint8_t)sizeof(fixture.order)) {
        fixture.order[fixture.order_len] = value;
        fixture.order_len++;
    }
}

static escupdate_maint_io_result_t fixture_safe_outputs(void *context)
{
    maint_fixture_t *state;

    state = (maint_fixture_t *)context;
    state->safe_calls++;
    fixture_order(ORDER_SAFE);
    return (escupdate_maint_io_result_t)(state->safe_ok != 0u
        ? ESCUPDATE_MAINT_IO_DURABLE : ESCUPDATE_MAINT_IO_FAILED);
}

/* The gate's erase callback erases one page per call.  This fixture keeps the
 * blocking shape (whole window, *done = 1) so the gate tests below still see a
 * single completed ERASE; the staged page-by-page path is the loader runtime's
 * and is covered in test_bootloader_runtime.c. */
static escupdate_maint_io_result_t fixture_erase_app(void *context,
                                                     uint16_t image_length,
                                                     uint32_t image_crc32,
                                                     uint32_t target_origin,
                                                     uint16_t image_abi,
                                                     uint8_t *done)
{
    maint_fixture_t *state;

    state = (maint_fixture_t *)context;
    state->erase_calls++;
    if (done != 0) {
        *done = 0u;
    }
    state->last_image_length = image_length;
    state->last_image_crc32 = image_crc32;
    fixture_order(ORDER_ERASE);
    if (state->erase_ok == 0u) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    state->pending.magic = ESCUPDATE_MANIFEST_MAGIC;
    state->pending.abi = ESCUPDATE_MANIFEST_ABI;
    state->pending.image_length = image_length;
    state->pending.crc32 = image_crc32;
    state->pending.generation = state->generation;
    state->pending.target_origin = target_origin;
    state->pending.image_abi = image_abi;
    if (iap_manifest_invalidate(&state->model, &state->pending) != IAP_OK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    if (iap_erase_app(&state->model) != IAP_OK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    if (done != 0) {
        *done = 1u;
    }
    return ESCUPDATE_MAINT_IO_DURABLE;
}

static escupdate_maint_io_result_t fixture_write_chunk(void *context,
                                                       uint32_t address,
                                                       const uint8_t *bytes,
                                                       uint16_t length)
{
    maint_fixture_t *state;
    uint16_t index;
    uint32_t crc;

    state = (maint_fixture_t *)context;
    state->write_calls++;
    state->last_address = address;
    state->last_chunk_len = length;
    for (index = 0u; index < length
                    && index < (uint16_t)ESCUPDATE_MAX_CHUNK_BYTES; index++) {
        state->last_chunk[index] = bytes[index];
    }
    fixture_order(ORDER_WRITE);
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
    maint_fixture_t *state;
    uint32_t crc;

    state = (maint_fixture_t *)context;
    state->verify_calls++;
    fixture_order(ORDER_VERIFY);
    if (state->verify_ok == 0u) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    crc = 0ul;
    if (iap_read_crc(&state->model, ESCUPDATE_APP_ORIGIN,
                     image_length, &crc) != IAP_OK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    if (state->verify_override_active != 0u) {
        *actual_crc32 = state->verify_override;
    } else {
        *actual_crc32 = crc;
    }
    return ESCUPDATE_MAINT_IO_DURABLE;
}

static escupdate_maint_io_result_t fixture_commit_manifest(
    void *context, uint16_t image_length, uint32_t image_crc32,
    uint32_t target_origin, uint16_t image_abi)
{
    maint_fixture_t *state;

    state = (maint_fixture_t *)context;
    state->commit_calls++;
    state->last_image_length = image_length;
    state->last_image_crc32 = image_crc32;
    fixture_order(ORDER_COMMIT);
    if (state->commit_ok == 0u) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    state->pending.image_length = image_length;
    state->pending.crc32 = image_crc32;
    state->pending.generation = state->generation;
    state->pending.target_origin = target_origin;
    state->pending.image_abi = image_abi;
    if (iap_manifest_commit(&state->model, &state->pending) != IAP_OK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    state->generation++;
    return ESCUPDATE_MAINT_IO_DURABLE;
}

static escupdate_maint_io_result_t fixture_confirm_run(void *context)
{
    maint_fixture_t *state;
    iap_boot_decision_t decision;
    escupdate_manifest_t manifest;

    state = (maint_fixture_t *)context;
    state->run_calls++;
    fixture_order(ORDER_RUN);
    if (state->run_ok == 0u) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    decision = iap_boot_decision(&state->model, &manifest);
    if (decision != IAP_BOOT_RUN_APP) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    return ESCUPDATE_MAINT_IO_DURABLE;
}

static void fixture_reset(void)
{
    escupdate_maint_ops_t ops;
    uint16_t index;

    iap_model_init(&fixture.model);
    fixture.pending.magic = ESCUPDATE_MANIFEST_MAGIC;
    fixture.pending.abi = ESCUPDATE_MANIFEST_ABI;
    fixture.pending.image_length = IMAGE_LENGTH;
    fixture.pending.crc32 = fixture_image_crc32;
    fixture.pending.generation = 1u;
    fixture.pending.target_origin = ESCUPDATE_APP_ORIGIN;
    fixture.pending.image_abi = ESCUPDATE_IMAGE_ABI;
    fixture.generation = 1u;
    fixture.image_crc32 = fixture_image_crc32;
    fixture.last_image_length = 0u;
    fixture.last_image_crc32 = 0ul;
    fixture.last_address = 0ul;
    fixture.last_chunk_len = 0u;
    fixture.verify_override = 0ul;
    fixture.verify_override_active = 0u;
    fixture.safe_ok = 1u;
    fixture.erase_ok = 1u;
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
    fixture.order_len = 0u;
    for (index = 0u; index < (uint16_t)sizeof(fixture.order); index++) {
        fixture.order[index] = 0u;
    }
    for (index = 0u; index < (uint16_t)ESCUPDATE_MAX_CHUNK_BYTES; index++) {
        fixture.last_chunk[index] = 0u;
    }

    ops.context = &fixture;
    ops.safe_outputs = fixture_safe_outputs;
    ops.erase_app = fixture_erase_app;
    ops.write_chunk = fixture_write_chunk;
    ops.verify_app = fixture_verify_app;
    ops.commit_manifest = fixture_commit_manifest;
    ops.confirm_run = fixture_confirm_run;
    escupdate_maint_init(&fixture.gate, local_uid, LOCAL_NODE, &ops);
}

static void message_init(escupdate_message_t *msg, escupdate_kind_t kind)
{
    uint8_t index;

    msg->kind = kind;
    msg->node = LOCAL_NODE;
    for (index = 0u; index < 7u; index++) {
        msg->uid[index] = 0u;
    }
    msg->nonce = 0u;
    msg->token = 0u;
    msg->sequence = 0u;
    msg->offset = 0ul;
    msg->length = 0u;
    msg->target_origin = ESCUPDATE_APP_ORIGIN;
    msg->image_abi = ESCUPDATE_IMAGE_ABI;
}

static void message_set_uid(escupdate_message_t *msg, const uint8_t uid[7])
{
    uint8_t index;

    for (index = 0u; index < 7u; index++) {
        msg->uid[index] = uid[index];
    }
}

static escupdate_maint_result_t do_lock(uint8_t node)
{
    escupdate_message_t msg;

    message_init(&msg, ESCUPDATE_KIND_LOCK);
    msg.node = node;
    return escupdate_maint_accept(&fixture.gate, &msg, 0, 0u, 0u);
}

static escupdate_maint_result_t do_hello(uint8_t node, const uint8_t uid[7])
{
    return escupdate_maint_hello(&fixture.gate, node, uid);
}

static escupdate_maint_result_t do_enter(uint8_t node, const uint8_t uid[7],
                                         uint16_t nonce, uint16_t token)
{
    escupdate_message_t msg;

    message_init(&msg, ESCUPDATE_KIND_ENTER);
    msg.node = node;
    message_set_uid(&msg, uid);
    msg.nonce = nonce;
    return escupdate_maint_accept(&fixture.gate, &msg, 0, 0u, token);
}

static escupdate_maint_result_t do_abort(uint8_t node)
{
    escupdate_message_t msg;

    message_init(&msg, ESCUPDATE_KIND_ABORT);
    msg.node = node;
    return escupdate_maint_accept(&fixture.gate, &msg, 0, 0u, 0u);
}

static escupdate_maint_result_t do_erase(uint16_t token)
{
    escupdate_message_t msg;

    message_init(&msg, ESCUPDATE_KIND_ERASE_APP);
    msg.token = token;
    msg.length = IMAGE_LENGTH;
    msg.offset = fixture_image_crc32;
    msg.target_origin = ESCUPDATE_APP_ORIGIN;
    msg.image_abi = ESCUPDATE_IMAGE_ABI;
    return escupdate_maint_accept(&fixture.gate, &msg, 0, 0u, 0u);
}

static escupdate_maint_result_t do_erase_declared(uint16_t token,
                                                  uint16_t image_length,
                                                  uint32_t target_origin,
                                                  uint16_t image_abi)
{
    escupdate_message_t msg;

    message_init(&msg, ESCUPDATE_KIND_ERASE_APP);
    msg.token = token;
    msg.length = image_length;
    msg.offset = fixture_image_crc32;
    msg.target_origin = target_origin;
    msg.image_abi = image_abi;
    return escupdate_maint_accept(&fixture.gate, &msg, 0, 0u, 0u);
}

static escupdate_maint_result_t do_data(uint16_t token, uint16_t sequence,
                                        uint16_t relative,
                                        const uint8_t *chunk,
                                        uint8_t chunk_len)
{
    escupdate_message_t msg;

    message_init(&msg, ESCUPDATE_KIND_DATA);
    msg.token = token;
    msg.sequence = sequence;
    msg.offset = ESCUPDATE_APP_ORIGIN + (uint32_t)relative;
    msg.length = (uint16_t)chunk_len;
    return escupdate_maint_accept(&fixture.gate, &msg, chunk, chunk_len, 0u);
}

static escupdate_maint_result_t do_verify(uint16_t token)
{
    escupdate_message_t msg;
    escupdate_maint_result_t result;

    message_init(&msg, ESCUPDATE_KIND_VERIFY);
    msg.token = token;
    result = escupdate_maint_accept(&fixture.gate, &msg, 0, 0u, 0u);
    if (result != ESCUPDATE_MAINT_OK) {
        return result;
    }
    /* The gate answers VERIFY before it reads the image; the caller drives the
     * read and the manifest commit, exactly like the loader's poll loop. */
    if (escupdate_maint_verifying(&fixture.gate) != 0u) {
        return escupdate_maint_verify_step(&fixture.gate);
    }
    return result;
}

static escupdate_maint_result_t do_run(uint16_t token)
{
    escupdate_message_t msg;

    message_init(&msg, ESCUPDATE_KIND_RUN);
    msg.token = token;
    return escupdate_maint_accept(&fixture.gate, &msg, 0, 0u, 0u);
}

static escupdate_maint_result_t fixture_handshake(uint16_t nonce,
                                                  uint16_t token)
{
    escupdate_maint_result_t result;

    result = do_lock(LOCAL_NODE);
    if (result != ESCUPDATE_MAINT_OK) {
        return result;
    }
    return do_enter(LOCAL_NODE, local_uid, nonce, token);
}

static escupdate_maint_result_t fixture_send_image(uint16_t token)
{
    escupdate_maint_result_t result;
    uint16_t chunk;
    uint32_t remaining;
    uint16_t relative;
    uint16_t attempts;

    attempts = 0u;
    result = ESCUPDATE_MAINT_OK;
    while (fixture.gate.session.received < IMAGE_LENGTH && attempts < 4096u) {
        remaining = (uint32_t)IMAGE_LENGTH
                    - (uint32_t)fixture.gate.session.received;
        if (remaining > (uint32_t)ESCUPDATE_MAX_CHUNK_BYTES) {
            chunk = (uint16_t)ESCUPDATE_MAX_CHUNK_BYTES;
        } else {
            chunk = (uint16_t)remaining;
        }
        relative = fixture.gate.session.received;
        result = do_data(token, fixture.gate.session.next_sequence,
                         relative, &test_image[relative],
                         (uint8_t)chunk);
        if (result != ESCUPDATE_MAINT_OK) {
            return result;
        }
        attempts++;
    }
    return result;
}

static escupdate_maint_result_t fixture_full_update(uint16_t nonce,
                                                    uint16_t token)
{
    escupdate_maint_result_t result;

    result = fixture_handshake(nonce, token);
    if (result != ESCUPDATE_MAINT_OK) {
        return result;
    }
    result = do_erase(token);
    if (result != ESCUPDATE_MAINT_OK) {
        return result;
    }
    result = fixture_send_image(token);
    if (result != ESCUPDATE_MAINT_OK) {
        return result;
    }
    return do_verify(token);
}

static void test_init_and_hello(void)
{
    fixture_reset();

    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_LOCKED);
    CHECK_U8(escupdate_maint_normal_allowed(&fixture.gate), 0u);
    CHECK_U8(escupdate_maint_telemetry_allowed(&fixture.gate), 0u);
    CHECK_U8(escupdate_maint_force_zero(&fixture.gate), 1u);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_UNLOCKED);
    CHECK_U8(fixture.gate.handshake, 0u);

    CHECK_RESULT(do_hello(LOCAL_NODE, local_uid), ESCUPDATE_MAINT_OK);
    CHECK_RESULT(do_hello(LOCAL_NODE + 1u, local_uid), ESCUPDATE_MAINT_ERR_NODE);
    CHECK_RESULT(do_hello(LOCAL_NODE, other_uid), ESCUPDATE_MAINT_ERR_UID);
    {
        uint8_t zero_uid[7];
        uint8_t index;

        for (index = 0u; index < 7u; index++) {
            zero_uid[index] = 0u;
        }
        CHECK_RESULT(do_hello(LOCAL_NODE, zero_uid), ESCUPDATE_MAINT_ERR_UID);
        /* No LOCK preceded this, so Task 2 refuses ENTER on state before it
         * compares the UID; the request is refused either way. */
        CHECK_RESULT(do_enter(LOCAL_NODE, zero_uid, SESSION_NONCE,
                              SESSION_TOKEN), ESCUPDATE_MAINT_ERR_STATE);
    }

    /* Enter needs the Task 2 LOCKED precondition; init is not a lock. */
    CHECK_RESULT(do_enter(LOCAL_NODE, local_uid, SESSION_NONCE,
                          SESSION_TOKEN), ESCUPDATE_MAINT_ERR_STATE);
    CHECK_U8(fixture.gate.handshake, 0u);
    CHECK_U16(fixture.gate.session.token, 0u);

    CHECK_RESULT(escupdate_maint_exit(&fixture.gate, LOCAL_NODE),
                 ESCUPDATE_MAINT_ERR_STATE);

    CHECK_RESULT(escupdate_maint_link_lost(&fixture.gate), ESCUPDATE_MAINT_OK);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_LOCKED);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_LOCKED);
    CHECK_U8(escupdate_maint_normal_allowed(&fixture.gate), 0u);
}

static void test_lock_requires_confirmed_safe_outputs(void)
{
    fixture_reset();
    fixture.safe_ok = 0u;

    CHECK_RESULT(do_lock(LOCAL_NODE), ESCUPDATE_MAINT_ERR_OPERATION);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_LOCKED);
    CHECK_U8(escupdate_maint_normal_allowed(&fixture.gate), 0u);
    CHECK_U16(fixture.safe_calls, 1u);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_LOCKED);

    fixture.safe_ok = 1u;
    CHECK_RESULT(do_lock(LOCAL_NODE), ESCUPDATE_MAINT_OK);
    CHECK_U16(fixture.safe_calls, 2u);

    /* A wrong-node LOCK is rejected without touching the gate. */
    CHECK_RESULT(do_lock(LOCAL_NODE + 1u), ESCUPDATE_MAINT_ERR_NODE);
    CHECK_U16(fixture.safe_calls, 2u);
}

static void test_handshake_and_exit(void)
{
    fixture_reset();

    CHECK_RESULT(do_lock(LOCAL_NODE), ESCUPDATE_MAINT_OK);
    CHECK_U16(fixture.safe_calls, 1u);

    CHECK_RESULT(do_enter(LOCAL_NODE, other_uid, SESSION_NONCE,
                          SESSION_TOKEN), ESCUPDATE_MAINT_ERR_UID);
    {
        uint8_t zero_uid[7];
        uint8_t index;

        for (index = 0u; index < 7u; index++) {
            zero_uid[index] = 0u;
        }
        CHECK_RESULT(do_enter(LOCAL_NODE, zero_uid, SESSION_NONCE,
                              SESSION_TOKEN), ESCUPDATE_MAINT_ERR_UID);
    }
    CHECK_RESULT(do_enter(LOCAL_NODE + 1u, local_uid, SESSION_NONCE,
                          SESSION_TOKEN), ESCUPDATE_MAINT_ERR_NODE);
    CHECK_RESULT(do_enter(LOCAL_NODE, local_uid, 0u,
                          SESSION_TOKEN), ESCUPDATE_MAINT_ERR_NONCE);
    CHECK_RESULT(do_enter(LOCAL_NODE, local_uid, SESSION_NONCE,
                          0u), ESCUPDATE_MAINT_ERR_TOKEN);
    CHECK_U8(fixture.gate.handshake, 0u);
    CHECK_U16(fixture.gate.session.token, 0u);

    CHECK_RESULT(do_enter(LOCAL_NODE, local_uid, SESSION_NONCE,
                          SESSION_TOKEN), ESCUPDATE_MAINT_OK);
    CHECK_U8(fixture.gate.handshake, 1u);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_ACTIVE);
    CHECK_U16(fixture.gate.session.token, SESSION_TOKEN);

    CHECK_RESULT(escupdate_maint_exit(&fixture.gate, LOCAL_NODE + 1u),
                 ESCUPDATE_MAINT_ERR_NODE);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_LOCKED);

    fixture.safe_ok = 0u;
    CHECK_RESULT(escupdate_maint_exit(&fixture.gate, LOCAL_NODE),
                 ESCUPDATE_MAINT_ERR_STATE);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_LOCKED);
    CHECK_U8(fixture.gate.handshake, 1u);

    fixture.safe_ok = 1u;
    CHECK_RESULT(escupdate_maint_exit(&fixture.gate, LOCAL_NODE),
                 ESCUPDATE_MAINT_OK);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_NORMAL);
    CHECK_U8(escupdate_maint_normal_allowed(&fixture.gate), 1u);
    CHECK_U8(escupdate_maint_telemetry_allowed(&fixture.gate), 1u);
    CHECK_U8(escupdate_maint_force_zero(&fixture.gate), 0u);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_LOCKED);
    CHECK_U16(fixture.gate.session.token, 0u);
    CHECK_U8(fixture.gate.handshake, 0u);

    /* NORMAL accepts only LOCK and HELLO; everything else is refused. */
    CHECK_RESULT(do_enter(LOCAL_NODE, local_uid, SECOND_NONCE,
                          SESSION_TOKEN), ESCUPDATE_MAINT_ERR_STATE);
    CHECK_RESULT(do_erase(SESSION_TOKEN), ESCUPDATE_MAINT_ERR_STATE);
    CHECK_RESULT(do_verify(SESSION_TOKEN), ESCUPDATE_MAINT_ERR_STATE);
    CHECK_RESULT(do_run(SESSION_TOKEN), ESCUPDATE_MAINT_ERR_STATE);
    CHECK_RESULT(do_abort(LOCAL_NODE), ESCUPDATE_MAINT_ERR_STATE);
    CHECK_RESULT(escupdate_maint_exit(&fixture.gate, LOCAL_NODE),
                 ESCUPDATE_MAINT_ERR_STATE);
    CHECK_RESULT(do_hello(LOCAL_NODE, local_uid), ESCUPDATE_MAINT_OK);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_NORMAL);

    /* LOCK returns NORMAL to maintenance and re-confirms safe outputs. */
    CHECK_RESULT(do_lock(LOCAL_NODE), ESCUPDATE_MAINT_OK);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_LOCKED);
    CHECK_U8(escupdate_maint_normal_allowed(&fixture.gate), 0u);
    CHECK_U8(escupdate_maint_telemetry_allowed(&fixture.gate), 0u);
    CHECK_U8(escupdate_maint_force_zero(&fixture.gate), 1u);

    /* A wrong-node LOCK must not move NORMAL back to maintenance either way;
     * it simply leaves the gate unchanged. */
    CHECK_RESULT(do_enter(LOCAL_NODE, local_uid, SECOND_NONCE,
                          SESSION_TOKEN), ESCUPDATE_MAINT_OK);
    CHECK_RESULT(escupdate_maint_exit(&fixture.gate, LOCAL_NODE),
                 ESCUPDATE_MAINT_OK);
    CHECK_RESULT(do_lock(LOCAL_NODE + 1u), ESCUPDATE_MAINT_ERR_NODE);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_NORMAL);
}

static void test_abort_and_link_loss_need_fresh_handshake(void)
{
    fixture_reset();
    CHECK_RESULT(fixture_handshake(SESSION_NONCE, SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);

    CHECK_RESULT(do_abort(LOCAL_NODE + 1u), ESCUPDATE_MAINT_ERR_NODE);
    CHECK_U8(fixture.gate.handshake, 1u);

    CHECK_RESULT(do_abort(LOCAL_NODE), ESCUPDATE_MAINT_OK);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_LOCKED);
    CHECK_U8(fixture.gate.handshake, 0u);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_LOCKED);
    CHECK_U8(escupdate_maint_normal_allowed(&fixture.gate), 0u);
    CHECK_RESULT(escupdate_maint_exit(&fixture.gate, LOCAL_NODE),
                 ESCUPDATE_MAINT_ERR_STATE);

    /* The immediately previous nonce stays refused after ABORT. */
    CHECK_RESULT(do_enter(LOCAL_NODE, local_uid, SESSION_NONCE,
                          SESSION_TOKEN), ESCUPDATE_MAINT_ERR_NONCE);
    CHECK_RESULT(do_enter(LOCAL_NODE, local_uid, SECOND_NONCE,
                          SESSION_TOKEN), ESCUPDATE_MAINT_OK);
    CHECK_RESULT(escupdate_maint_exit(&fixture.gate, LOCAL_NODE),
                 ESCUPDATE_MAINT_OK);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_NORMAL);

    fixture_reset();
    CHECK_RESULT(fixture_handshake(SESSION_NONCE, SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    CHECK_RESULT(escupdate_maint_link_lost(&fixture.gate), ESCUPDATE_MAINT_OK);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_LOCKED);
    CHECK_U8(fixture.gate.handshake, 0u);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_LOCKED);
    CHECK_U8(escupdate_maint_normal_allowed(&fixture.gate), 0u);
    CHECK_U8(escupdate_maint_force_zero(&fixture.gate), 1u);
    CHECK_RESULT(escupdate_maint_exit(&fixture.gate, LOCAL_NODE),
                 ESCUPDATE_MAINT_ERR_STATE);

    CHECK_RESULT(do_enter(LOCAL_NODE, local_uid, SECOND_NONCE,
                          SESSION_TOKEN), ESCUPDATE_MAINT_OK);
    CHECK_RESULT(escupdate_maint_exit(&fixture.gate, LOCAL_NODE),
                 ESCUPDATE_MAINT_OK);

    /* Link loss in NORMAL is a no-op for the gate: normal CTRL timeout
     * recovery belongs to the existing ESC Bus application path. */
    CHECK_U16(fixture.safe_calls, 2u);
    CHECK_RESULT(escupdate_maint_link_lost(&fixture.gate), ESCUPDATE_MAINT_OK);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_NORMAL);
    /* NORMAL holds no session material to drop and the gate never calls a
     * callback here, so link loss cannot be read as confirmed safe outputs. */
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_LOCKED);
    CHECK_U16(fixture.gate.session.token, 0u);
    CHECK_U8(fixture.gate.handshake, 0u);
    CHECK_U16(fixture.safe_calls, 2u);
    CHECK_U8(escupdate_maint_normal_allowed(&fixture.gate), 1u);
}

static void test_reset_never_restores_normal(void)
{
    fixture_reset();
    CHECK_RESULT(fixture_handshake(SESSION_NONCE, SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    CHECK_RESULT(escupdate_maint_exit(&fixture.gate, LOCAL_NODE),
                 ESCUPDATE_MAINT_OK);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_NORMAL);

    escupdate_maint_reset(&fixture.gate);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_LOCKED);
    CHECK_U8(escupdate_maint_normal_allowed(&fixture.gate), 0u);
    CHECK_U8(escupdate_maint_telemetry_allowed(&fixture.gate), 0u);
    CHECK_U8(escupdate_maint_force_zero(&fixture.gate), 1u);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_UNLOCKED);
    CHECK_U8(fixture.gate.handshake, 0u);
    CHECK_RESULT(escupdate_maint_exit(&fixture.gate, LOCAL_NODE),
                 ESCUPDATE_MAINT_ERR_STATE);
    CHECK_RESULT(do_enter(LOCAL_NODE, local_uid, SECOND_NONCE,
                          SESSION_TOKEN), ESCUPDATE_MAINT_ERR_STATE);

    CHECK_RESULT(do_lock(LOCAL_NODE), ESCUPDATE_MAINT_OK);
    CHECK_RESULT(do_enter(LOCAL_NODE, local_uid, SECOND_NONCE,
                          SESSION_TOKEN), ESCUPDATE_MAINT_OK);
    CHECK_RESULT(escupdate_maint_exit(&fixture.gate, LOCAL_NODE),
                 ESCUPDATE_MAINT_OK);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_NORMAL);

    /* Reset while a handshake is active also starts LOCKED with no token. */
    fixture_reset();
    CHECK_RESULT(fixture_handshake(SESSION_NONCE, SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    escupdate_maint_reset(&fixture.gate);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_LOCKED);
    CHECK_U8(fixture.gate.handshake, 0u);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_UNLOCKED);
    CHECK_U16(fixture.gate.session.token, 0u);
    CHECK_RESULT(do_enter(LOCAL_NODE, local_uid, SECOND_NONCE,
                          SESSION_TOKEN), ESCUPDATE_MAINT_ERR_STATE);
    CHECK_RESULT(do_lock(LOCAL_NODE), ESCUPDATE_MAINT_OK);
    /* reset() keeps the injected callbacks: a reboot is not an escape. */
    CHECK_U16(fixture.safe_calls, 2u);
    CHECK_RESULT(do_enter(LOCAL_NODE, local_uid, SECOND_NONCE,
                          SESSION_TOKEN), ESCUPDATE_MAINT_OK);
    CHECK_RESULT(escupdate_maint_exit(&fixture.gate, LOCAL_NODE),
                 ESCUPDATE_MAINT_OK);
    CHECK_U16(fixture.safe_calls, 3u);
}

static void test_token_nonce_sequence_admission(void)
{
    fixture_reset();
    CHECK_RESULT(fixture_handshake(SESSION_NONCE, SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);

    CHECK_RESULT(do_erase(SESSION_TOKEN ^ 0xFFFFu), ESCUPDATE_MAINT_ERR_TOKEN);
    CHECK_U16(fixture.erase_calls, 0u);

    CHECK_RESULT(do_erase(SESSION_TOKEN), ESCUPDATE_MAINT_OK);
    CHECK_U16(fixture.erase_calls, 1u);
    CHECK_U16(fixture.last_image_length, (uint16_t)IMAGE_LENGTH);
    CHECK_U32(fixture.last_image_crc32, fixture_image_crc32);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_RECEIVING);

    CHECK_RESULT(do_data(SESSION_TOKEN ^ 0xFFFFu, 0u, 0u, &test_image[0],
                         (uint8_t)FIRST_CHUNK), ESCUPDATE_MAINT_ERR_TOKEN);
    CHECK_U16(fixture.write_calls, 0u);

    CHECK_RESULT(do_data(SESSION_TOKEN, 1u, 0u, &test_image[0],
                         (uint8_t)FIRST_CHUNK), ESCUPDATE_MAINT_ERR_SEQUENCE);
    CHECK_RESULT(do_data(SESSION_TOKEN, 0u, 2u, &test_image[2],
                         (uint8_t)FIRST_CHUNK), ESCUPDATE_MAINT_ERR_OFFSET);
    CHECK_RESULT(do_data(SESSION_TOKEN, 0u, 0u, 0,
                         (uint8_t)FIRST_CHUNK), ESCUPDATE_MAINT_ERR_LENGTH);
    CHECK_RESULT(do_data(SESSION_TOKEN, 0u, 0u, &test_image[0],
                         0u), ESCUPDATE_MAINT_ERR_LENGTH);
    CHECK_RESULT(do_data(SESSION_TOKEN, 0u, 0u, &test_image[0],
                         (uint8_t)(FIRST_CHUNK + 1u)),
                 ESCUPDATE_MAINT_ERR_LENGTH);
    CHECK_U16(fixture.write_calls, 0u);

    CHECK_RESULT(do_data(SESSION_TOKEN, 0u, 0u, &test_image[0],
                         (uint8_t)FIRST_CHUNK), ESCUPDATE_MAINT_OK);
    CHECK_U16(fixture.write_calls, 1u);
    CHECK_U32(fixture.last_address, ESCUPDATE_APP_ORIGIN);
    CHECK_U16(fixture.gate.session.next_sequence, 1u);
    CHECK_U16(fixture.gate.session.received, (uint16_t)FIRST_CHUNK);

    CHECK_RESULT(do_data(SESSION_TOKEN, 0u, 0u, &test_image[0],
                         (uint8_t)FIRST_CHUNK), ESCUPDATE_MAINT_ERR_SEQUENCE);
    CHECK_RESULT(do_data(SESSION_TOKEN, 2u, (uint16_t)(FIRST_CHUNK * 2u),
                         &test_image[FIRST_CHUNK * 2u],
                         (uint8_t)THIRD_CHUNK), ESCUPDATE_MAINT_ERR_SEQUENCE);
    CHECK_U16(fixture.write_calls, 1u);

    CHECK_RESULT(do_data(SESSION_TOKEN, 1u, (uint16_t)FIRST_CHUNK,
                         &test_image[FIRST_CHUNK],
                         (uint8_t)SECOND_CHUNK), ESCUPDATE_MAINT_OK);
    CHECK_RESULT(do_data(SESSION_TOKEN, 2u,
                         (uint16_t)(FIRST_CHUNK + SECOND_CHUNK),
                         &test_image[FIRST_CHUNK + SECOND_CHUNK],
                         (uint8_t)THIRD_CHUNK), ESCUPDATE_MAINT_OK);
    CHECK_RESULT(fixture_send_image(SESSION_TOKEN), ESCUPDATE_MAINT_OK);
    CHECK_U16(fixture.gate.session.received, IMAGE_LENGTH);

    CHECK_RESULT(do_verify(SESSION_TOKEN ^ 0xFFFFu), ESCUPDATE_MAINT_ERR_TOKEN);
    CHECK_U16(fixture.verify_calls, 0u);
    CHECK_RESULT(do_verify(SESSION_TOKEN), ESCUPDATE_MAINT_OK);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_COMMITTED);
    CHECK_U16(fixture.verify_calls, 1u);
    CHECK_U16(fixture.commit_calls, 1u);

    CHECK_RESULT(do_run(SESSION_TOKEN ^ 0xFFFFu), ESCUPDATE_MAINT_ERR_TOKEN);
    CHECK_U16(fixture.run_calls, 0u);
    CHECK_RESULT(do_run(SESSION_TOKEN), ESCUPDATE_MAINT_OK);
    CHECK_U16(fixture.run_calls, 1u);
}

/* A refused ERASE declaration must not move ACTIVE -> ERASING, must not
 * clear the fresh handshake and must not reach any durable callback.  A later
 * corrected ERASE in the same session must still be accepted. */
static void test_erase_declaration_refused_before_state_change(void)
{
    uint16_t erase_before;
    uint16_t write_before;
    uint16_t verify_before;
    uint16_t commit_before;
    uint16_t run_before;
    uint16_t safe_before;

    fixture_reset();
    CHECK_RESULT(fixture_handshake(SESSION_NONCE, SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_ACTIVE);
    CHECK_U8(fixture.gate.handshake, 1u);

    erase_before = fixture.erase_calls;
    write_before = fixture.write_calls;
    verify_before = fixture.verify_calls;
    commit_before = fixture.commit_calls;
    run_before = fixture.run_calls;
    safe_before = fixture.safe_calls;

    CHECK_RESULT(do_erase_declared(SESSION_TOKEN, IMAGE_LENGTH,
                                   ESCUPDATE_APP_ORIGIN + 1ul,
                                   ESCUPDATE_IMAGE_ABI),
                 ESCUPDATE_MAINT_ERR_DECLARATION);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_ACTIVE);
    CHECK_U8(fixture.gate.handshake, 1u);

    CHECK_RESULT(do_erase_declared(SESSION_TOKEN, IMAGE_LENGTH,
                                   ESCUPDATE_APP_ORIGIN,
                                   (uint16_t)(ESCUPDATE_IMAGE_ABI + 1u)),
                 ESCUPDATE_MAINT_ERR_DECLARATION);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_ACTIVE);
    CHECK_U8(fixture.gate.handshake, 1u);

    CHECK_RESULT(do_erase_declared(SESSION_TOKEN,
                                   (uint16_t)(ESCUPDATE_IMAGE_MIN_BYTES - 1u),
                                   ESCUPDATE_APP_ORIGIN,
                                   ESCUPDATE_IMAGE_ABI),
                 ESCUPDATE_MAINT_ERR_LENGTH);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_ACTIVE);
    CHECK_U8(fixture.gate.handshake, 1u);

    CHECK_RESULT(do_erase_declared(SESSION_TOKEN,
                                   (uint16_t)(ESCUPDATE_MAX_IMAGE_BYTES + 1u),
                                   ESCUPDATE_APP_ORIGIN,
                                   ESCUPDATE_IMAGE_ABI),
                 ESCUPDATE_MAINT_ERR_LENGTH);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_ACTIVE);
    CHECK_U8(fixture.gate.handshake, 1u);

    /* No durable callback ran while the declaration was refused. */
    CHECK_U16(fixture.erase_calls, erase_before);
    CHECK_U16(fixture.write_calls, write_before);
    CHECK_U16(fixture.verify_calls, verify_before);
    CHECK_U16(fixture.commit_calls, commit_before);
    CHECK_U16(fixture.run_calls, run_before);
    CHECK_U16(fixture.safe_calls, safe_before);

    /* Same session, corrected declaration: the first durable boundary now
     * runs exactly once and the session advances. */
    CHECK_RESULT(do_erase(SESSION_TOKEN), ESCUPDATE_MAINT_OK);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_RECEIVING);
    CHECK_U16(fixture.erase_calls, (uint16_t)(erase_before + 1u));
    CHECK_U32(fixture.gate.session.target_origin, ESCUPDATE_APP_ORIGIN);
    CHECK_U16(fixture.gate.session.image_abi, ESCUPDATE_IMAGE_ABI);
}

static void test_verify_is_withheld_until_committed(void)
{
    escupdate_manifest_t manifest;

    fixture_reset();
    CHECK_RESULT(fixture_full_update(SESSION_NONCE, SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_COMMITTED);
    CHECK(iap_manifest_valid(&fixture.model, &manifest) == IAP_OK);
    CHECK_U16(fixture.gate.session.image_length, (uint16_t)IMAGE_LENGTH);
    CHECK_U32(manifest.crc32, fixture_image_crc32);

    /* VERIFY returned OK only after both durable callbacks ran, in order. */
    CHECK(fixture.order_len >= 6u);
    CHECK_U8(fixture.order[fixture.order_len - 2u], ORDER_VERIFY);
    CHECK_U8(fixture.order[fixture.order_len - 1u], ORDER_COMMIT);

    CHECK_RESULT(do_run(SESSION_TOKEN), ESCUPDATE_MAINT_OK);
    CHECK_U16(fixture.run_calls, 1u);
    CHECK_U8(fixture.order[fixture.order_len - 1u], ORDER_RUN);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_COMMITTED);

    /* EXIT is not an ABORT shortcut while an update session exists. */
    CHECK_RESULT(escupdate_maint_exit(&fixture.gate, LOCAL_NODE),
                 ESCUPDATE_MAINT_ERR_STATE);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_LOCKED);
}

static void test_run_before_verify_is_refused(void)
{
    fixture_reset();
    CHECK_RESULT(fixture_handshake(SESSION_NONCE, SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    CHECK_RESULT(do_erase(SESSION_TOKEN), ESCUPDATE_MAINT_OK);
    CHECK_RESULT(fixture_send_image(SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);

    CHECK_RESULT(do_run(SESSION_TOKEN), ESCUPDATE_MAINT_ERR_STATE);
    CHECK_U16(fixture.run_calls, 0u);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_RECEIVING);

    CHECK_RESULT(do_verify(SESSION_TOKEN), ESCUPDATE_MAINT_OK);
    CHECK_RESULT(do_run(SESSION_TOKEN), ESCUPDATE_MAINT_OK);
}

static void test_erase_failure_keeps_lock(void)
{
    fixture_reset();
    CHECK_RESULT(fixture_handshake(SESSION_NONCE, SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    iap_model_cut_erases_after(&fixture.model, 0ul);

    CHECK_RESULT(do_erase(SESSION_TOKEN), ESCUPDATE_MAINT_ERR_OPERATION);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_LOCKED);
    CHECK_U8(fixture.gate.handshake, 0u);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_LOCKED);
    CHECK_U8(escupdate_maint_normal_allowed(&fixture.gate), 0u);
    CHECK_U8(escupdate_maint_force_zero(&fixture.gate), 1u);
    CHECK_U16(fixture.erase_calls, 1u);
    CHECK_RESULT(do_data(SESSION_TOKEN, 0u, 0u, &test_image[0],
                         (uint8_t)FIRST_CHUNK), ESCUPDATE_MAINT_ERR_STATE);
    CHECK_U16(fixture.write_calls, 0u);
}

static void test_write_failure_keeps_lock(void)
{
    fixture_reset();
    CHECK_RESULT(fixture_handshake(SESSION_NONCE, SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    CHECK_RESULT(do_erase(SESSION_TOKEN), ESCUPDATE_MAINT_OK);
    iap_model_cut_writes_after(&fixture.model, 0ul);

    CHECK_RESULT(do_data(SESSION_TOKEN, 0u, 0u, &test_image[0],
                         (uint8_t)FIRST_CHUNK), ESCUPDATE_MAINT_ERR_OPERATION);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_LOCKED);
    CHECK_U8(fixture.gate.handshake, 0u);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_LOCKED);
    CHECK_U16(fixture.write_calls, 1u);
    CHECK_U16(fixture.gate.session.received, 0u);
    CHECK_RESULT(do_data(SESSION_TOKEN, 0u, 0u, &test_image[0],
                         (uint8_t)FIRST_CHUNK), ESCUPDATE_MAINT_ERR_STATE);
}

static void test_verify_read_failure_keeps_lock(void)
{
    fixture_reset();
    CHECK_RESULT(fixture_full_update(SESSION_NONCE, SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_LOCKED);

    /* The successful update above is a committed record; start over and inject
     * a read failure only at VERIFY time. */
    fixture_reset();
    CHECK_RESULT(fixture_handshake(SESSION_NONCE, SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    CHECK_RESULT(do_erase(SESSION_TOKEN), ESCUPDATE_MAINT_OK);
    CHECK_RESULT(fixture_send_image(SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    iap_model_fail_reads_after(&fixture.model, 0ul);

    CHECK_RESULT(do_verify(SESSION_TOKEN), ESCUPDATE_MAINT_ERR_OPERATION);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_LOCKED);
    CHECK_U8(fixture.gate.handshake, 0u);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_LOCKED);
    CHECK_U16(fixture.verify_calls, 1u);
    CHECK_U16(fixture.commit_calls, 0u);
    CHECK_RESULT(do_run(SESSION_TOKEN), ESCUPDATE_MAINT_ERR_STATE);
}

static void test_verify_crc_mismatch_keeps_lock(void)
{
    fixture_reset();
    CHECK_RESULT(fixture_handshake(SESSION_NONCE, SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    CHECK_RESULT(do_erase(SESSION_TOKEN), ESCUPDATE_MAINT_OK);
    CHECK_RESULT(fixture_send_image(SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    fixture.verify_override_active = 1u;
    fixture.verify_override = fixture_image_crc32 ^ 1ul;

    CHECK_RESULT(do_verify(SESSION_TOKEN), ESCUPDATE_MAINT_ERR_CRC);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_LOCKED);
    CHECK_U8(fixture.gate.handshake, 0u);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_LOCKED);
    CHECK_U16(fixture.verify_calls, 1u);
    CHECK_U16(fixture.commit_calls, 0u);
    CHECK_RESULT(do_run(SESSION_TOKEN), ESCUPDATE_MAINT_ERR_STATE);
}

static void test_commit_failure_keeps_lock(void)
{
    fixture_reset();
    CHECK_RESULT(fixture_handshake(SESSION_NONCE, SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    CHECK_RESULT(do_erase(SESSION_TOKEN), ESCUPDATE_MAINT_OK);
    CHECK_RESULT(fixture_send_image(SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    iap_model_cut_writes_after(&fixture.model, 0ul);

    CHECK_RESULT(do_verify(SESSION_TOKEN), ESCUPDATE_MAINT_ERR_MANIFEST);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_LOCKED);
    CHECK_U8(fixture.gate.handshake, 0u);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_LOCKED);
    CHECK_U16(fixture.commit_calls, 1u);
    CHECK_RESULT(do_run(SESSION_TOKEN), ESCUPDATE_MAINT_ERR_STATE);
}

static void test_run_failure_keeps_lock(void)
{
    fixture_reset();
    CHECK_RESULT(fixture_full_update(SESSION_NONCE, SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    fixture.run_ok = 0u;

    CHECK_RESULT(do_run(SESSION_TOKEN), ESCUPDATE_MAINT_ERR_MANIFEST);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_LOCKED);
    CHECK_U8(fixture.gate.handshake, 0u);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_LOCKED);
    CHECK_U16(fixture.run_calls, 1u);
    CHECK_RESULT(do_run(SESSION_TOKEN), ESCUPDATE_MAINT_ERR_STATE);
}

static void test_missing_callbacks_fail_closed(void)
{
    fixture_reset();
    fixture.gate.ops.safe_outputs = 0;
    CHECK_RESULT(do_lock(LOCAL_NODE), ESCUPDATE_MAINT_ERR_OPERATION);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_LOCKED);

    fixture_reset();
    CHECK_RESULT(fixture_handshake(SESSION_NONCE, SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    fixture.gate.ops.erase_app = 0;
    CHECK_RESULT(do_erase(SESSION_TOKEN), ESCUPDATE_MAINT_ERR_OPERATION);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_LOCKED);

    fixture_reset();
    CHECK_RESULT(fixture_handshake(SESSION_NONCE, SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    CHECK_RESULT(do_erase(SESSION_TOKEN), ESCUPDATE_MAINT_OK);
    fixture.gate.ops.write_chunk = 0;
    CHECK_RESULT(do_data(SESSION_TOKEN, 0u, 0u, &test_image[0],
                         (uint8_t)FIRST_CHUNK), ESCUPDATE_MAINT_ERR_OPERATION);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_LOCKED);

    fixture_reset();
    CHECK_RESULT(fixture_handshake(SESSION_NONCE, SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    CHECK_RESULT(do_erase(SESSION_TOKEN), ESCUPDATE_MAINT_OK);
    CHECK_RESULT(fixture_send_image(SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    fixture.gate.ops.verify_app = 0;
    CHECK_RESULT(do_verify(SESSION_TOKEN), ESCUPDATE_MAINT_ERR_OPERATION);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_LOCKED);

    fixture_reset();
    CHECK_RESULT(fixture_handshake(SESSION_NONCE, SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    CHECK_RESULT(do_erase(SESSION_TOKEN), ESCUPDATE_MAINT_OK);
    CHECK_RESULT(fixture_send_image(SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    fixture.gate.ops.commit_manifest = 0;
    CHECK_RESULT(do_verify(SESSION_TOKEN), ESCUPDATE_MAINT_ERR_MANIFEST);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_LOCKED);

    fixture_reset();
    CHECK_RESULT(fixture_full_update(SESSION_NONCE, SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    fixture.gate.ops.confirm_run = 0;
    CHECK_RESULT(do_run(SESSION_TOKEN), ESCUPDATE_MAINT_ERR_MANIFEST);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_LOCKED);

    fixture_reset();
    CHECK_RESULT(fixture_handshake(SESSION_NONCE, SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    fixture.gate.ops.safe_outputs = 0;
    CHECK_RESULT(escupdate_maint_exit(&fixture.gate, LOCAL_NODE),
                 ESCUPDATE_MAINT_ERR_STATE);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_LOCKED);
}

static void test_init_without_ops_fails_closed(void)
{
    escupdate_maint_t gate;
    escupdate_message_t msg;

    escupdate_maint_init(&gate, local_uid, LOCAL_NODE, 0);
    CHECK(gate.ops.safe_outputs == 0);
    CHECK(escupdate_maint_mode(&gate) == ESCUPDATE_MAINT_LOCKED);
    CHECK_U8(escupdate_maint_normal_allowed(&gate), 0u);
    CHECK_U8(escupdate_maint_force_zero(&gate), 1u);

    message_init(&msg, ESCUPDATE_KIND_LOCK);
    CHECK_RESULT(escupdate_maint_accept(&gate, &msg, 0, 0u, 0u),
                 ESCUPDATE_MAINT_ERR_OPERATION);
    CHECK(escupdate_maint_mode(&gate) == ESCUPDATE_MAINT_LOCKED);
    CHECK_SESSION(&gate.session, ESCUPDATE_STATE_LOCKED);

    /* A LOCK that was never acknowledged still lets the handshake start, but
     * NORMAL stays unreachable because EXIT has no confirmation to call. */
    message_init(&msg, ESCUPDATE_KIND_ENTER);
    message_set_uid(&msg, local_uid);
    msg.nonce = SESSION_NONCE;
    CHECK_RESULT(escupdate_maint_accept(&gate, &msg, 0, 0u, SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    CHECK_U8(gate.handshake, 1u);
    CHECK_RESULT(escupdate_maint_exit(&gate, LOCAL_NODE),
                 ESCUPDATE_MAINT_ERR_STATE);
    CHECK(escupdate_maint_mode(&gate) == ESCUPDATE_MAINT_LOCKED);
    CHECK_U8(escupdate_maint_normal_allowed(&gate), 0u);

    /* reset() keeps the absent callbacks, so a reboot is not an escape. */
    escupdate_maint_reset(&gate);
    CHECK(gate.ops.safe_outputs == 0);
    CHECK(escupdate_maint_mode(&gate) == ESCUPDATE_MAINT_LOCKED);
    CHECK_U8(escupdate_maint_force_zero(&gate), 1u);
    message_init(&msg, ESCUPDATE_KIND_LOCK);
    CHECK_RESULT(escupdate_maint_accept(&gate, &msg, 0, 0u, 0u),
                 ESCUPDATE_MAINT_ERR_OPERATION);
    CHECK(escupdate_maint_mode(&gate) == ESCUPDATE_MAINT_LOCKED);
}

static void test_commit_callback_direct_failure(void)
{
    fixture_reset();
    CHECK_RESULT(fixture_handshake(SESSION_NONCE, SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    CHECK_RESULT(do_erase(SESSION_TOKEN), ESCUPDATE_MAINT_OK);
    CHECK_RESULT(fixture_send_image(SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    fixture.commit_ok = 0u;

    CHECK_RESULT(do_verify(SESSION_TOKEN), ESCUPDATE_MAINT_ERR_MANIFEST);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_LOCKED);
    CHECK_U16(fixture.commit_calls, 1u);
    CHECK_RESULT(do_run(SESSION_TOKEN), ESCUPDATE_MAINT_ERR_STATE);
}

static void test_exit_requires_active_session(void)
{
    fixture_reset();
    CHECK_RESULT(fixture_handshake(SESSION_NONCE, SESSION_TOKEN),
                 ESCUPDATE_MAINT_OK);
    CHECK_RESULT(do_erase(SESSION_TOKEN), ESCUPDATE_MAINT_OK);
    CHECK_U16(fixture.erase_calls, 1u);
    CHECK_RESULT(escupdate_maint_exit(&fixture.gate, LOCAL_NODE),
                 ESCUPDATE_MAINT_ERR_STATE);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_LOCKED);
    CHECK_SESSION(&fixture.gate.session, ESCUPDATE_STATE_RECEIVING);

    CHECK_RESULT(do_abort(LOCAL_NODE), ESCUPDATE_MAINT_OK);
    CHECK_RESULT(do_enter(LOCAL_NODE, local_uid, SECOND_NONCE,
                          SESSION_TOKEN), ESCUPDATE_MAINT_OK);
    CHECK_RESULT(escupdate_maint_exit(&fixture.gate, LOCAL_NODE),
                 ESCUPDATE_MAINT_OK);
    CHECK(escupdate_maint_mode(&fixture.gate) == ESCUPDATE_MAINT_NORMAL);
}

static void test_invalid_identity_fails_closed(void)
{
    escupdate_maint_t gate;
    uint8_t zero_uid[7];
    uint8_t index;

    for (index = 0u; index < 7u; index++) {
        zero_uid[index] = 0u;
    }

    escupdate_maint_init(&gate, zero_uid, LOCAL_NODE, 0);
    CHECK_U8(gate.identity_ok, 0u);
    CHECK(escupdate_maint_mode(&gate) == ESCUPDATE_MAINT_LOCKED);
    CHECK_U8(escupdate_maint_normal_allowed(&gate), 0u);
    CHECK_RESULT(escupdate_maint_hello(&gate, LOCAL_NODE, local_uid),
                 ESCUPDATE_MAINT_ERR_UID);
    CHECK_RESULT(escupdate_maint_hello(&gate, LOCAL_NODE, zero_uid),
                 ESCUPDATE_MAINT_ERR_UID);
    {
        escupdate_message_t msg;

        message_init(&msg, ESCUPDATE_KIND_LOCK);
        msg.node = LOCAL_NODE;
        CHECK_RESULT(escupdate_maint_accept(&gate, &msg, 0, 0u, 0u),
                     ESCUPDATE_MAINT_ERR_UID);
    }
    CHECK_RESULT(escupdate_maint_exit(&gate, LOCAL_NODE),
                 ESCUPDATE_MAINT_ERR_UID);

    escupdate_maint_init(&gate, local_uid, 0u, 0);
    CHECK_U8(gate.identity_ok, 0u);
    CHECK_RESULT(escupdate_maint_hello(&gate, LOCAL_NODE, local_uid),
                 ESCUPDATE_MAINT_ERR_UID);

    escupdate_maint_init(&gate, local_uid, 7u, 0);
    CHECK_U8(gate.identity_ok, 0u);
    CHECK_RESULT(escupdate_maint_hello(&gate, 7u, local_uid),
                 ESCUPDATE_MAINT_ERR_UID);
}

static void test_null_and_malformed_inputs(void)
{
    escupdate_message_t msg;

    escupdate_maint_init(0, local_uid, LOCAL_NODE, 0);
    escupdate_maint_reset(0);
    CHECK(escupdate_maint_mode(0) == ESCUPDATE_MAINT_LOCKED);
    CHECK(escupdate_maint_session(0) == 0);
    CHECK_U8(escupdate_maint_normal_allowed(0), 0u);
    CHECK_U8(escupdate_maint_telemetry_allowed(0), 0u);
    CHECK_U8(escupdate_maint_force_zero(0), 1u);
    CHECK_RESULT(escupdate_maint_hello(0, LOCAL_NODE, local_uid),
                 ESCUPDATE_MAINT_ERR_STATE);
    CHECK_RESULT(escupdate_maint_accept(0, &msg, 0, 0u, 0u),
                 ESCUPDATE_MAINT_ERR_STATE);
    CHECK_RESULT(escupdate_maint_exit(0, LOCAL_NODE),
                 ESCUPDATE_MAINT_ERR_STATE);
    CHECK_RESULT(escupdate_maint_link_lost(0), ESCUPDATE_MAINT_ERR_STATE);

    fixture_reset();
    CHECK_RESULT(escupdate_maint_accept(&fixture.gate, 0, 0, 0u, 0u),
                 ESCUPDATE_MAINT_ERR_STATE);
    CHECK_RESULT(escupdate_maint_hello(&fixture.gate, LOCAL_NODE, 0),
                 ESCUPDATE_MAINT_ERR_STATE);

    message_init(&msg, ESCUPDATE_KIND_NONE);
    CHECK_RESULT(escupdate_maint_accept(&fixture.gate, &msg, 0, 0u, 0u),
                 ESCUPDATE_MAINT_ERR_KIND);
    msg.kind = (escupdate_kind_t)99;
    CHECK_RESULT(escupdate_maint_accept(&fixture.gate, &msg, 0, 0u, 0u),
                 ESCUPDATE_MAINT_ERR_KIND);

    /* Non-DATA requests may not carry chunk bytes. */
    CHECK_RESULT(do_lock(LOCAL_NODE), ESCUPDATE_MAINT_OK);
    message_init(&msg, ESCUPDATE_KIND_ENTER);
    message_set_uid(&msg, local_uid);
    msg.nonce = SESSION_NONCE;
    CHECK_RESULT(escupdate_maint_accept(&fixture.gate, &msg, &test_image[0],
                                        1u, SESSION_TOKEN),
                 ESCUPDATE_MAINT_ERR_LENGTH);
    CHECK_U8(fixture.gate.handshake, 0u);

    message_init(&msg, ESCUPDATE_KIND_ABORT);
    CHECK_RESULT(escupdate_maint_accept(&fixture.gate, &msg, &test_image[0],
                                        1u, 0u),
                 ESCUPDATE_MAINT_ERR_LENGTH);
}

int main(void)
{
    uint16_t index;

    for (index = 0u; index < IMAGE_LENGTH; index++) {
        test_image[index] = (uint8_t)(((uint16_t)index * 5u + 1u) & 0xFFu);
    }
    fixture_image_crc32 = escupdate_crc32(test_image, IMAGE_LENGTH);

    test_init_and_hello();
    test_lock_requires_confirmed_safe_outputs();
    test_handshake_and_exit();
    test_abort_and_link_loss_need_fresh_handshake();
    test_reset_never_restores_normal();
    test_token_nonce_sequence_admission();
    test_erase_declaration_refused_before_state_change();
    test_verify_is_withheld_until_committed();
    test_run_before_verify_is_refused();
    test_erase_failure_keeps_lock();
    test_write_failure_keeps_lock();
    test_verify_read_failure_keeps_lock();
    test_verify_crc_mismatch_keeps_lock();
    test_commit_failure_keeps_lock();
    test_run_failure_keeps_lock();
    test_missing_callbacks_fail_closed();
    test_init_without_ops_fails_closed();
    test_commit_callback_direct_failure();
    test_exit_requires_active_session();
    test_invalid_identity_fails_closed();
    test_null_and_malformed_inputs();

    printf("%d checks, %d failures\n", checks, failures);
    if (checks == 0) {
        printf("FAIL: no checks ran\n");
        return 1;
    }
    if (failures != 0) {
        return 1;
    }
    printf("PASS\n");
    return 0;
}
