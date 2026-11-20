/*
 * Host tests for the pure update-session state and manifest bytes.
 *
 * These tests compile firmware/Src/escupdate_protocol.c itself, not a copy.
 * No UART, IAP, flash or motor path is touched.
 */

#include <stdio.h>

#include "escupdate_protocol.h"

#define LOCAL_NODE      3u
#define SESSION_NONCE   0x1234u
#define SESSION_TOKEN   0x5A5Au

static const uint8_t local_uid[7] = {
    0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u, 0x77u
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

static void check_result(escupdate_result_t actual,
                         escupdate_result_t expected,
                         int line)
{
    checks++;
    if (actual != expected) {
        failures++;
        printf("FAIL line %d: result %d, expected %d\n",
               line, (int)actual, (int)expected);
    }
}

static void check_action(escupdate_action_t actual,
                         escupdate_action_t expected,
                         int line)
{
    checks++;
    if (actual != expected) {
        failures++;
        printf("FAIL line %d: action %d, expected %d\n",
               line, (int)actual, (int)expected);
    }
}

static void check_state(const escupdate_session_t *session,
                        escupdate_state_t expected,
                        int line)
{
    checks++;
    if (session->state != expected) {
        failures++;
        printf("FAIL line %d: state %d, expected %d\n",
               line, (int)session->state, (int)expected);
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

static void check_u16(uint16_t actual, uint16_t expected, int line)
{
    checks++;
    if (actual != expected) {
        failures++;
        printf("FAIL line %d: 0x%04X, expected 0x%04X\n",
               line, (unsigned int)actual, (unsigned int)expected);
    }
}

static void check_bytes(const uint8_t *actual,
                        const uint8_t *expected,
                        uint16_t length,
                        int line)
{
    uint16_t index;

    checks++;
    for (index = 0u; index < length; index++) {
        if (actual[index] != expected[index]) {
            failures++;
            printf("FAIL line %d: byte %u is 0x%02X, expected 0x%02X\n",
                   line, (unsigned int)index, (unsigned int)actual[index],
                   (unsigned int)expected[index]);
            return;
        }
    }
}

#define CHECK(condition) check_impl((condition), #condition, __LINE__)
#define CHECK_RESULT(actual, expected) check_result((actual), (expected), __LINE__)
#define CHECK_ACTION(actual, expected) check_action((actual), (expected), __LINE__)
#define CHECK_STATE(session, expected) check_state((session), (expected), __LINE__)
#define CHECK_U32(actual, expected) check_u32((actual), (expected), __LINE__)
#define CHECK_U16(actual, expected) check_u16((actual), (expected), __LINE__)
#define CHECK_BYTES(actual, expected, length) \
    check_bytes((actual), (expected), (length), __LINE__)

static void message_init(escupdate_message_t *msg,
                         escupdate_kind_t kind,
                         uint8_t node)
{
    uint8_t index;

    msg->kind = kind;
    msg->node = node;
    for (index = 0u; index < 7u; index++) {
        msg->uid[index] = 0u;
    }
    msg->nonce = 0u;
    msg->token = 0u;
    msg->sequence = 0u;
    msg->offset = 0ul;
    msg->length = 0u;
}

static void message_set_uid(escupdate_message_t *msg, const uint8_t *uid)
{
    uint8_t index;

    for (index = 0u; index < 7u; index++) {
        msg->uid[index] = uid[index];
    }
}

static void start_locked(escupdate_session_t *session)
{
    escupdate_message_t msg;
    escupdate_action_t action;

    escupdate_session_init(session, local_uid, LOCAL_NODE);
    message_init(&msg, ESCUPDATE_KIND_LOCK, LOCAL_NODE);
    CHECK_RESULT(escupdate_session_accept(session, &msg, 0u, &action),
                 ESCUPDATE_OK);
    CHECK_ACTION(action, ESCUPDATE_ACTION_LOCKED);
    CHECK_STATE(session, ESCUPDATE_STATE_LOCKED);
}

static void start_active(escupdate_session_t *session,
                         uint16_t nonce,
                         uint16_t token)
{
    escupdate_message_t msg;
    escupdate_action_t action;

    start_locked(session);
    message_init(&msg, ESCUPDATE_KIND_ENTER, LOCAL_NODE);
    message_set_uid(&msg, local_uid);
    msg.nonce = nonce;
    CHECK_RESULT(escupdate_session_accept(session, &msg, token, &action),
                 ESCUPDATE_OK);
    CHECK_ACTION(action, ESCUPDATE_ACTION_ENTERED);
    CHECK_STATE(session, ESCUPDATE_STATE_ACTIVE);
    CHECK_U16(session->token, token);
}

static void start_erasing(escupdate_session_t *session,
                          uint16_t image_length,
                          uint32_t image_crc32)
{
    escupdate_message_t msg;
    escupdate_action_t action;

    start_active(session, SESSION_NONCE, SESSION_TOKEN);
    message_init(&msg, ESCUPDATE_KIND_ERASE_APP, LOCAL_NODE);
    msg.token = SESSION_TOKEN;
    msg.length = image_length;
    msg.offset = image_crc32;
    CHECK_RESULT(escupdate_session_accept(session, &msg, 0u, &action),
                 ESCUPDATE_OK);
    CHECK_ACTION(action, ESCUPDATE_ACTION_ERASE_APP);
    CHECK_STATE(session, ESCUPDATE_STATE_ERASING);
}

static void start_receiving(escupdate_session_t *session,
                            uint16_t image_length,
                            uint32_t image_crc32)
{
    start_erasing(session, image_length, image_crc32);
    CHECK_RESULT(escupdate_session_mark_erased(session), ESCUPDATE_OK);
    CHECK_STATE(session, ESCUPDATE_STATE_RECEIVING);
}

static escupdate_result_t send_data(escupdate_session_t *session,
                                    uint16_t sequence,
                                    uint32_t offset,
                                    uint16_t length,
                                    escupdate_action_t *action)
{
    escupdate_message_t msg;

    message_init(&msg, ESCUPDATE_KIND_DATA, LOCAL_NODE);
    msg.token = SESSION_TOKEN;
    msg.sequence = sequence;
    msg.offset = offset;
    msg.length = length;
    return escupdate_session_accept(session, &msg, 0u, action);
}

static void send_and_ack_data(escupdate_session_t *session,
                              uint32_t offset,
                              uint16_t length)
{
    escupdate_action_t action;

    CHECK_RESULT(send_data(session, session->next_sequence, offset, length,
                           &action),
                 ESCUPDATE_OK);
    CHECK_ACTION(action, ESCUPDATE_ACTION_WRITE_CHUNK);
    CHECK_RESULT(escupdate_session_mark_written(session), ESCUPDATE_OK);
}

static void set_le16(uint8_t *raw, uint16_t value)
{
    raw[0] = (uint8_t)(value & 0xFFu);
    raw[1] = (uint8_t)(value >> 8);
}

static void set_le32(uint8_t *raw, uint32_t value)
{
    raw[0] = (uint8_t)(value & 0xFFul);
    raw[1] = (uint8_t)((value >> 8) & 0xFFul);
    raw[2] = (uint8_t)((value >> 16) & 0xFFul);
    raw[3] = (uint8_t)((value >> 24) & 0xFFul);
}

static void make_committed_record(uint8_t *raw,
                                  uint16_t abi,
                                  uint16_t image_length,
                                  uint16_t commit)
{
    set_le32(&raw[0], ESCUPDATE_MANIFEST_MAGIC);
    set_le16(&raw[4], abi);
    set_le16(&raw[6], image_length);
    set_le32(&raw[8], 0x89ABCDEFul);
    set_le16(&raw[12], 0xBEEFu);
    set_le16(&raw[14], commit);
}

static void test_crc32_vector(void)
{
    const uint8_t vector[9] = {
        '1', '2', '3', '4', '5', '6', '7', '8', '9'
    };
    uint32_t split;

    CHECK_U32(escupdate_crc32(vector, 9u), 0xCBF43926ul);
    split = escupdate_crc32_update(ESCUPDATE_CRC32_INIT, vector, 4u);
    split = escupdate_crc32_update(split, &vector[4], 5u);
    split ^= ESCUPDATE_CRC32_XOROUT;
    CHECK_U32(split, 0xCBF43926ul);
    CHECK_U32(escupdate_crc32(vector, 0u), 0ul);
}

static void test_manifest_layout_pending(void)
{
    const uint8_t expected[16] = {
        0x41u, 0x42u, 0x4Du, 0x31u,
        0x01u, 0x00u,
        0x34u, 0x12u,
        0xEFu, 0xCDu, 0xABu, 0x89u,
        0xEFu, 0xBEu,
        0xFFu, 0xFFu
    };
    escupdate_manifest_t manifest;
    escupdate_manifest_t decoded;
    uint8_t raw[20];
    uint16_t index;

    manifest.magic = ESCUPDATE_MANIFEST_MAGIC;
    manifest.abi = ESCUPDATE_MANIFEST_ABI;
    manifest.image_length = 0x1234u;
    manifest.crc32 = 0x89ABCDEFul;
    manifest.generation = 0xBEEFu;
    for (index = 0u; index < 20u; index++) {
        raw[index] = 0xCCu;
    }

    CHECK_RESULT(escupdate_manifest_encode_pending(&manifest, raw, 20u),
                 ESCUPDATE_OK);
    CHECK_BYTES(raw, expected, 16u);
    CHECK(raw[16] == 0xCCu && raw[17] == 0xCCu
          && raw[18] == 0xCCu && raw[19] == 0xCCu);
    CHECK_RESULT(escupdate_manifest_decode(raw, 16u, &decoded),
                 ESCUPDATE_ERR_MANIFEST);
}

static void test_manifest_layout_committed(void)
{
    const uint8_t expected[16] = {
        0x41u, 0x42u, 0x4Du, 0x31u,
        0x01u, 0x00u,
        0x34u, 0x12u,
        0xEFu, 0xCDu, 0xABu, 0x89u,
        0xEFu, 0xBEu,
        0x5Au, 0xA5u
    };
    escupdate_manifest_t manifest;
    escupdate_manifest_t decoded;
    uint8_t raw[16];

    manifest.magic = ESCUPDATE_MANIFEST_MAGIC;
    manifest.abi = ESCUPDATE_MANIFEST_ABI;
    manifest.image_length = 0x1234u;
    manifest.crc32 = 0x89ABCDEFul;
    manifest.generation = 0xBEEFu;

    CHECK_RESULT(escupdate_manifest_encode_committed(&manifest, raw, 16u),
                 ESCUPDATE_OK);
    CHECK_BYTES(raw, expected, 16u);

    decoded.magic = 0ul;
    decoded.abi = 0u;
    decoded.image_length = 0u;
    decoded.crc32 = 0ul;
    decoded.generation = 0u;
    CHECK_RESULT(escupdate_manifest_decode(raw, 16u, &decoded), ESCUPDATE_OK);
    CHECK_U32(decoded.magic, ESCUPDATE_MANIFEST_MAGIC);
    CHECK_U16(decoded.abi, ESCUPDATE_MANIFEST_ABI);
    CHECK_U16(decoded.image_length, 0x1234u);
    CHECK_U32(decoded.crc32, 0x89ABCDEFul);
    CHECK_U16(decoded.generation, 0xBEEFu);

    CHECK_RESULT(escupdate_manifest_encode_pending(&manifest, raw, 16u),
                 ESCUPDATE_OK);
    CHECK(raw[14] == 0xFFu && raw[15] == 0xFFu);
    CHECK_RESULT(escupdate_manifest_decode(raw, 16u, &decoded),
                 ESCUPDATE_ERR_MANIFEST);
}

static void test_manifest_decode_rejects(void)
{
    escupdate_manifest_t decoded;
    uint8_t raw[16];

    make_committed_record(raw, ESCUPDATE_MANIFEST_ABI, 0x1234u,
                          ESCUPDATE_MANIFEST_COMMIT);
    CHECK_RESULT(escupdate_manifest_decode(raw, 0u, &decoded),
                 ESCUPDATE_ERR_MANIFEST);
    CHECK_RESULT(escupdate_manifest_decode(raw, 15u, &decoded),
                 ESCUPDATE_ERR_MANIFEST);
    CHECK_RESULT(escupdate_manifest_decode(raw, 17u, &decoded),
                 ESCUPDATE_ERR_MANIFEST);

    make_committed_record(raw, ESCUPDATE_MANIFEST_ABI, 0x1234u,
                          ESCUPDATE_MANIFEST_COMMIT);
    raw[0] = 0x42u;
    CHECK_RESULT(escupdate_manifest_decode(raw, 16u, &decoded),
                 ESCUPDATE_ERR_MANIFEST);

    make_committed_record(raw, 2u, 0x1234u, ESCUPDATE_MANIFEST_COMMIT);
    CHECK_RESULT(escupdate_manifest_decode(raw, 16u, &decoded),
                 ESCUPDATE_ERR_MANIFEST);

    make_committed_record(raw, ESCUPDATE_MANIFEST_ABI, 0u,
                          ESCUPDATE_MANIFEST_COMMIT);
    CHECK_RESULT(escupdate_manifest_decode(raw, 16u, &decoded),
                 ESCUPDATE_ERR_MANIFEST);

    make_committed_record(raw, ESCUPDATE_MANIFEST_ABI, 0xE601u,
                          ESCUPDATE_MANIFEST_COMMIT);
    CHECK_RESULT(escupdate_manifest_decode(raw, 16u, &decoded),
                 ESCUPDATE_ERR_MANIFEST);

    make_committed_record(raw, ESCUPDATE_MANIFEST_ABI, 0x1234u, 0x0000u);
    CHECK_RESULT(escupdate_manifest_decode(raw, 16u, &decoded),
                 ESCUPDATE_ERR_MANIFEST);

    make_committed_record(raw, ESCUPDATE_MANIFEST_ABI, 0x1234u,
                          ESCUPDATE_MANIFEST_PENDING);
    CHECK_RESULT(escupdate_manifest_decode(raw, 16u, &decoded),
                 ESCUPDATE_ERR_MANIFEST);

    make_committed_record(raw, ESCUPDATE_MANIFEST_ABI, 0xE600u,
                          ESCUPDATE_MANIFEST_COMMIT);
    CHECK_RESULT(escupdate_manifest_decode(raw, 16u, &decoded), ESCUPDATE_OK);
    CHECK_U16(decoded.image_length, ESCUPDATE_MAX_IMAGE_BYTES);
}

static void test_manifest_encode_validation(void)
{
    escupdate_manifest_t manifest;
    uint8_t raw[16];

    manifest.magic = ESCUPDATE_MANIFEST_MAGIC;
    manifest.abi = ESCUPDATE_MANIFEST_ABI;
    manifest.image_length = 1u;
    manifest.crc32 = 0ul;
    manifest.generation = 0u;

    CHECK_RESULT(escupdate_manifest_encode_committed(&manifest, raw, 15u),
                 ESCUPDATE_ERR_CAPACITY);
    CHECK_RESULT(escupdate_manifest_encode_pending(&manifest, raw, 0u),
                 ESCUPDATE_ERR_CAPACITY);

    manifest.magic = 0ul;
    CHECK_RESULT(escupdate_manifest_encode_committed(&manifest, raw, 16u),
                 ESCUPDATE_ERR_MANIFEST);
    manifest.magic = ESCUPDATE_MANIFEST_MAGIC;
    manifest.abi = 2u;
    CHECK_RESULT(escupdate_manifest_encode_pending(&manifest, raw, 16u),
                 ESCUPDATE_ERR_MANIFEST);
    manifest.abi = ESCUPDATE_MANIFEST_ABI;
    manifest.image_length = 0u;
    CHECK_RESULT(escupdate_manifest_encode_committed(&manifest, raw, 16u),
                 ESCUPDATE_ERR_MANIFEST);
    manifest.image_length = 0xE601u;
    CHECK_RESULT(escupdate_manifest_encode_pending(&manifest, raw, 16u),
                 ESCUPDATE_ERR_MANIFEST);
}

static void test_lock_only_local_node(void)
{
    escupdate_session_t session;
    escupdate_message_t msg;
    escupdate_action_t action;

    escupdate_session_init(&session, local_uid, LOCAL_NODE);
    message_init(&msg, ESCUPDATE_KIND_LOCK, LOCAL_NODE + 1u);
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_NODE);
    CHECK_ACTION(action, ESCUPDATE_ACTION_NONE);
    CHECK_STATE(&session, ESCUPDATE_STATE_UNLOCKED);

    message_init(&msg, ESCUPDATE_KIND_LOCK, 0x0Fu);
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_NODE);
    CHECK_STATE(&session, ESCUPDATE_STATE_UNLOCKED);

    message_init(&msg, ESCUPDATE_KIND_LOCK, LOCAL_NODE);
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_OK);
    CHECK_ACTION(action, ESCUPDATE_ACTION_LOCKED);
    CHECK_STATE(&session, ESCUPDATE_STATE_LOCKED);

    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_STATE);
}

