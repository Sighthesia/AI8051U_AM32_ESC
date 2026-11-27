/*
 * escupdate_protocol.c
 *
 * Pure update-session state and manifest serialization.  See the header for
 * the byte layout and the field meaning of each kind.  This file performs no
 * I/O and touches no CPU register, so the host tests exercise the same code
 * the loader runs.
 */

#include "escupdate_protocol.h"

uint8_t escupdate_uid_matches(const uint8_t *left, const uint8_t *right)
{
    uint8_t index;

    for (index = 0u; index < 7u; index++) {
        if (left[index] != right[index]) {
            return 0u;
        }
    }
    return 1u;
}

void escupdate_uid_copy(uint8_t *destination, const uint8_t *source)
{
    uint8_t index;

    for (index = 0u; index < 7u; index++) {
        destination[index] = source[index];
    }
}

uint8_t escupdate_uid_is_zero(const uint8_t uid[7])
{
    uint8_t combined;
    uint8_t index;

    combined = 0u;
    for (index = 0u; index < 7u; index++) {
        combined = (uint8_t)(combined | uid[index]);
    }
    return (uint8_t)(combined == 0u ? 1u : 0u);
}

static uint16_t escupdate_read_le16(const uint8_t *raw)
{
    return (uint16_t)((uint16_t)raw[0] | (uint16_t)((uint16_t)raw[1] << 8));
}

static uint32_t escupdate_read_le32(const uint8_t *raw)
{
    return (uint32_t)raw[0]
         | ((uint32_t)raw[1] << 8)
         | ((uint32_t)raw[2] << 16)
         | ((uint32_t)raw[3] << 24);
}

static void escupdate_write_le16(uint8_t *raw, uint16_t value)
{
    raw[0] = (uint8_t)(value & 0xFFu);
    raw[1] = (uint8_t)(value >> 8);
}

static void escupdate_write_le32(uint8_t *raw, uint32_t value)
{
    raw[0] = (uint8_t)(value & 0xFFul);
    raw[1] = (uint8_t)((value >> 8) & 0xFFul);
    raw[2] = (uint8_t)((value >> 16) & 0xFFul);
    raw[3] = (uint8_t)((value >> 24) & 0xFFul);
}

uint32_t escupdate_crc32_update(uint32_t crc,
                                const uint8_t *bytes,
                                uint16_t length)
{
    uint16_t index;
    uint8_t bit_index;

    for (index = 0u; index < length; index++) {
        crc ^= (uint32_t)bytes[index];
        for (bit_index = 0u; bit_index < 8u; bit_index++) {
            if ((crc & 1ul) != 0ul) {
                crc = (crc >> 1) ^ ESCUPDATE_CRC32_POLY;
            } else {
                crc = crc >> 1;
            }
        }
    }
    return crc;
}

uint32_t escupdate_crc32(const uint8_t *bytes, uint16_t length)
{
    return escupdate_crc32_update(ESCUPDATE_CRC32_INIT, bytes, length)
         ^ ESCUPDATE_CRC32_XOROUT;
}

void escupdate_session_init(escupdate_session_t *state,
                            const uint8_t local_uid[7],
                            uint8_t local_node)
{
    uint8_t index;

    state->state = ESCUPDATE_STATE_UNLOCKED;
    for (index = 0u; index < 7u; index++) {
        state->local_uid[index] = local_uid[index];
    }
    state->local_node = local_node;
    state->nonce = 0u;
    state->last_nonce = 0u;
    state->token = 0u;
    state->next_sequence = 0u;
    state->image_length = 0u;
    state->received = 0u;
    state->next_offset = ESCUPDATE_APP_ORIGIN;
    state->image_crc32 = 0ul;
    state->target_origin = ESCUPDATE_APP_ORIGIN;
    state->image_abi = ESCUPDATE_IMAGE_ABI;
    state->write_pending = 0u;
    state->pending_length = 0u;
}

void escupdate_session_abort(escupdate_session_t *state)
{
    state->state = ESCUPDATE_STATE_LOCKED;
    state->nonce = 0u;
    state->token = 0u;
    state->next_sequence = 0u;
    state->image_length = 0u;
    state->received = 0u;
    state->next_offset = ESCUPDATE_APP_ORIGIN;
    state->image_crc32 = 0ul;
    state->target_origin = ESCUPDATE_APP_ORIGIN;
    state->image_abi = ESCUPDATE_IMAGE_ABI;
    state->write_pending = 0u;
    state->pending_length = 0u;
}

