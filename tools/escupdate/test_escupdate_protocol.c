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
#define IMAGE_LENGTH    ((uint16_t)ESCUPDATE_IMAGE_MIN_BYTES)

static const uint8_t local_uid[7] = {
    0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u, 0x77u
};

static uint8_t test_image[ESCUPDATE_IMAGE_MIN_BYTES];
static uint32_t test_image_crc;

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
    msg->target_origin = ESCUPDATE_APP_ORIGIN;
    msg->image_abi = ESCUPDATE_IMAGE_ABI;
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
    msg.target_origin = ESCUPDATE_APP_ORIGIN;
    msg.image_abi = ESCUPDATE_IMAGE_ABI;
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

static escupdate_result_t send_remaining_image(escupdate_session_t *session)
{
    escupdate_action_t action;
    escupdate_result_t result;
    uint16_t chunk;
    uint32_t remaining;
    uint32_t attempts;

    attempts = 0ul;
    while (session->received < session->image_length && attempts < 4096ul) {
        remaining = (uint32_t)session->image_length
                    - (uint32_t)session->received;
        if (remaining > (uint32_t)ESCUPDATE_MAX_CHUNK_BYTES) {
            chunk = (uint16_t)ESCUPDATE_MAX_CHUNK_BYTES;
        } else {
            chunk = (uint16_t)remaining;
        }
        result = send_data(session, session->next_sequence,
                           session->next_offset, chunk, &action);
        CHECK_RESULT(result, ESCUPDATE_OK);
        if (result != ESCUPDATE_OK) {
            return result;
        }
        CHECK_ACTION(action, ESCUPDATE_ACTION_WRITE_CHUNK);
        result = escupdate_session_mark_written(session);
        CHECK_RESULT(result, ESCUPDATE_OK);
        if (result != ESCUPDATE_OK) {
            return result;
        }
        attempts++;
    }
    return ESCUPDATE_OK;
}