static void test_enter_requires_locked_and_identity(void)
{
    escupdate_session_t session;
    escupdate_message_t msg;
    escupdate_action_t action;
    uint8_t bad_uid[7];

    escupdate_session_init(&session, local_uid, LOCAL_NODE);
    message_init(&msg, ESCUPDATE_KIND_ENTER, LOCAL_NODE);
    message_set_uid(&msg, local_uid);
    msg.nonce = SESSION_NONCE;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, SESSION_TOKEN,
                                          &action),
                 ESCUPDATE_ERR_STATE);

    start_locked(&session);
    message_init(&msg, ESCUPDATE_KIND_ENTER, LOCAL_NODE + 1u);
    message_set_uid(&msg, local_uid);
    msg.nonce = SESSION_NONCE;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, SESSION_TOKEN,
                                          &action),
                 ESCUPDATE_ERR_NODE);

    bad_uid[0] = local_uid[0];
    bad_uid[1] = local_uid[1];
    bad_uid[2] = local_uid[2];
    bad_uid[3] = (uint8_t)(local_uid[3] ^ 0x01u);
    bad_uid[4] = local_uid[4];
    bad_uid[5] = local_uid[5];
    bad_uid[6] = local_uid[6];
    message_init(&msg, ESCUPDATE_KIND_ENTER, LOCAL_NODE);
    message_set_uid(&msg, bad_uid);
    msg.nonce = SESSION_NONCE;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, SESSION_TOKEN,
                                          &action),
                 ESCUPDATE_ERR_UID);
    CHECK_STATE(&session, ESCUPDATE_STATE_LOCKED);

    message_init(&msg, ESCUPDATE_KIND_ENTER, LOCAL_NODE);
    message_set_uid(&msg, local_uid);
    msg.nonce = 0u;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, SESSION_TOKEN,
                                          &action),
                 ESCUPDATE_ERR_NONCE);

    msg.nonce = SESSION_NONCE;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_TOKEN);
    CHECK_STATE(&session, ESCUPDATE_STATE_LOCKED);

    CHECK_RESULT(escupdate_session_accept(&session, &msg, SESSION_TOKEN,
                                          &action),
                 ESCUPDATE_OK);
    CHECK_ACTION(action, ESCUPDATE_ACTION_ENTERED);
    CHECK_STATE(&session, ESCUPDATE_STATE_ACTIVE);
    CHECK_U16(session.nonce, SESSION_NONCE);
    CHECK_U16(session.token, SESSION_TOKEN);
    CHECK_U16(session.next_sequence, 0u);
    CHECK_U32(session.next_offset, ESCUPDATE_APP_ORIGIN);
    CHECK_U16(session.received, 0u);

    CHECK_RESULT(escupdate_session_accept(&session, &msg, SESSION_TOKEN,
                                          &action),
                 ESCUPDATE_ERR_STATE);
}