escupdate_result_t escupdate_session_mark_erased(escupdate_session_t *state)
{
    if (state->state != ESCUPDATE_STATE_ERASING) {
        return ESCUPDATE_ERR_STATE;
    }
    state->state = ESCUPDATE_STATE_RECEIVING;
    state->next_sequence = 0u;
    state->next_offset = ESCUPDATE_APP_ORIGIN;
    state->received = 0u;
    state->write_pending = 0u;
    state->pending_length = 0u;
    return ESCUPDATE_OK;
}

escupdate_result_t escupdate_session_mark_written(escupdate_session_t *state)
{
    if (state->state != ESCUPDATE_STATE_RECEIVING
        || state->write_pending == 0u) {
        return ESCUPDATE_ERR_STATE;
    }
    state->next_sequence++;
    state->next_offset += (uint32_t)state->pending_length;
    state->received = (uint16_t)((uint32_t)state->received
                                 + (uint32_t)state->pending_length);
    state->write_pending = 0u;
    state->pending_length = 0u;
    return ESCUPDATE_OK;
}

escupdate_result_t escupdate_session_mark_verified(escupdate_session_t *state,
                                                   uint32_t actual_crc32)
{
    if (state->state != ESCUPDATE_STATE_VERIFYING) {
        return ESCUPDATE_ERR_STATE;
    }
    if (actual_crc32 != state->image_crc32) {
        escupdate_session_abort(state);
        return ESCUPDATE_ERR_CRC;
    }
    state->state = ESCUPDATE_STATE_VERIFIED;
    return ESCUPDATE_OK;
}

escupdate_result_t escupdate_session_mark_committed(escupdate_session_t *state)
{
    if (state->state != ESCUPDATE_STATE_VERIFIED) {
        return ESCUPDATE_ERR_STATE;
    }
    state->state = ESCUPDATE_STATE_COMMITTED;
    return ESCUPDATE_OK;
}

