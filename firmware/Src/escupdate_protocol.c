/*
 * escupdate_protocol.c
 *
 * Pure update-session state and manifest serialization.  See the header for
 * the byte layout and the field meaning of each kind.  This file performs no
 * I/O and touches no CPU register, so the host tests exercise the same code
 * the loader runs.
 */

#include "escupdate_protocol.h"

static uint8_t escupdate_uid_matches(const uint8_t *left,
                                     const uint8_t *right)
{
    uint8_t index;

    for (index = 0u; index < 7u; index++) {
        if (left[index] != right[index]) {
            return 0u;
        }
    }
    return 1u;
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
                                const uint8_t *data,
                                uint16_t length)
{
    uint16_t index;
    uint8_t bit;

    for (index = 0u; index < length; index++) {
        crc ^= (uint32_t)data[index];
        for (bit = 0u; bit < 8u; bit++) {
            if ((crc & 1ul) != 0ul) {
                crc = (crc >> 1) ^ ESCUPDATE_CRC32_POLY;
            } else {
                crc = crc >> 1;
            }
        }
    }
    return crc;
}

uint32_t escupdate_crc32(const uint8_t *data, uint16_t length)
{
    return escupdate_crc32_update(ESCUPDATE_CRC32_INIT, data, length)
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
        if (msg->length < 1u || msg->length > ESCUPDATE_MAX_IMAGE_BYTES) {
            return ESCUPDATE_ERR_LENGTH;
        }
        state->state = ESCUPDATE_STATE_ERASING;
        state->image_length = msg->length;
        state->image_crc32 = msg->offset;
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
            /* Re-issue the same write authorization; a different chunk must
             * wait for mark_written() or an abort. */
            if (msg->sequence == state->next_sequence
                && msg->offset == state->next_offset
                && msg->length == state->pending_length) {
                *action = ESCUPDATE_ACTION_WRITE_CHUNK;
                return ESCUPDATE_OK;
            }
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

escupdate_result_t escupdate_manifest_decode(const uint8_t *raw,
                                             uint16_t len,
                                             escupdate_manifest_t *manifest)
{
    escupdate_manifest_t decoded;

    if (len != ESCUPDATE_MANIFEST_LEN) {
        return ESCUPDATE_ERR_MANIFEST;
    }
    decoded.magic = escupdate_read_le32(&raw[0]);
    decoded.abi = escupdate_read_le16(&raw[4]);
    decoded.image_length = escupdate_read_le16(&raw[6]);
    decoded.crc32 = escupdate_read_le32(&raw[8]);
    decoded.generation = escupdate_read_le16(&raw[12]);

    if (decoded.magic != ESCUPDATE_MANIFEST_MAGIC) {
        return ESCUPDATE_ERR_MANIFEST;
    }
    if (decoded.abi != ESCUPDATE_MANIFEST_ABI) {
        return ESCUPDATE_ERR_MANIFEST;
    }
    if (decoded.image_length < 1u
        || decoded.image_length > ESCUPDATE_MAX_IMAGE_BYTES) {
        return ESCUPDATE_ERR_MANIFEST;
    }
    if (escupdate_read_le16(&raw[14]) != ESCUPDATE_MANIFEST_COMMIT) {
        return ESCUPDATE_ERR_MANIFEST;
    }
    *manifest = decoded;
    return ESCUPDATE_OK;
}

static escupdate_result_t escupdate_manifest_encode(
    const escupdate_manifest_t *manifest,
    uint8_t *raw,
    uint16_t capacity,
    uint16_t commit)
{
    if (capacity < ESCUPDATE_MANIFEST_LEN) {
        return ESCUPDATE_ERR_CAPACITY;
    }
    if (manifest->magic != ESCUPDATE_MANIFEST_MAGIC
        || manifest->abi != ESCUPDATE_MANIFEST_ABI
        || manifest->image_length < 1u
        || manifest->image_length > ESCUPDATE_MAX_IMAGE_BYTES) {
        return ESCUPDATE_ERR_MANIFEST;
    }

    escupdate_write_le32(&raw[0], manifest->magic);
    escupdate_write_le16(&raw[4], manifest->abi);
    escupdate_write_le16(&raw[6], manifest->image_length);
    escupdate_write_le32(&raw[8], manifest->crc32);
    escupdate_write_le16(&raw[12], manifest->generation);
    escupdate_write_le16(&raw[14], commit);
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