static void test_enter_nonce_freshness(void)
{
    escupdate_session_t session;
    escupdate_message_t msg;
    escupdate_action_t action;

    start_active(&session, SESSION_NONCE, SESSION_TOKEN);
    escupdate_session_abort(&session);
    CHECK_STATE(&session, ESCUPDATE_STATE_LOCKED);

    message_init(&msg, ESCUPDATE_KIND_ENTER, LOCAL_NODE);
    message_set_uid(&msg, local_uid);
    msg.nonce = SESSION_NONCE;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, SESSION_TOKEN,
                                          &action),
                 ESCUPDATE_ERR_NONCE);

    msg.nonce = (uint16_t)(SESSION_NONCE + 1u);
    CHECK_RESULT(escupdate_session_accept(&session, &msg, SESSION_TOKEN,
                                          &action),
                 ESCUPDATE_OK);
    CHECK_STATE(&session, ESCUPDATE_STATE_ACTIVE);

    escupdate_session_abort(&session);
    CHECK_RESULT(escupdate_session_accept(&session, &msg, SESSION_TOKEN,
                                          &action),
                 ESCUPDATE_ERR_NONCE);
}

static void test_erase_authorization(void)
{
    escupdate_session_t session;
    escupdate_message_t msg;
    escupdate_action_t action;
    uint16_t bad_sequence;
    uint32_t bad_offset;

    start_active(&session, SESSION_NONCE, SESSION_TOKEN);

    bad_sequence = 0u;
    CHECK_RESULT(send_data(&session, bad_sequence, ESCUPDATE_APP_ORIGIN, 1u,
                           &action),
                 ESCUPDATE_ERR_STATE);

    message_init(&msg, ESCUPDATE_KIND_ERASE_APP, LOCAL_NODE + 1u);
    msg.token = SESSION_TOKEN;
    msg.length = 22u;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_NODE);

    message_init(&msg, ESCUPDATE_KIND_ERASE_APP, LOCAL_NODE);
    msg.token = (uint16_t)(SESSION_TOKEN ^ 0x01u);
    msg.length = 22u;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_TOKEN);

    msg.token = SESSION_TOKEN;
    msg.length = 0u;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_LENGTH);
    msg.length = 0xE601u;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_LENGTH);
    CHECK_STATE(&session, ESCUPDATE_STATE_ACTIVE);

    bad_offset = 0x11223344ul;
    msg.length = 22u;
    msg.offset = bad_offset;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_OK);
    CHECK_ACTION(action, ESCUPDATE_ACTION_ERASE_APP);
    CHECK_STATE(&session, ESCUPDATE_STATE_ERASING);
    CHECK_U16(session.image_length, 22u);
    CHECK_U32(session.image_crc32, bad_offset);

    bad_sequence = 0u;
    CHECK_RESULT(send_data(&session, bad_sequence, ESCUPDATE_APP_ORIGIN, 22u,
                           &action),
                 ESCUPDATE_ERR_STATE);
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_STATE);
    CHECK_RESULT(escupdate_session_mark_erased(&session), ESCUPDATE_OK);
    CHECK_STATE(&session, ESCUPDATE_STATE_RECEIVING);
    CHECK_RESULT(escupdate_session_mark_erased(&session),
                 ESCUPDATE_ERR_STATE);
}