escupdate_result_t escupdate_session_accept(escupdate_session_t *state,
                                            const escupdate_message_t *msg,
                                            uint16_t issued_token,
                                            escupdate_action_t *action)
{
    escupdate_result_t check_result;

    *action = ESCUPDATE_ACTION_NONE;

    if (msg->kind == ESCUPDATE_KIND_ABORT) {
        if (msg->node != state->local_node) {
            return ESCUPDATE_ERR_NODE;
        }
        escupdate_session_abort(state);
        *action = ESCUPDATE_ACTION_ABORTED;
        return ESCUPDATE_OK;
    }

    if (msg->node != state->local_node) {
        return ESCUPDATE_ERR_NODE;
    }

    switch (msg->kind) {
    case ESCUPDATE_KIND_LOCK:
        if (state->state != ESCUPDATE_STATE_UNLOCKED) {
            return ESCUPDATE_ERR_STATE;
        }
        state->state = ESCUPDATE_STATE_LOCKED;
        *action = ESCUPDATE_ACTION_LOCKED;
        return ESCUPDATE_OK;

    case ESCUPDATE_KIND_ENTER:
        if (state->state != ESCUPDATE_STATE_LOCKED) {
            return ESCUPDATE_ERR_STATE;
        }
        if (escupdate_uid_matches(msg->uid, state->local_uid) == 0u) {
            return ESCUPDATE_ERR_UID;
        }
        if (msg->nonce == 0u || msg->nonce == state->last_nonce) {
            return ESCUPDATE_ERR_NONCE;
        }
        if (issued_token == 0u) {
            return ESCUPDATE_ERR_TOKEN;
        }
        state->state = ESCUPDATE_STATE_ACTIVE;
        state->nonce = msg->nonce;
        state->last_nonce = msg->nonce;
        state->token = issued_token;
        state->next_sequence = 0u;
        state->next_offset = ESCUPDATE_APP_ORIGIN;
        state->image_length = 0u;
        state->received = 0u;
        state->image_crc32 = 0ul;
        state->target_origin = ESCUPDATE_APP_ORIGIN;
        state->image_abi = ESCUPDATE_IMAGE_ABI;
        state->write_pending = 0u;
        state->pending_length = 0u;
        *action = ESCUPDATE_ACTION_ENTERED;
        return ESCUPDATE_OK;

    case ESCUPDATE_KIND_ERASE_APP:
        if (state->state != ESCUPDATE_STATE_ACTIVE) {
            return ESCUPDATE_ERR_STATE;
        }
        if (msg->token != state->token) {
            return ESCUPDATE_ERR_TOKEN;
        }
        check_result = escupdate_declaration_check(msg->length,
                                                   msg->target_origin,
                                                   msg->image_abi);
        if (check_result != ESCUPDATE_OK) {
            return check_result;
        }
        state->state = ESCUPDATE_STATE_ERASING;
        state->image_length = msg->length;
        state->image_crc32 = msg->offset;
        state->target_origin = msg->target_origin;
        state->image_abi = msg->image_abi;
        state->next_sequence = 0u;
        state->next_offset = ESCUPDATE_APP_ORIGIN;
        state->received = 0u;
        state->write_pending = 0u;
        state->pending_length = 0u;
        *action = ESCUPDATE_ACTION_ERASE_APP;
        return ESCUPDATE_OK;

    case ESCUPDATE_KIND_DATA:
        if (state->state != ESCUPDATE_STATE_RECEIVING) {
            return ESCUPDATE_ERR_STATE;
        }
        if (msg->token != state->token) {
            return ESCUPDATE_ERR_TOKEN;
        }
        if (state->write_pending != 0u) {
            /* The semantic message carries no data bytes, so a repeat cannot
             * be proven identical; refuse every DATA until mark_written(). */
            return ESCUPDATE_ERR_STATE;
        }
        if (msg->sequence != state->next_sequence) {
            return ESCUPDATE_ERR_SEQUENCE;
        }
        if (msg->offset != state->next_offset) {
            return ESCUPDATE_ERR_OFFSET;
        }
        if (msg->length < 1u || msg->length > ESCUPDATE_MAX_CHUNK_BYTES) {
            return ESCUPDATE_ERR_LENGTH;
        }
        if (msg->offset < ESCUPDATE_APP_ORIGIN
            || msg->offset >= ESCUPDATE_APP_LIMIT) {
            return ESCUPDATE_ERR_RANGE;
        }
        if ((uint32_t)msg->length > ESCUPDATE_APP_LIMIT - msg->offset) {
            return ESCUPDATE_ERR_RANGE;
        }
        if ((uint32_t)state->received + (uint32_t)msg->length
            > (uint32_t)state->image_length) {
            return ESCUPDATE_ERR_RANGE;
        }
        state->write_pending = 1u;
        state->pending_length = msg->length;
        *action = ESCUPDATE_ACTION_WRITE_CHUNK;
        return ESCUPDATE_OK;

    case ESCUPDATE_KIND_VERIFY:
        if (state->state != ESCUPDATE_STATE_RECEIVING) {
            return ESCUPDATE_ERR_STATE;
        }
        if (msg->token != state->token) {
            return ESCUPDATE_ERR_TOKEN;
        }
        if (state->image_length == 0u
            || state->received != state->image_length) {
            return ESCUPDATE_ERR_STATE;
        }
        state->state = ESCUPDATE_STATE_VERIFYING;
        *action = ESCUPDATE_ACTION_VERIFY;
        return ESCUPDATE_OK;

    case ESCUPDATE_KIND_RUN:
        if (state->state != ESCUPDATE_STATE_COMMITTED) {
            return ESCUPDATE_ERR_STATE;
        }
        if (msg->token != state->token) {
            return ESCUPDATE_ERR_TOKEN;
        }
        *action = ESCUPDATE_ACTION_RUN;
        return ESCUPDATE_OK;

    default:
        return ESCUPDATE_ERR_KIND;
    }
}

escupdate_result_t escupdate_declaration_check(uint16_t image_length,
                                               uint32_t target_origin,
                                               uint16_t image_abi)
{
    if ((uint32_t)image_length < ESCUPDATE_IMAGE_MIN_BYTES
        || (uint32_t)image_length > ESCUPDATE_MAX_IMAGE_BYTES) {
        return ESCUPDATE_ERR_LENGTH;
    }
    if (target_origin != ESCUPDATE_APP_ORIGIN
        || image_abi != ESCUPDATE_IMAGE_ABI) {
        return ESCUPDATE_ERR_DECLARATION;
    }
    return ESCUPDATE_OK;
}