static escupdate_result_t send_and_ack_data(escupdate_session_t *session,
                                            uint32_t offset,
                                            uint16_t length)
{
    escupdate_action_t action;
    escupdate_result_t result;

    result = send_data(session, session->next_sequence, offset, length,
                       &action);
    CHECK_RESULT(result, ESCUPDATE_OK);
    if (result != ESCUPDATE_OK) {
        return result;
    }
    CHECK_ACTION(action, ESCUPDATE_ACTION_WRITE_CHUNK);
    result = escupdate_session_mark_written(session);
    CHECK_RESULT(result, ESCUPDATE_OK);
    return result;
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

static uint32_t get_le32(const uint8_t *raw)
{
    return (uint32_t)raw[0]
         | ((uint32_t)raw[1] << 8)
         | ((uint32_t)raw[2] << 16)
         | ((uint32_t)raw[3] << 24);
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
    set_le32(&raw[14], ESCUPDATE_APP_ORIGIN);
    set_le16(&raw[18], ESCUPDATE_IMAGE_ABI);
    set_le16(&raw[20], 0u);
    set_le16(&raw[22], commit);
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
    const uint8_t expected[24] = {
        0x41u, 0x42u, 0x4Du, 0x31u,
        0x02u, 0x00u,
        0x34u, 0x12u,
        0xEFu, 0xCDu, 0xABu, 0x89u,
        0xEFu, 0xBEu,
        0x00u, 0x50u, 0xFFu, 0x00u,
        0x01u, 0x00u,
        0x00u, 0x00u,
        0xFFu, 0xFFu
    };
    escupdate_manifest_t manifest;
    escupdate_manifest_t decoded;
    uint8_t raw[28];
    uint16_t index;

    manifest.magic = ESCUPDATE_MANIFEST_MAGIC;
    manifest.abi = ESCUPDATE_MANIFEST_ABI;
    manifest.image_length = 0x1234u;
    manifest.crc32 = 0x89ABCDEFul;
    manifest.generation = 0xBEEFu;
    manifest.target_origin = ESCUPDATE_APP_ORIGIN;
    manifest.image_abi = ESCUPDATE_IMAGE_ABI;
    for (index = 0u; index < 28u; index++) {
        raw[index] = 0xCCu;
    }

    CHECK_RESULT(escupdate_manifest_encode_pending(&manifest, raw, 28u),
                 ESCUPDATE_OK);
    CHECK_BYTES(raw, expected, 24u);
    CHECK(raw[24] == 0xCCu && raw[25] == 0xCCu
          && raw[26] == 0xCCu && raw[27] == 0xCCu);
    CHECK_RESULT(escupdate_manifest_decode(raw, 24u, &decoded),
                 ESCUPDATE_ERR_MANIFEST);

    CHECK_RESULT(escupdate_manifest_decode_expected(raw, 24u,
                                                    ESCUPDATE_APP_ORIGIN,
                                                    ESCUPDATE_IMAGE_ABI,
                                                    &decoded),
                 ESCUPDATE_ERR_MANIFEST);
}

static void test_manifest_layout_committed(void)
{
    const uint8_t expected[24] = {
        0x41u, 0x42u, 0x4Du, 0x31u,
        0x02u, 0x00u,
        0x34u, 0x12u,
        0xEFu, 0xCDu, 0xABu, 0x89u,
        0xEFu, 0xBEu,
        0x00u, 0x50u, 0xFFu, 0x00u,
        0x01u, 0x00u,
        0x00u, 0x00u,
        0x5Au, 0xA5u
    };
    escupdate_manifest_t manifest;
    escupdate_manifest_t decoded;
    uint8_t raw[24];

    manifest.magic = ESCUPDATE_MANIFEST_MAGIC;
    manifest.abi = ESCUPDATE_MANIFEST_ABI;
    manifest.image_length = 0x1234u;
    manifest.crc32 = 0x89ABCDEFul;
    manifest.generation = 0xBEEFu;
    manifest.target_origin = ESCUPDATE_APP_ORIGIN;
    manifest.image_abi = ESCUPDATE_IMAGE_ABI;

    CHECK_RESULT(escupdate_manifest_encode_committed(&manifest, raw, 24u),
                 ESCUPDATE_OK);
    CHECK_BYTES(raw, expected, 24u);

    decoded.magic = 0ul;
    decoded.abi = 0u;
    decoded.image_length = 0u;
    decoded.crc32 = 0ul;
    decoded.generation = 0u;
    decoded.target_origin = 0ul;
    decoded.image_abi = 0u;
    CHECK_RESULT(escupdate_manifest_decode(raw, 24u, &decoded), ESCUPDATE_OK);
    CHECK_U32(decoded.magic, ESCUPDATE_MANIFEST_MAGIC);
    CHECK_U16(decoded.abi, ESCUPDATE_MANIFEST_ABI);
    CHECK_U16(decoded.image_length, 0x1234u);
    CHECK_U32(decoded.crc32, 0x89ABCDEFul);
    CHECK_U16(decoded.generation, 0xBEEFu);
    CHECK_U32(decoded.target_origin, ESCUPDATE_APP_ORIGIN);
    CHECK_U16(decoded.image_abi, ESCUPDATE_IMAGE_ABI);

    CHECK_RESULT(escupdate_manifest_encode_pending(&manifest, raw, 24u),
                 ESCUPDATE_OK);
    CHECK(raw[22] == 0xFFu && raw[23] == 0xFFu);
    CHECK_RESULT(escupdate_manifest_decode(raw, 24u, &decoded),
                 ESCUPDATE_ERR_MANIFEST);
}

static void test_manifest_decode_rejects(void)
{
    escupdate_manifest_t decoded;
    uint8_t raw[24];

    make_committed_record(raw, ESCUPDATE_MANIFEST_ABI, 0x1234u,
                          ESCUPDATE_MANIFEST_COMMIT);
    CHECK_RESULT(escupdate_manifest_decode(raw, 0u, &decoded),
                 ESCUPDATE_ERR_MANIFEST);
    CHECK_RESULT(escupdate_manifest_decode(raw, 23u, &decoded),
                 ESCUPDATE_ERR_MANIFEST);
    CHECK_RESULT(escupdate_manifest_decode(raw, 25u, &decoded),
                 ESCUPDATE_ERR_MANIFEST);

    make_committed_record(raw, ESCUPDATE_MANIFEST_ABI, 0x1234u,
                          ESCUPDATE_MANIFEST_COMMIT);
    raw[0] = 0x42u;
    CHECK_RESULT(escupdate_manifest_decode(raw, 24u, &decoded),
                 ESCUPDATE_ERR_MANIFEST);

    make_committed_record(raw, 1u, 0x1234u, ESCUPDATE_MANIFEST_COMMIT);
    CHECK_RESULT(escupdate_manifest_decode(raw, 24u, &decoded),
                 ESCUPDATE_ERR_MANIFEST);

    make_committed_record(raw, ESCUPDATE_MANIFEST_ABI,
                          (uint16_t)(ESCUPDATE_IMAGE_MIN_BYTES - 1u),
                          ESCUPDATE_MANIFEST_COMMIT);
    CHECK_RESULT(escupdate_manifest_decode(raw, 24u, &decoded),
                 ESCUPDATE_ERR_MANIFEST);

    make_committed_record(raw, ESCUPDATE_MANIFEST_ABI, 0xE601u,
                          ESCUPDATE_MANIFEST_COMMIT);
    CHECK_RESULT(escupdate_manifest_decode(raw, 24u, &decoded),
                 ESCUPDATE_ERR_MANIFEST);

    make_committed_record(raw, ESCUPDATE_MANIFEST_ABI, 0x1234u, 0x0000u);
    CHECK_RESULT(escupdate_manifest_decode(raw, 24u, &decoded),
                 ESCUPDATE_ERR_MANIFEST);

    make_committed_record(raw, ESCUPDATE_MANIFEST_ABI, 0x1234u,
                          ESCUPDATE_MANIFEST_PENDING);
    CHECK_RESULT(escupdate_manifest_decode(raw, 24u, &decoded),
                 ESCUPDATE_ERR_MANIFEST);

    make_committed_record(raw, ESCUPDATE_MANIFEST_ABI, 0x1234u,
                          ESCUPDATE_MANIFEST_COMMIT);
    set_le16(&raw[20], 1u);
    CHECK_RESULT(escupdate_manifest_decode(raw, 24u, &decoded),
                 ESCUPDATE_ERR_MANIFEST);

    make_committed_record(raw, ESCUPDATE_MANIFEST_ABI, 0x1234u,
                          ESCUPDATE_MANIFEST_COMMIT);
    set_le32(&raw[14], ESCUPDATE_APP_ORIGIN - 1ul);
    CHECK_RESULT(escupdate_manifest_decode(raw, 24u, &decoded),
                 ESCUPDATE_ERR_DECLARATION);

    make_committed_record(raw, ESCUPDATE_MANIFEST_ABI, 0x1234u,
                          ESCUPDATE_MANIFEST_COMMIT);
    set_le16(&raw[18], 2u);
    CHECK_RESULT(escupdate_manifest_decode(raw, 24u, &decoded),
                 ESCUPDATE_ERR_DECLARATION);

    make_committed_record(raw, ESCUPDATE_MANIFEST_ABI, 0xA600u,
                          ESCUPDATE_MANIFEST_COMMIT);
    CHECK_RESULT(escupdate_manifest_decode(raw, 24u, &decoded), ESCUPDATE_OK);
    CHECK_U16(decoded.image_length, ESCUPDATE_MAX_IMAGE_BYTES);
}

static void test_manifest_encode_validation(void)
{
    escupdate_manifest_t manifest;
    uint8_t raw[24];

    manifest.magic = ESCUPDATE_MANIFEST_MAGIC;
    manifest.abi = ESCUPDATE_MANIFEST_ABI;
    manifest.image_length = ESCUPDATE_IMAGE_MIN_BYTES;
    manifest.crc32 = 0ul;
    manifest.generation = 0u;
    manifest.target_origin = ESCUPDATE_APP_ORIGIN;
    manifest.image_abi = ESCUPDATE_IMAGE_ABI;

    CHECK_RESULT(escupdate_manifest_encode_committed(&manifest, raw, 23u),
                 ESCUPDATE_ERR_CAPACITY);
    CHECK_RESULT(escupdate_manifest_encode_pending(&manifest, raw, 0u),
                 ESCUPDATE_ERR_CAPACITY);

    manifest.magic = 0ul;
    CHECK_RESULT(escupdate_manifest_encode_committed(&manifest, raw, 24u),
                 ESCUPDATE_ERR_MANIFEST);
    manifest.magic = ESCUPDATE_MANIFEST_MAGIC;
    manifest.abi = 1u;
    CHECK_RESULT(escupdate_manifest_encode_pending(&manifest, raw, 24u),
                 ESCUPDATE_ERR_MANIFEST);
    manifest.abi = ESCUPDATE_MANIFEST_ABI;
    manifest.image_length = 0u;
    CHECK_RESULT(escupdate_manifest_encode_committed(&manifest, raw, 24u),
                 ESCUPDATE_ERR_LENGTH);
    manifest.image_length = 0xE601u;
    CHECK_RESULT(escupdate_manifest_encode_pending(&manifest, raw, 24u),
                 ESCUPDATE_ERR_LENGTH);
    manifest.image_length = ESCUPDATE_IMAGE_MIN_BYTES;
    manifest.target_origin = ESCUPDATE_APP_ORIGIN + 1ul;
    CHECK_RESULT(escupdate_manifest_encode_pending(&manifest, raw, 24u),
                 ESCUPDATE_ERR_DECLARATION);
    manifest.target_origin = ESCUPDATE_APP_ORIGIN;
    manifest.image_abi = 2u;
    CHECK_RESULT(escupdate_manifest_encode_pending(&manifest, raw, 24u),
                 ESCUPDATE_ERR_DECLARATION);
}

static void test_identity_record(void)
{
    uint8_t record[ESCUPDATE_IDENTITY_LEN];
    escupdate_identity_t decoded;

    CHECK_RESULT(escupdate_identity_encode(ESCUPDATE_APP_ORIGIN,
                                           ESCUPDATE_IMAGE_ABI,
                                           record, ESCUPDATE_IDENTITY_LEN),
                 ESCUPDATE_OK);
    CHECK_U32(record[0], 0x41u);
    CHECK_U32(record[1], 0x42u);
    CHECK_U32(record[2], 0x49u);
    CHECK_U32(record[3], 0x52u);
    CHECK_U16(record[4], ESCUPDATE_IDENTITY_FORMAT);
    CHECK_U16(record[5], 0u);
    CHECK_U16(record[6], ESCUPDATE_IMAGE_ABI);
    CHECK_U32(escupdate_crc32(record, 12u),
              get_le32(&record[12]));
    CHECK_RESULT(escupdate_identity_decode(record, ESCUPDATE_IDENTITY_LEN,
                                           ESCUPDATE_APP_ORIGIN,
                                           ESCUPDATE_IMAGE_ABI, &decoded),
                 ESCUPDATE_OK);
    CHECK_U32(decoded.target_origin, ESCUPDATE_APP_ORIGIN);
    CHECK_U16(decoded.image_abi, ESCUPDATE_IMAGE_ABI);

    record[12] ^= 0x01u;
    CHECK_RESULT(escupdate_identity_decode(record, ESCUPDATE_IDENTITY_LEN,
                                           ESCUPDATE_APP_ORIGIN,
                                           ESCUPDATE_IMAGE_ABI, &decoded),
                 ESCUPDATE_ERR_MANIFEST);
    record[12] ^= 0x01u;

    CHECK_RESULT(escupdate_identity_decode(record,
                                           (uint16_t)(ESCUPDATE_IDENTITY_LEN - 1u),
                                           ESCUPDATE_APP_ORIGIN,
                                           ESCUPDATE_IMAGE_ABI, &decoded),
                 ESCUPDATE_ERR_MANIFEST);
    CHECK_RESULT(escupdate_identity_decode(record, ESCUPDATE_IDENTITY_LEN,
                                           ESCUPDATE_APP_ORIGIN + 1ul,
                                           ESCUPDATE_IMAGE_ABI, &decoded),
                 ESCUPDATE_ERR_DECLARATION);
    CHECK_RESULT(escupdate_identity_decode(record, ESCUPDATE_IDENTITY_LEN,
                                           ESCUPDATE_APP_ORIGIN,
                                           ESCUPDATE_IMAGE_ABI + 1u, &decoded),
                 ESCUPDATE_ERR_DECLARATION);
}

static void test_reset_target_and_image_check(void)
{
    uint8_t record[ESCUPDATE_IDENTITY_LEN];
    uint8_t reset[3];
    escupdate_manifest_t manifest;

    manifest.magic = ESCUPDATE_MANIFEST_MAGIC;
    manifest.abi = ESCUPDATE_MANIFEST_ABI;
    manifest.image_length = ESCUPDATE_IMAGE_MIN_BYTES;
    manifest.crc32 = 0ul;
    manifest.generation = 1u;
    manifest.target_origin = ESCUPDATE_APP_ORIGIN;
    manifest.image_abi = ESCUPDATE_IMAGE_ABI;

    CHECK_RESULT(escupdate_identity_encode(manifest.target_origin,
                                           manifest.image_abi,
                                           record, ESCUPDATE_IDENTITY_LEN),
                 ESCUPDATE_OK);
    reset[0] = ESCUPDATE_RESET_OPCODE;
    reset[1] = 0x50u;
    reset[2] = 0x03u;
    CHECK(escupdate_reset_target_ok(reset, manifest.target_origin,
                                    manifest.image_length) == 1u);
    CHECK(escupdate_reset_target_ok(reset, manifest.target_origin,
                                    (uint16_t)(ESCUPDATE_IMAGE_MIN_BYTES - 1u))
          == 1u);
    reset[1] = 0x4Fu;
    reset[2] = 0xFFu;
    CHECK(escupdate_reset_target_ok(reset, manifest.target_origin,
                                    manifest.image_length) == 0u);
    reset[1] = 0x50u;
    reset[2] = 0x00u;
    CHECK(escupdate_reset_target_ok(reset, manifest.target_origin,
                                    manifest.image_length) == 1u);
    CHECK(escupdate_reset_target_ok(reset, manifest.target_origin, 0u) == 0u);
    reset[0] = 0x03u;
    CHECK(escupdate_reset_target_ok(reset, manifest.target_origin,
                                    manifest.image_length) == 0u);

    /* The pre-0xFF5000 layout's reset target is not in this window any more. */
    reset[0] = ESCUPDATE_RESET_OPCODE;
    reset[1] = 0x10u;
    reset[2] = 0x03u;
    CHECK(escupdate_reset_target_ok(reset, manifest.target_origin,
                                    manifest.image_length) == 0u);

    reset[0] = ESCUPDATE_RESET_OPCODE;
    reset[1] = 0x50u;
    reset[2] = 0x03u;
    CHECK_RESULT(escupdate_image_check(&manifest, record, reset),
                 ESCUPDATE_OK);
    manifest.image_length = (uint16_t)(ESCUPDATE_IMAGE_MIN_BYTES - 1u);
    CHECK_RESULT(escupdate_image_check(&manifest, record, reset),
                 ESCUPDATE_ERR_LENGTH);
    manifest.image_length = ESCUPDATE_IMAGE_MIN_BYTES;
    manifest.target_origin = ESCUPDATE_APP_ORIGIN + 1ul;
    CHECK_RESULT(escupdate_image_check(&manifest, record, reset),
                 ESCUPDATE_ERR_DECLARATION);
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
    uint32_t bad_offset;
    escupdate_result_t result;

    start_active(&session, SESSION_NONCE, SESSION_TOKEN);

    result = send_data(&session, 0u, ESCUPDATE_APP_ORIGIN, 1u, &action);
    CHECK_RESULT(result, ESCUPDATE_ERR_STATE);

    message_init(&msg, ESCUPDATE_KIND_ERASE_APP, LOCAL_NODE + 1u);
    msg.token = SESSION_TOKEN;
    msg.length = IMAGE_LENGTH;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_NODE);

    message_init(&msg, ESCUPDATE_KIND_ERASE_APP, LOCAL_NODE);
    msg.token = (uint16_t)(SESSION_TOKEN ^ 0x01u);
    msg.length = IMAGE_LENGTH;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_TOKEN);

    msg.token = SESSION_TOKEN;
    msg.length = 0u;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_LENGTH);
    msg.length = 0xE601u;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_LENGTH);
    msg.length = (uint16_t)(ESCUPDATE_IMAGE_MIN_BYTES - 1u);
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_LENGTH);
    msg.length = IMAGE_LENGTH;
    msg.target_origin = ESCUPDATE_APP_ORIGIN + 1ul;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_DECLARATION);
    msg.target_origin = ESCUPDATE_APP_ORIGIN;
    msg.image_abi = (uint16_t)(ESCUPDATE_IMAGE_ABI + 1u);
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_DECLARATION);
    CHECK_STATE(&session, ESCUPDATE_STATE_ACTIVE);

    bad_offset = 0x11223344ul;
    msg.image_abi = ESCUPDATE_IMAGE_ABI;
    msg.offset = bad_offset;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_OK);
    CHECK_ACTION(action, ESCUPDATE_ACTION_ERASE_APP);
    CHECK_STATE(&session, ESCUPDATE_STATE_ERASING);
    CHECK_U16(session.image_length, IMAGE_LENGTH);
    CHECK_U32(session.image_crc32, bad_offset);
    CHECK_U32(session.target_origin, ESCUPDATE_APP_ORIGIN);
    CHECK_U16(session.image_abi, ESCUPDATE_IMAGE_ABI);

    result = send_data(&session, 0u, ESCUPDATE_APP_ORIGIN, 22u, &action);
    CHECK_RESULT(result, ESCUPDATE_ERR_STATE);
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

    start_receiving(&session, IMAGE_LENGTH, 0x01020304ul);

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

    start_receiving(&session, IMAGE_LENGTH, 0ul);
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
    escupdate_result_t result;
    uint16_t attempts;
    uint16_t tail;

    start_receiving(&session, IMAGE_LENGTH, 0ul);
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

    /* Fill exactly to the declared image length, then one byte past it is
     * outside the declared image even though it is inside the app window. */
    result = send_remaining_image(&session);
    CHECK_RESULT(result, ESCUPDATE_OK);
    CHECK_U16(session.received, IMAGE_LENGTH);
    CHECK_RESULT(send_data(&session, session.next_sequence,
                           session.next_offset, 1u, &action),
                 ESCUPDATE_ERR_RANGE);

    /* ESCUPDATE_MAX_IMAGE_BYTES (0xA600) is not a multiple of the 22-byte
     * chunk, so the loop stops on the last whole chunk and leaves a tail of
     * ESCUPDATE_MAX_IMAGE_BYTES % 22 bytes.  Both the bound (4096 chunks) and
     * the tail are derived from the window, so a moved origin cannot make this
     * loop unbounded or the tail arithmetic stale. */
    start_receiving(&session, (uint16_t)ESCUPDATE_MAX_IMAGE_BYTES, 0ul);
    attempts = 0u;
    while (session.next_offset < ESCUPDATE_APP_LIMIT - 22ul
           && attempts < 4096u) {
        result = send_and_ack_data(&session, session.next_offset, 22u);
        if (result != ESCUPDATE_OK) {
            break;
        }
        attempts++;
    }
    tail = (uint16_t)(ESCUPDATE_MAX_IMAGE_BYTES % 22u);
    CHECK(tail > 0u && tail < 22u);
    CHECK_U32(session.next_offset, ESCUPDATE_APP_LIMIT - (uint32_t)tail);
    CHECK_RESULT(send_data(&session, session.next_sequence, session.next_offset,
                           (uint16_t)(tail + 1u), &action),
                 ESCUPDATE_ERR_RANGE);
    CHECK_RESULT(send_data(&session, session.next_sequence, session.next_offset,
                           22u, &action),
                 ESCUPDATE_ERR_RANGE);
    CHECK_RESULT(send_data(&session, session.next_sequence, session.next_offset,
                           tail, &action),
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
    escupdate_result_t result;

    start_receiving(&session, IMAGE_LENGTH, 0ul);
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

    result = send_remaining_image(&session);
    CHECK_RESULT(result, ESCUPDATE_OK);
    CHECK_U16(session.received, IMAGE_LENGTH);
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
    escupdate_result_t result;

    CHECK_U32(ESCUPDATE_MAX_CHUNK_BYTES, 22u);

    start_receiving(&session, IMAGE_LENGTH, test_image_crc);
    message_init(&msg, ESCUPDATE_KIND_RUN, LOCAL_NODE);
    msg.token = SESSION_TOKEN;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_ERR_STATE);

    result = send_remaining_image(&session);
    CHECK_RESULT(result, ESCUPDATE_OK);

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
                                                 test_image_crc ^ 0x01ul),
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
    escupdate_result_t result;

    start_receiving(&session, IMAGE_LENGTH, test_image_crc);
    result = send_remaining_image(&session);
    CHECK_RESULT(result, ESCUPDATE_OK);

    message_init(&msg, ESCUPDATE_KIND_VERIFY, LOCAL_NODE);
    msg.token = SESSION_TOKEN;
    CHECK_RESULT(escupdate_session_accept(&session, &msg, 0u, &action),
                 ESCUPDATE_OK);
    CHECK_RESULT(escupdate_session_mark_verified(&session, test_image_crc),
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

    CHECK_RESULT(escupdate_session_mark_verified(&session, test_image_crc),
                 ESCUPDATE_ERR_STATE);
    CHECK_RESULT(escupdate_session_mark_committed(&session),
                 ESCUPDATE_ERR_STATE);
}

static void test_zero_crc_is_valid(void)
{
    escupdate_session_t session;
    escupdate_message_t msg;
    escupdate_action_t action;
    escupdate_result_t result;

    start_receiving(&session, IMAGE_LENGTH, 0ul);
    result = send_remaining_image(&session);
    CHECK_RESULT(result, ESCUPDATE_OK);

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
    uint16_t index;

    for (index = 0u; index < (uint16_t)ESCUPDATE_IMAGE_MIN_BYTES; index++) {
        test_image[index] = (uint8_t)((index * 7u + 3u) & 0xFFu);
    }
    test_image_crc = escupdate_crc32(test_image,
                                     (uint16_t)ESCUPDATE_IMAGE_MIN_BYTES);

    test_crc32_vector();
    test_manifest_layout_pending();
    test_manifest_layout_committed();
    test_manifest_decode_rejects();
    test_manifest_encode_validation();
    test_identity_record();
    test_reset_target_and_image_check();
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