static void test_data_sequence_and_offset(void)
{
    escupdate_session_t session;
    escupdate_message_t msg;
    escupdate_action_t action;

    start_receiving(&session, 66u, 0x01020304ul);

    message_init(&msg, ESCUPDATE_KIND_DATA, LOCAL_NODE);
    msg.token = (uint16_t)(SESSION_TOKEN ^ 0x01u);
    msg.sequence = 0u;
    msg.offset = ESCUPDATE_APP_ORIGIN;
    msg.length = 22u;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_TOKEN);

    action = ESCUPDATE_ACTION_NONE;
    CHECK_RESULT(send_data(&session, 0u, ESCUPDATE_APP_ORIGIN, 22u, &action),
                 ESCUPDATE_OK);
    CHECK_ACTION(action, ESCUPDATE_ACTION_WRITE_CHUNK);
    CHECK_U16(session.next_sequence, 0u);
    CHECK_U32(session.next_offset, ESCUPDATE_APP_ORIGIN);
    CHECK_U16(session.received, 0u);
    CHECK_U16(session.write_pending, 1u);
    CHECK_U16(session.pending_length, 22u);

    /* The semantic message carries no data bytes: a repeat with identical
     * metadata is refused and must not advance receive progress. */
    action = ESCUPDATE_ACTION_NONE;
    CHECK_RESULT(send_data(&session, 0u, ESCUPDATE_APP_ORIGIN, 22u, &action),
                 ESCUPDATE_ERR_STATE);
    CHECK_ACTION(action, ESCUPDATE_ACTION_NONE);
    CHECK_U16(session.next_sequence, 0u);
    CHECK_U32(session.next_offset, ESCUPDATE_APP_ORIGIN);
    CHECK_U16(session.received, 0u);
    CHECK_U16(session.write_pending, 1u);
    CHECK_U16(session.pending_length, 22u);
    CHECK_RESULT(send_data(&session, 1u, ESCUPDATE_APP_ORIGIN + 22ul, 22u,
                           &action),
                 ESCUPDATE_ERR_STATE);
    CHECK_RESULT(send_data(&session, 0u, ESCUPDATE_APP_ORIGIN, 21u, &action),
                 ESCUPDATE_ERR_STATE);
    CHECK_RESULT(escupdate_session_mark_written(&session), ESCUPDATE_OK);
    CHECK_U16(session.next_sequence, 1u);
    CHECK_U32(session.next_offset, ESCUPDATE_APP_ORIGIN + 22ul);
    CHECK_U16(session.received, 22u);
    CHECK_U16(session.write_pending, 0u);
    CHECK_RESULT(escupdate_session_mark_written(&session),
                 ESCUPDATE_ERR_STATE);

    CHECK_RESULT(send_data(&session, 0u, ESCUPDATE_APP_ORIGIN + 22ul, 22u,
                           &action),
                 ESCUPDATE_ERR_SEQUENCE);
    CHECK_RESULT(send_data(&session, 2u, ESCUPDATE_APP_ORIGIN + 22ul, 22u,
                           &action),
                 ESCUPDATE_ERR_SEQUENCE);
    CHECK_RESULT(send_data(&session, 1u, ESCUPDATE_APP_ORIGIN, 22u, &action),
                 ESCUPDATE_ERR_OFFSET);
    CHECK_RESULT(send_data(&session, 1u, ESCUPDATE_APP_ORIGIN + 23ul, 22u,
                           &action),
                 ESCUPDATE_ERR_OFFSET);
    CHECK_RESULT(send_data(&session, 1u, ESCUPDATE_APP_ORIGIN + 22ul, 22u,
                           &action),
                 ESCUPDATE_OK);
    CHECK_U16(session.write_pending, 1u);
    CHECK_RESULT(escupdate_session_mark_written(&session), ESCUPDATE_OK);
    CHECK_U16(session.next_sequence, 2u);
    CHECK_U16(session.received, 44u);
}