escupdate_result_t escupdate_identity_encode(uint32_t target_origin,
                                             uint16_t image_abi,
                                             uint8_t *raw,
                                             uint16_t capacity)
{
    uint32_t record_crc;

    if (raw == 0) {
        return ESCUPDATE_ERR_MANIFEST;
    }
    if (capacity < ESCUPDATE_IDENTITY_LEN) {
        return ESCUPDATE_ERR_CAPACITY;
    }
    if (target_origin < 0x00FF0000ul || target_origin >= 0x01000000ul) {
        return ESCUPDATE_ERR_DECLARATION;
    }
    if (image_abi != ESCUPDATE_IMAGE_ABI) {
        return ESCUPDATE_ERR_DECLARATION;
    }

    escupdate_write_le32(&raw[0], ESCUPDATE_IDENTITY_MAGIC);
    raw[4] = (uint8_t)ESCUPDATE_IDENTITY_FORMAT;
    raw[5] = 0u;
    escupdate_write_le16(&raw[6], image_abi);
    escupdate_write_le32(&raw[8], target_origin);
    record_crc = escupdate_crc32(raw, 12u);
    escupdate_write_le32(&raw[12], record_crc);
    return ESCUPDATE_OK;
}

escupdate_result_t escupdate_identity_decode(const uint8_t *raw,
                                             uint16_t len,
                                             uint32_t expected_origin,
                                             uint16_t expected_image_abi,
                                             escupdate_identity_t *identity)
{
    uint32_t record_crc;
    uint16_t decoded_image_abi;
    uint32_t decoded_origin;

    if (raw == 0 || len != ESCUPDATE_IDENTITY_LEN) {
        return ESCUPDATE_ERR_MANIFEST;
    }
    if (escupdate_read_le32(&raw[0]) != ESCUPDATE_IDENTITY_MAGIC) {
        return ESCUPDATE_ERR_MANIFEST;
    }
    if (raw[4] != (uint8_t)ESCUPDATE_IDENTITY_FORMAT || raw[5] != 0u) {
        return ESCUPDATE_ERR_MANIFEST;
    }
    record_crc = escupdate_read_le32(&raw[12]);
    if (escupdate_crc32(raw, 12u) != record_crc) {
        return ESCUPDATE_ERR_MANIFEST;
    }

    decoded_image_abi = escupdate_read_le16(&raw[6]);
    decoded_origin = escupdate_read_le32(&raw[8]);
    if (decoded_origin != expected_origin
        || decoded_image_abi != expected_image_abi) {
        return ESCUPDATE_ERR_DECLARATION;
    }
    if (identity != 0) {
        identity->target_origin = decoded_origin;
        identity->image_abi = decoded_image_abi;
    }
    return ESCUPDATE_OK;
}

uint8_t escupdate_reset_target_ok(const uint8_t *reset,
                                  uint32_t origin,
                                  uint16_t image_length)
{
    uint32_t operand;
    uint32_t target;

    if (reset == 0 || image_length < 3u) {
        return 0u;
    }
    if (reset[0] != (uint8_t)ESCUPDATE_RESET_OPCODE) {
        return 0u;
    }
    /* C251 LJMP carries a 16-bit offset in the current 64 KiB code bank. */
    operand = (uint32_t)(((uint32_t)reset[1] << 8) | (uint32_t)reset[2]);
    target = (origin & 0x00FF0000ul) | operand;
    if (target < origin) {
        return 0u;
    }
    if ((uint32_t)(target - origin) >= (uint32_t)image_length) {
        return 0u;
    }
    return 1u;
}

escupdate_result_t escupdate_image_check(const escupdate_manifest_t *manifest,
                                         const uint8_t *identity_record,
                                         const uint8_t *reset)
{
    escupdate_result_t result;

    if (manifest == 0) {
        return ESCUPDATE_ERR_MANIFEST;
    }
    result = escupdate_declaration_check(manifest->image_length,
                                         manifest->target_origin,
                                         manifest->image_abi);
    if (result != ESCUPDATE_OK) {
        return result;
    }
    result = escupdate_identity_decode(identity_record,
                                       ESCUPDATE_IDENTITY_LEN,
                                       manifest->target_origin,
                                       manifest->image_abi, 0);
    if (result != ESCUPDATE_OK) {
        return result;
    }
    if (escupdate_reset_target_ok(reset, manifest->target_origin,
                                  manifest->image_length) == 0u) {
        return ESCUPDATE_ERR_RANGE;
    }
    return ESCUPDATE_OK;
}