static void test_pending_write_requires_ack(void)
{
    escupdate_session_t session;
    escupdate_message_t msg;
    escupdate_action_t action;

    start_receiving(&session, 44u, 0ul);
    CHECK_RESULT(escupdate_session_mark_written(&session),
                 ESCUPDATE_ERR_STATE);

    CHECK_RESULT(send_data(&session, 0u, ESCUPDATE_APP_ORIGIN, 22u, &action),
                 ESCUPDATE_OK);
    CHECK_U16(session.received, 0u);

    /* Same metadata is not re-authorized while the write is pending. */
    CHECK_RESULT(send_data(&session, 0u, ESCUPDATE_APP_ORIGIN, 22u, &action),
                 ESCUPDATE_ERR_STATE);
    CHECK_U16(session.received, 0u);
    CHECK_U16(session.write_pending, 1u);

    message_init(&msg, ESCUPDATE_KIND_VERIFY, LOCAL_NODE);
    msg.token = SESSION_TOKEN;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_STATE);

    escupdate_session_abort(&session);
    CHECK_STATE(&session, ESCUPDATE_STATE_LOCKED);
    CHECK_U16(session.write_pending, 0u);
    CHECK_U16(session.received, 0u);
    CHECK_RESULT(escupdate_session_mark_written(&session),
                 ESCUPDATE_ERR_STATE);
    CHECK_RESULT(escupdate_session_mark_verified(&session, 0ul),
                 ESCUPDATE_ERR_STATE);
    message_init(&msg, ESCUPDATE_KIND_RUN, LOCAL_NODE);
    msg.token = SESSION_TOKEN;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_STATE);
}

static void test_data_length_and_range(void)
{
    escupdate_session_t session;
    escupdate_action_t action;

    start_receiving(&session, 22u, 0ul);
    CHECK_RESULT(send_data(&session, 0u, ESCUPDATE_APP_ORIGIN, 0u, &action),
                 ESCUPDATE_ERR_LENGTH);
    CHECK_RESULT(send_data(&session, 0u, ESCUPDATE_APP_ORIGIN, 23u, &action),
                 ESCUPDATE_ERR_LENGTH);
    CHECK_RESULT(send_data(&session, 0u, 0xFFFFFFFFul, 1u, &action),
                 ESCUPDATE_ERR_OFFSET);
    CHECK_RESULT(send_data(&session, 0u, ESCUPDATE_APP_ORIGIN, 22u, &action),
                 ESCUPDATE_OK);
    CHECK_U16(session.received, 0u);
    CHECK_RESULT(escupdate_session_mark_written(&session), ESCUPDATE_OK);
    CHECK_U16(session.received, 22u);
    CHECK_RESULT(send_data(&session, 1u, ESCUPDATE_APP_ORIGIN + 22ul, 1u,
                           &action),
                 ESCUPDATE_ERR_RANGE);

    start_receiving(&session, (uint16_t)ESCUPDATE_MAX_IMAGE_BYTES, 0ul);
    while (session.next_offset < ESCUPDATE_APP_LIMIT - 22ul) {
        send_and_ack_data(&session, session.next_offset, 22u);
    }
    CHECK_U32(session.next_offset, ESCUPDATE_APP_LIMIT - 8ul);
    CHECK_RESULT(send_data(&session, session.next_sequence, session.next_offset,
                           9u, &action),
                 ESCUPDATE_ERR_RANGE);
    CHECK_RESULT(send_data(&session, session.next_sequence, session.next_offset,
                           22u, &action),
                 ESCUPDATE_ERR_RANGE);
    CHECK_RESULT(send_data(&session, session.next_sequence, session.next_offset,
                           8u, &action),
                 ESCUPDATE_OK);
    CHECK_RESULT(escupdate_session_mark_written(&session), ESCUPDATE_OK);
    CHECK_U32(session.next_offset, ESCUPDATE_APP_LIMIT);
    CHECK_U16(session.received, (uint16_t)ESCUPDATE_MAX_IMAGE_BYTES);
    CHECK_RESULT(send_data(&session, session.next_sequence, session.next_offset,
                           1u, &action),
                 ESCUPDATE_ERR_RANGE);
}