escupdate_result_t escupdate_manifest_decode_expected(
    const uint8_t *raw,
    uint16_t len,
    uint32_t expected_origin,
    uint16_t expected_image_abi,
    escupdate_manifest_t *manifest)
{
    escupdate_manifest_t decoded;

    if (raw == 0 || manifest == 0 || len != ESCUPDATE_MANIFEST_LEN) {
        return ESCUPDATE_ERR_MANIFEST;
    }
    decoded.magic = escupdate_read_le32(&raw[0]);
    decoded.abi = escupdate_read_le16(&raw[4]);
    decoded.image_length = escupdate_read_le16(&raw[6]);
    decoded.crc32 = escupdate_read_le32(&raw[8]);
    decoded.generation = escupdate_read_le16(&raw[12]);
    decoded.target_origin = escupdate_read_le32(&raw[14]);
    decoded.image_abi = escupdate_read_le16(&raw[18]);

    if (decoded.magic != ESCUPDATE_MANIFEST_MAGIC) {
        return ESCUPDATE_ERR_MANIFEST;
    }
    if (decoded.abi != ESCUPDATE_MANIFEST_ABI) {
        return ESCUPDATE_ERR_MANIFEST;
    }
    if ((uint32_t)decoded.image_length < ESCUPDATE_IMAGE_MIN_BYTES
        || (uint32_t)decoded.image_length > ESCUPDATE_MAX_IMAGE_BYTES) {
        return ESCUPDATE_ERR_MANIFEST;
    }
    if (escupdate_read_le16(&raw[20]) != 0u) {
        return ESCUPDATE_ERR_MANIFEST;
    }
    if (escupdate_read_le16(&raw[22]) != ESCUPDATE_MANIFEST_COMMIT) {
        return ESCUPDATE_ERR_MANIFEST;
    }
    if (decoded.target_origin != expected_origin
        || decoded.image_abi != expected_image_abi) {
        return ESCUPDATE_ERR_DECLARATION;
    }
    *manifest = decoded;
    return ESCUPDATE_OK;
}

escupdate_result_t escupdate_manifest_decode(const uint8_t *raw,
                                             uint16_t len,
                                             escupdate_manifest_t *manifest)
{
    return escupdate_manifest_decode_expected(raw, len,
                                              ESCUPDATE_APP_ORIGIN,
                                              ESCUPDATE_IMAGE_ABI,
                                              manifest);
}

static escupdate_result_t escupdate_manifest_encode(
    const escupdate_manifest_t *manifest,
    uint8_t *raw,
    uint16_t capacity,
    uint16_t commit)
{
    escupdate_result_t result;

    if (raw == 0) {
        return ESCUPDATE_ERR_MANIFEST;
    }
    if (capacity < ESCUPDATE_MANIFEST_LEN) {
        return ESCUPDATE_ERR_CAPACITY;
    }
    if (manifest == 0) {
        return ESCUPDATE_ERR_MANIFEST;
    }
    if (manifest->magic != ESCUPDATE_MANIFEST_MAGIC
        || manifest->abi != ESCUPDATE_MANIFEST_ABI) {
        return ESCUPDATE_ERR_MANIFEST;
    }
    result = escupdate_declaration_check(manifest->image_length,
                                         manifest->target_origin,
                                         manifest->image_abi);
    if (result != ESCUPDATE_OK) {
        return result;
    }

    escupdate_write_le32(&raw[0], manifest->magic);
    escupdate_write_le16(&raw[4], manifest->abi);
    escupdate_write_le16(&raw[6], manifest->image_length);
    escupdate_write_le32(&raw[8], manifest->crc32);
    escupdate_write_le16(&raw[12], manifest->generation);
    escupdate_write_le32(&raw[14], manifest->target_origin);
    escupdate_write_le16(&raw[18], manifest->image_abi);
    escupdate_write_le16(&raw[20], 0u);
    escupdate_write_le16(&raw[22], commit);
    return ESCUPDATE_OK;
}

escupdate_result_t escupdate_manifest_encode_pending(
    const escupdate_manifest_t *manifest, uint8_t *raw, uint16_t capacity)
{
    return escupdate_manifest_encode(manifest, raw, capacity,
                                     ESCUPDATE_MANIFEST_PENDING);
}

escupdate_result_t escupdate_manifest_encode_committed(
    const escupdate_manifest_t *manifest, uint8_t *raw, uint16_t capacity)
{
    return escupdate_manifest_encode(manifest, raw, capacity,
                                     ESCUPDATE_MANIFEST_COMMIT);
}