static void test_verify_before_receive(void)
{
    escupdate_session_t session;
    escupdate_message_t msg;
    escupdate_action_t action;

    start_receiving(&session, 44u, 0ul);
    CHECK_RESULT(send_data(&session, 0u, ESCUPDATE_APP_ORIGIN, 22u, &action),
                 ESCUPDATE_OK);

    message_init(&msg, ESCUPDATE_KIND_VERIFY, LOCAL_NODE);
    msg.token = (uint16_t)(SESSION_TOKEN ^ 0x01u);
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_TOKEN);

    msg.token = SESSION_TOKEN;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_STATE);

    CHECK_RESULT(escupdate_session_mark_written(&session), ESCUPDATE_OK);
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_STATE);

    CHECK_RESULT(send_data(&session, 1u, ESCUPDATE_APP_ORIGIN + 22ul, 22u,
                           &action),
                 ESCUPDATE_OK);
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_STATE);
    CHECK_RESULT(escupdate_session_mark_written(&session), ESCUPDATE_OK);
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_OK);
    CHECK_ACTION(action, ESCUPDATE_ACTION_VERIFY);
    CHECK_STATE(&session, ESCUPDATE_STATE_VERIFYING);
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_STATE);
}

static void test_run_requires_verified_manifest(void)
{
    escupdate_session_t session;
    escupdate_message_t msg;
    escupdate_action_t action;
    const uint8_t image[22] = {
        0x02u, 0x10u, 0x20u, 0x30u, 0x40u, 0x50u, 0x60u, 0x70u,
        0x80u, 0x90u, 0xA0u, 0xB0u, 0xC0u, 0xD0u, 0xE0u, 0xF0u,
        0x01u, 0x02u, 0x03u, 0x04u, 0x05u, 0x06u
    };
    uint32_t image_crc;

    image_crc = escupdate_crc32(image, 22u);
    CHECK_U32(ESCUPDATE_MAX_CHUNK_BYTES, 22u);

    start_receiving(&session, 22u, image_crc);
    message_init(&msg, ESCUPDATE_KIND_RUN, LOCAL_NODE);
    msg.token = SESSION_TOKEN;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_STATE);

    CHECK_RESULT(send_data(&session, 0u, ESCUPDATE_APP_ORIGIN, 22u, &action),
                 ESCUPDATE_OK);
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_STATE);
    CHECK_RESULT(escupdate_session_mark_written(&session), ESCUPDATE_OK);

    message_init(&msg, ESCUPDATE_KIND_VERIFY, LOCAL_NODE);
    msg.token = SESSION_TOKEN;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_OK);
    CHECK_STATE(&session, ESCUPDATE_STATE_VERIFYING);

    message_init(&msg, ESCUPDATE_KIND_RUN, LOCAL_NODE);
    msg.token = SESSION_TOKEN;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_STATE);
    CHECK_RESULT(escupdate_session_mark_verified(&session,
                                                 image_crc ^ 0x01ul),
                 ESCUPDATE_ERR_CRC);
    CHECK_STATE(&session, ESCUPDATE_STATE_LOCKED);
    CHECK_RESULT(escupdate_session_mark_committed(&session),
                 ESCUPDATE_ERR_STATE);
}

static void test_verified_run_and_run_token(void)
{
    escupdate_session_t session;
    escupdate_message_t msg;
    escupdate_action_t action;
    const uint8_t image[4] = {0x02u, 0x10u, 0x20u, 0x30u};
    uint32_t image_crc;

    image_crc = escupdate_crc32(image, 4u);
    start_receiving(&session, 4u, image_crc);
    CHECK_RESULT(send_data(&session, 0u, ESCUPDATE_APP_ORIGIN, 4u, &action),
                 ESCUPDATE_OK);
    CHECK_RESULT(escupdate_session_mark_written(&session), ESCUPDATE_OK);

    message_init(&msg, ESCUPDATE_KIND_VERIFY, LOCAL_NODE);
    msg.token = SESSION_TOKEN;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_OK);
    CHECK_RESULT(escupdate_session_mark_verified(&session, image_crc),
                 ESCUPDATE_OK);
    CHECK_STATE(&session, ESCUPDATE_STATE_VERIFIED);

    /* CRC is good, but the committed manifest is not confirmed yet. */
    message_init(&msg, ESCUPDATE_KIND_RUN, LOCAL_NODE);
    msg.token = SESSION_TOKEN;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_STATE);
    CHECK_RESULT(escupdate_session_mark_committed(&session), ESCUPDATE_OK);
    CHECK_STATE(&session, ESCUPDATE_STATE_COMMITTED);

    message_init(&msg, ESCUPDATE_KIND_RUN, LOCAL_NODE + 1u);
    msg.token = SESSION_TOKEN;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_NODE);

    message_init(&msg, ESCUPDATE_KIND_RUN, LOCAL_NODE);
    msg.token = (uint16_t)(SESSION_TOKEN ^ 0x01u);
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_TOKEN);

    msg.token = SESSION_TOKEN;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_OK);
    CHECK_ACTION(action, ESCUPDATE_ACTION_RUN);
    CHECK_STATE(&session, ESCUPDATE_STATE_COMMITTED);

    CHECK_RESULT(escupdate_session_mark_verified(&session, image_crc),
                 ESCUPDATE_ERR_STATE);
    CHECK_RESULT(escupdate_session_mark_committed(&session),
                 ESCUPDATE_ERR_STATE);
}

static void test_zero_crc_is_valid(void)
{
    escupdate_session_t session;
    escupdate_message_t msg;
    escupdate_action_t action;

    start_receiving(&session, 1u, 0ul);
    CHECK_RESULT(send_data(&session, 0u, ESCUPDATE_APP_ORIGIN, 1u, &action),
                 ESCUPDATE_OK);
    CHECK_RESULT(escupdate_session_mark_written(&session), ESCUPDATE_OK);

    message_init(&msg, ESCUPDATE_KIND_VERIFY, LOCAL_NODE);
    msg.token = SESSION_TOKEN;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_OK);
    CHECK_RESULT(escupdate_session_mark_verified(&session, 0ul),
                 ESCUPDATE_OK);
    CHECK_STATE(&session, ESCUPDATE_STATE_VERIFIED);

    message_init(&msg, ESCUPDATE_KIND_RUN, LOCAL_NODE);
    msg.token = SESSION_TOKEN;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_STATE);
    CHECK_RESULT(escupdate_session_mark_committed(&session), ESCUPDATE_OK);
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_OK);
    CHECK_ACTION(action, ESCUPDATE_ACTION_RUN);
}

static void test_abort_fail_closed(void)
{
    escupdate_session_t session;
    escupdate_message_t msg;
    escupdate_action_t action;
    uint16_t old_nonce;

    escupdate_session_init(&session, local_uid, LOCAL_NODE);
    message_init(&msg, ESCUPDATE_KIND_ABORT, LOCAL_NODE);
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_OK);
    CHECK_ACTION(action, ESCUPDATE_ACTION_ABORTED);
    CHECK_STATE(&session, ESCUPDATE_STATE_LOCKED);

    start_active(&session, SESSION_NONCE, SESSION_TOKEN);
    old_nonce = session.last_nonce;
    message_init(&msg, ESCUPDATE_KIND_ABORT, LOCAL_NODE + 1u);
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_NODE);
    CHECK_STATE(&session, ESCUPDATE_STATE_ACTIVE);

    message_init(&msg, ESCUPDATE_KIND_ABORT, LOCAL_NODE);
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_OK);
    CHECK_ACTION(action, ESCUPDATE_ACTION_ABORTED);
    CHECK_STATE(&session, ESCUPDATE_STATE_LOCKED);
    CHECK_U16(session.token, 0u);
    CHECK_U16(session.nonce, 0u);
    CHECK_U16(session.last_nonce, old_nonce);

    CHECK_RESULT(send_data(&session, 0u, ESCUPDATE_APP_ORIGIN, 1u, &action),
                 ESCUPDATE_ERR_STATE);
    message_init(&msg, ESCUPDATE_KIND_RUN, LOCAL_NODE);
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_STATE);
    message_init(&msg, ESCUPDATE_KIND_VERIFY, LOCAL_NODE);
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_STATE);
}

static void test_unknown_kind(void)
{
    escupdate_session_t session;
    escupdate_message_t msg;
    escupdate_action_t action;

    escupdate_session_init(&session, local_uid, LOCAL_NODE);
    message_init(&msg, ESCUPDATE_KIND_NONE, LOCAL_NODE);
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_KIND);
    msg.kind = (escupdate_kind_t)99;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_KIND);
}

int main(void)
{
    test_crc32_vector();
    test_manifest_layout_pending();
    test_manifest_layout_committed();
    test_manifest_decode_rejects();
    test_manifest_encode_validation();
    test_lock_only_local_node();
    test_enter_requires_locked_and_identity();
    test_enter_nonce_freshness();
    test_erase_authorization();
    test_data_sequence_and_offset();
    test_pending_write_requires_ack();
    test_data_length_and_range();
    test_verify_before_receive();
    test_run_requires_verified_manifest();
    test_verified_run_and_run_token();
    test_zero_crc_is_valid();
    test_abort_fail_closed();
    test_unknown_kind();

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
