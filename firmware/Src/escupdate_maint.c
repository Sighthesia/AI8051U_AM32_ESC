/*
 * escupdate_maint.c
 *
 * Pure maintenance-mode gate.  See escupdate_maint.h for the fail-closed
 * policy, the callback durability contract and the compact-CTRL limitation.
 * This file performs no I/O and touches no CPU register; the caller injects
 * every flash operation and the output-safety confirmation.
 */

#include "escupdate_maint.h"

static uint8_t escupdate_maint_uid_valid(const uint8_t uid[7])
{
    uint8_t index;
    uint8_t any;

    any = 0u;
    for (index = 0u; index < 7u; index++) {
        any = (uint8_t)(any | uid[index]);
    }
    return (uint8_t)(any != 0u ? 1u : 0u);
}

static uint8_t escupdate_maint_node_valid(uint8_t node)
{
    return (uint8_t)(node >= 1u && node <= 6u);
}

static uint8_t escupdate_maint_identity_valid(const uint8_t uid[7],
                                              uint8_t node)
{
    return (uint8_t)(escupdate_maint_uid_valid(uid) != 0u
                     && escupdate_maint_node_valid(node) != 0u);
}

/* Task 2 result -> gate result.  ERR_OPERATION is gate-only. */
static escupdate_maint_result_t escupdate_maint_map_result(
    escupdate_result_t result)
{
    switch (result) {
    case ESCUPDATE_OK:
        return ESCUPDATE_MAINT_OK;
    case ESCUPDATE_ERR_KIND:
        return ESCUPDATE_MAINT_ERR_KIND;
    case ESCUPDATE_ERR_NODE:
        return ESCUPDATE_MAINT_ERR_NODE;
    case ESCUPDATE_ERR_STATE:
        return ESCUPDATE_MAINT_ERR_STATE;
    case ESCUPDATE_ERR_UID:
        return ESCUPDATE_MAINT_ERR_UID;
    case ESCUPDATE_ERR_NONCE:
        return ESCUPDATE_MAINT_ERR_NONCE;
    case ESCUPDATE_ERR_TOKEN:
        return ESCUPDATE_MAINT_ERR_TOKEN;
    case ESCUPDATE_ERR_SEQUENCE:
        return ESCUPDATE_MAINT_ERR_SEQUENCE;
    case ESCUPDATE_ERR_OFFSET:
        return ESCUPDATE_MAINT_ERR_OFFSET;
    case ESCUPDATE_ERR_LENGTH:
        return ESCUPDATE_MAINT_ERR_LENGTH;
    case ESCUPDATE_ERR_RANGE:
        return ESCUPDATE_MAINT_ERR_RANGE;
    case ESCUPDATE_ERR_CRC:
        return ESCUPDATE_MAINT_ERR_CRC;
    case ESCUPDATE_ERR_MANIFEST:
        return ESCUPDATE_MAINT_ERR_MANIFEST;
    case ESCUPDATE_ERR_DECLARATION:
        return ESCUPDATE_MAINT_ERR_DECLARATION;
    case ESCUPDATE_ERR_CAPACITY:
        return ESCUPDATE_MAINT_ERR_STATE;
    }
    return ESCUPDATE_MAINT_ERR_STATE;
}

static void escupdate_maint_lock_down(escupdate_maint_t *gate)
{
    gate->verify_pending = 0u;
    escupdate_session_abort(&gate->session);
    gate->handshake = 0u;
    gate->mode = ESCUPDATE_MAINT_LOCKED;
}

/* Bench diagnostic: which guard refused the last maintenance request.  The
 * wire only carries a coarse ERR_STATE, and "the gate is latched" and "the
 * declaration is wrong" need completely different follow-up. */
unsigned char escupdate_maint_last_reject;

static uint8_t escupdate_maint_update_allowed(const escupdate_maint_t *gate)
{
    if (gate->mode != ESCUPDATE_MAINT_LOCKED) {
        return 0u;
    }
    return (uint8_t)(gate->handshake != 0u ? 1u : 0u);
}

static void escupdate_maint_clear_ops(escupdate_maint_t *gate)
{
    gate->ops.context = 0;
    gate->ops.safe_outputs = 0;
    gate->ops.erase_app = 0;
    gate->ops.write_chunk = 0;
    gate->ops.verify_app = 0;
    gate->ops.commit_manifest = 0;
    gate->ops.confirm_run = 0;
}

void escupdate_maint_init(escupdate_maint_t *gate,
                          const uint8_t local_uid[7],
                          uint8_t local_node,
                          const escupdate_maint_ops_t *ops)
{
    uint8_t uid[7];
    uint8_t index;

    if (gate == 0) {
        return;
    }
    if (local_uid == 0) {
        for (index = 0u; index < 7u; index++) {
            uid[index] = 0u;
        }
    } else {
        for (index = 0u; index < 7u; index++) {
            uid[index] = local_uid[index];
        }
    }

    escupdate_session_init(&gate->session, uid, local_node);
    gate->identity_ok = escupdate_maint_identity_valid(uid, local_node);
    gate->mode = ESCUPDATE_MAINT_LOCKED;
    gate->handshake = 0u;

    if (ops == 0) {
        escupdate_maint_clear_ops(gate);
    } else {
        gate->ops.context = ops->context;
        gate->ops.safe_outputs = ops->safe_outputs;
        gate->ops.erase_app = ops->erase_app;
        gate->ops.write_chunk = ops->write_chunk;
        gate->ops.verify_app = ops->verify_app;
        gate->ops.commit_manifest = ops->commit_manifest;
        gate->ops.confirm_run = ops->confirm_run;
    }
}

void escupdate_maint_reset(escupdate_maint_t *gate)
{
    uint8_t uid[7];
    uint8_t index;
    uint8_t node;

    if (gate == 0) {
        return;
    }
    for (index = 0u; index < 7u; index++) {
        uid[index] = gate->session.local_uid[index];
    }
    node = gate->session.local_node;

    escupdate_session_init(&gate->session, uid, node);
    gate->identity_ok = escupdate_maint_identity_valid(uid, node);
    gate->mode = ESCUPDATE_MAINT_LOCKED;
    gate->handshake = 0u;
}

escupdate_maint_mode_t escupdate_maint_mode(const escupdate_maint_t *gate)
{
    if (gate == 0) {
        return ESCUPDATE_MAINT_LOCKED;
    }
    return gate->mode;
}

const escupdate_session_t *escupdate_maint_session(
    const escupdate_maint_t *gate)
{
    if (gate == 0) {
        return 0;
    }
    return &gate->session;
}

uint8_t escupdate_maint_normal_allowed(const escupdate_maint_t *gate)
{
    if (gate == 0) {
        return 0u;
    }
    return (uint8_t)(gate->mode == ESCUPDATE_MAINT_NORMAL ? 1u : 0u);
}

uint8_t escupdate_maint_telemetry_allowed(const escupdate_maint_t *gate)
{
    return escupdate_maint_normal_allowed(gate);
}

uint8_t escupdate_maint_force_zero(const escupdate_maint_t *gate)
{
    if (gate == 0) {
        return 1u;
    }
    return (uint8_t)(gate->mode == ESCUPDATE_MAINT_LOCKED ? 1u : 0u);
}

escupdate_maint_result_t escupdate_maint_hello(escupdate_maint_t *gate,
                                               uint8_t node,
                                               const uint8_t uid[7])
{
    if (gate == 0 || uid == 0) {
        return ESCUPDATE_MAINT_ERR_STATE;
    }
    if (gate->identity_ok == 0u) {
        return ESCUPDATE_MAINT_ERR_UID;
    }
    if (node != gate->session.local_node) {
        return ESCUPDATE_MAINT_ERR_NODE;
    }
    if (escupdate_maint_uid_valid(uid) == 0u) {
        return ESCUPDATE_MAINT_ERR_UID;
    }
    if (escupdate_uid_matches(uid, gate->session.local_uid) == 0u) {
        return ESCUPDATE_MAINT_ERR_UID;
    }
    return ESCUPDATE_MAINT_OK;
}

static escupdate_maint_result_t escupdate_maint_accept_lock(
    escupdate_maint_t *gate, const escupdate_message_t *msg)
{
    escupdate_action_t action;
    escupdate_result_t result;

    /*
     * LOCK is a barrier and always wins.  The Task 2 API handles the normal
     * UNLOCKED -> LOCKED transition and the exact Node check; an already
     * locked or active session is forced back to LOCKED here so a repeated or
     * late LOCK cannot leave update state alive.
     */
    result = escupdate_session_accept(&gate->session, msg, 0u, &action);
    if (result == ESCUPDATE_ERR_STATE) {
        escupdate_session_abort(&gate->session);
    } else if (result != ESCUPDATE_OK) {
        return escupdate_maint_map_result(result);
    }

    gate->mode = ESCUPDATE_MAINT_LOCKED;
    gate->handshake = 0u;

    /*
     * Acknowledge LOCK only after the caller confirmed that every output is
     * zero, the motor is disarmed and commutation is stopped.  The gate is
     * already LOCKED if this fails, so the failure keeps normal control off.
     */
    if (gate->ops.safe_outputs == 0) {
        return ESCUPDATE_MAINT_ERR_OPERATION;
    }
    if (gate->ops.safe_outputs(gate->ops.context)
        != ESCUPDATE_MAINT_IO_DURABLE) {
        return ESCUPDATE_MAINT_ERR_OPERATION;
    }
    return ESCUPDATE_MAINT_OK;
}

/*
 * One page of the application erase, shared by the ERASE request itself and by
 * every later poll.  A failed page locks the gate down, so no further page is
 * erased and every later request is refused with ERR_STATE.  *done is set to 1
 * only by the page that completes the window.
 */
static escupdate_maint_result_t escupdate_maint_erase_slice(
    escupdate_maint_t *gate, uint8_t *done)
{
    escupdate_result_t result;
    uint8_t finished;

    if (done != 0) {
        *done = 0u;
    }
    if (gate->ops.erase_app == 0) {
        escupdate_maint_lock_down(gate);
        return ESCUPDATE_MAINT_ERR_OPERATION;
    }
    finished = 0u;
    if (gate->ops.erase_app(gate->ops.context,
                            gate->session.image_length,
                            gate->session.image_crc32,
                            gate->session.target_origin,
                            gate->session.image_abi, &finished)
        != ESCUPDATE_MAINT_IO_DURABLE) {
        escupdate_maint_lock_down(gate);
        return ESCUPDATE_MAINT_ERR_OPERATION;
    }
    if (finished == 0u) {
        return ESCUPDATE_MAINT_OK;
    }
    result = escupdate_session_mark_erased(&gate->session);
    if (result != ESCUPDATE_OK) {
        escupdate_maint_lock_down(gate);
        return ESCUPDATE_MAINT_ERR_STATE;
    }
    if (done != 0) {
        *done = 1u;
    }
    return ESCUPDATE_MAINT_OK;
}

/* The whole-image read, the CRC comparison and the manifest commit.  Split out
 * of the VERIFY case so the request is answered before any of it runs; the
 * answer that matters is sent from escupdate_maint_verify_step(). */
static escupdate_maint_result_t escupdate_maint_do_verify(
    escupdate_maint_t *gate)
{
    escupdate_result_t result;
    uint32_t actual_crc32;

    actual_crc32 = 0ul;
    if (gate->ops.verify_app(gate->ops.context,
                             gate->session.image_length,
                             &actual_crc32)
        != ESCUPDATE_MAINT_IO_DURABLE) {
        escupdate_maint_lock_down(gate);
        return ESCUPDATE_MAINT_ERR_OPERATION;
    }
    result = escupdate_session_mark_verified(&gate->session, actual_crc32);
    if (result == ESCUPDATE_ERR_CRC) {
        escupdate_maint_lock_down(gate);
        return ESCUPDATE_MAINT_ERR_CRC;
    }
    if (result != ESCUPDATE_OK) {
        escupdate_maint_lock_down(gate);
        return ESCUPDATE_MAINT_ERR_STATE;
    }

    /*
     * VERIFIED is the terminal VERIFY status on the wire, so it is withheld
     * until the committed manifest has been written and decoded back.  A CRC
     * match alone never returns OK.
     */
    if (gate->ops.commit_manifest == 0) {
        escupdate_maint_lock_down(gate);
        return ESCUPDATE_MAINT_ERR_MANIFEST;
    }
    if (gate->ops.commit_manifest(gate->ops.context,
                                  gate->session.image_length,
                                  gate->session.image_crc32,
                                  gate->session.target_origin,
                                  gate->session.image_abi)
        != ESCUPDATE_MAINT_IO_DURABLE) {
        escupdate_maint_lock_down(gate);
        return ESCUPDATE_MAINT_ERR_MANIFEST;
    }
    result = escupdate_session_mark_committed(&gate->session);
    if (result != ESCUPDATE_OK) {
        escupdate_maint_lock_down(gate);
        return ESCUPDATE_MAINT_ERR_STATE;
    }
    return ESCUPDATE_MAINT_OK;
}

static escupdate_maint_result_t escupdate_maint_accept_erase(
    escupdate_maint_t *gate, const escupdate_message_t *msg)
{
    escupdate_action_t action;
    escupdate_result_t result;
    uint8_t done;

    /*
     * The declaration is checked before the session accepts ERASE.  That call
     * is what moves ACTIVE -> ERASING, so a refusal here leaves the session
     * unchanged and a corrected ERASE can still be admitted.  No durable
     * callback has run at this point.
     */
    result = escupdate_declaration_check(msg->length, msg->target_origin,
                                         msg->image_abi);
    if (result != ESCUPDATE_OK) {
        escupdate_maint_last_reject = 2u;
        return escupdate_maint_map_result(result);
    }

    result = escupdate_session_accept(&gate->session, msg, 0u, &action);
    if (result != ESCUPDATE_OK) {
        escupdate_maint_last_reject = 3u;
        return escupdate_maint_map_result(result);
    }
    if (action != ESCUPDATE_ACTION_ERASE_APP) {
        escupdate_maint_last_reject = 4u;
        escupdate_maint_lock_down(gate);
        return ESCUPDATE_MAINT_ERR_STATE;
    }
    escupdate_maint_last_reject = 0u;
    /* One page per call: the answer to this ERASE reports the first page and
     * the session stays in ERASING until escupdate_maint_erase_step() has
     * erased the rest, so no DATA is authorized against a half-erased window. */
    return escupdate_maint_erase_slice(gate, &done);
}

uint8_t escupdate_maint_verifying(const escupdate_maint_t *gate)
{
    if (gate == 0) {
        return 0u;
    }
    return gate->verify_pending;
}

escupdate_maint_result_t escupdate_maint_verify_step(escupdate_maint_t *gate)
{
    if (gate == 0 || gate->verify_pending == 0u) {
        return ESCUPDATE_MAINT_ERR_STATE;
    }
    gate->verify_pending = 0u;
    return escupdate_maint_do_verify(gate);
}

uint8_t escupdate_maint_erasing(const escupdate_maint_t *gate)
{
    if (gate == 0) {
        return 0u;
    }
    return (uint8_t)(gate->session.state == ESCUPDATE_STATE_ERASING ? 1u : 0u);
}

escupdate_maint_result_t escupdate_maint_erase_step(escupdate_maint_t *gate,
                                                    uint8_t *done)
{
    if (done != 0) {
        *done = 0u;
    }
    if (gate == 0 || gate->session.state != ESCUPDATE_STATE_ERASING) {
        return ESCUPDATE_MAINT_ERR_STATE;
    }
    return escupdate_maint_erase_slice(gate, done);
}

static escupdate_maint_result_t escupdate_maint_accept_data(
    escupdate_maint_t *gate, const escupdate_message_t *msg,
    const uint8_t *chunk, uint8_t chunk_len)
{
    escupdate_action_t action;
    escupdate_result_t result;

    /* The semantic message has no bytes, so the pointer and length must agree
     * before the session authorizes the write. */
    if (chunk == 0 || chunk_len == 0u || chunk_len > ESCUPDATE_MAX_CHUNK_BYTES
        || (uint16_t)chunk_len != msg->length) {
        return ESCUPDATE_MAINT_ERR_LENGTH;
    }

    result = escupdate_session_accept(&gate->session, msg, 0u, &action);
    if (result != ESCUPDATE_OK) {
        return escupdate_maint_map_result(result);
    }
    if (action != ESCUPDATE_ACTION_WRITE_CHUNK) {
        escupdate_maint_lock_down(gate);
        return ESCUPDATE_MAINT_ERR_STATE;
    }
    if (gate->ops.write_chunk == 0) {
        escupdate_maint_lock_down(gate);
        return ESCUPDATE_MAINT_ERR_OPERATION;
    }
    if (gate->ops.write_chunk(gate->ops.context, msg->offset, chunk,
                              msg->length) != ESCUPDATE_MAINT_IO_DURABLE) {
        escupdate_maint_lock_down(gate);
        return ESCUPDATE_MAINT_ERR_OPERATION;
    }
    result = escupdate_session_mark_written(&gate->session);
    if (result != ESCUPDATE_OK) {
        escupdate_maint_lock_down(gate);
        return ESCUPDATE_MAINT_ERR_STATE;
    }
    return ESCUPDATE_MAINT_OK;
}

escupdate_maint_result_t escupdate_maint_accept(
    escupdate_maint_t *gate,
    const escupdate_message_t *msg,
    const uint8_t *chunk,
    uint8_t chunk_len,
    uint16_t issued_token)
{
    escupdate_action_t action;
    escupdate_result_t result;

    if (gate == 0 || msg == 0) {
        return ESCUPDATE_MAINT_ERR_STATE;
    }
    if (gate->identity_ok == 0u) {
        return ESCUPDATE_MAINT_ERR_UID;
    }

    switch (msg->kind) {
    case ESCUPDATE_KIND_LOCK:
        if (chunk_len != 0u) {
            return ESCUPDATE_MAINT_ERR_LENGTH;
        }
        return escupdate_maint_accept_lock(gate, msg);

    case ESCUPDATE_KIND_ENTER:
        if (gate->mode != ESCUPDATE_MAINT_LOCKED) {
            return ESCUPDATE_MAINT_ERR_STATE;
        }
        if (chunk_len != 0u) {
            return ESCUPDATE_MAINT_ERR_LENGTH;
        }
        result = escupdate_session_accept(&gate->session, msg, issued_token,
                                          &action);
        if (result != ESCUPDATE_OK) {
            return escupdate_maint_map_result(result);
        }
        if (action != ESCUPDATE_ACTION_ENTERED) {
            return ESCUPDATE_MAINT_ERR_STATE;
        }
        gate->handshake = 1u;
        return ESCUPDATE_MAINT_OK;

    case ESCUPDATE_KIND_ERASE_APP:
        if (escupdate_maint_update_allowed(gate) == 0u) {
            escupdate_maint_last_reject = 1u;
            return ESCUPDATE_MAINT_ERR_STATE;
        }
        if (chunk_len != 0u) {
            return ESCUPDATE_MAINT_ERR_LENGTH;
        }
        return escupdate_maint_accept_erase(gate, msg);

    case ESCUPDATE_KIND_DATA:
        if (escupdate_maint_update_allowed(gate) == 0u) {
            return ESCUPDATE_MAINT_ERR_STATE;
        }
        return escupdate_maint_accept_data(gate, msg, chunk, chunk_len);

    case ESCUPDATE_KIND_VERIFY:
        if (escupdate_maint_update_allowed(gate) == 0u) {
            return ESCUPDATE_MAINT_ERR_STATE;
        }
        if (chunk_len != 0u) {
            return ESCUPDATE_MAINT_ERR_LENGTH;
        }
        result = escupdate_session_accept(&gate->session, msg, 0u, &action);
        if (result != ESCUPDATE_OK) {
            return escupdate_maint_map_result(result);
        }
        if (action != ESCUPDATE_ACTION_VERIFY) {
            escupdate_maint_lock_down(gate);
            return ESCUPDATE_MAINT_ERR_STATE;
        }
        if (gate->ops.verify_app == 0) {
            escupdate_maint_lock_down(gate);
            return ESCUPDATE_MAINT_ERR_OPERATION;
        }
        /* Commit is part of VERIFY's contract: a CRC match alone never becomes
         * VERIFIED, so a missing callback is refused here, before the request is
         * acknowledged, rather than after the image was read. */
        if (gate->ops.commit_manifest == 0) {
            escupdate_maint_lock_down(gate);
            return ESCUPDATE_MAINT_ERR_MANIFEST;
        }
        /* Answer now, work from the poll loop: reading the whole image and
         * committing the manifest takes far longer than the flight
         * controller's answer window, and a silent window is indistinguishable
         * from a node that dropped off the bus. */
        gate->verify_pending = 1u;
        return ESCUPDATE_MAINT_OK;

    case ESCUPDATE_KIND_RUN:
        if (escupdate_maint_update_allowed(gate) == 0u) {
            return ESCUPDATE_MAINT_ERR_STATE;
        }
        if (chunk_len != 0u) {
            return ESCUPDATE_MAINT_ERR_LENGTH;
        }
        result = escupdate_session_accept(&gate->session, msg, 0u, &action);
        if (result != ESCUPDATE_OK) {
            return escupdate_maint_map_result(result);
        }
        if (action != ESCUPDATE_ACTION_RUN) {
            escupdate_maint_lock_down(gate);
            return ESCUPDATE_MAINT_ERR_STATE;
        }
        if (gate->ops.confirm_run == 0) {
            escupdate_maint_lock_down(gate);
            return ESCUPDATE_MAINT_ERR_MANIFEST;
        }
        if (gate->ops.confirm_run(gate->ops.context)
            != ESCUPDATE_MAINT_IO_DURABLE) {
            escupdate_maint_lock_down(gate);
            return ESCUPDATE_MAINT_ERR_MANIFEST;
        }
        return ESCUPDATE_MAINT_OK;

    case ESCUPDATE_KIND_ABORT:
        if (gate->mode != ESCUPDATE_MAINT_LOCKED) {
            return ESCUPDATE_MAINT_ERR_STATE;
        }
        if (chunk_len != 0u) {
            return ESCUPDATE_MAINT_ERR_LENGTH;
        }
        result = escupdate_session_accept(&gate->session, msg, 0u, &action);
        if (result != ESCUPDATE_OK) {
            return escupdate_maint_map_result(result);
        }
        if (action != ESCUPDATE_ACTION_ABORTED) {
            return ESCUPDATE_MAINT_ERR_STATE;
        }
        gate->handshake = 0u;
        gate->mode = ESCUPDATE_MAINT_LOCKED;
        return ESCUPDATE_MAINT_OK;

    default:
        return ESCUPDATE_MAINT_ERR_KIND;
    }
}

escupdate_maint_result_t escupdate_maint_exit(escupdate_maint_t *gate,
                                              uint8_t node)
{
    if (gate == 0) {
        return ESCUPDATE_MAINT_ERR_STATE;
    }
    if (gate->identity_ok == 0u) {
        return ESCUPDATE_MAINT_ERR_UID;
    }
    if (node != gate->session.local_node) {
        return ESCUPDATE_MAINT_ERR_NODE;
    }
    if (gate->mode != ESCUPDATE_MAINT_LOCKED) {
        return ESCUPDATE_MAINT_ERR_STATE;
    }
    if (gate->handshake == 0u) {
        return ESCUPDATE_MAINT_ERR_STATE;
    }
    /* EXIT is not an ABORT shortcut: no erase/write/verify may be in flight. */
    if (gate->session.state != ESCUPDATE_STATE_ACTIVE) {
        return ESCUPDATE_MAINT_ERR_STATE;
    }
    if (gate->ops.safe_outputs == 0) {
        return ESCUPDATE_MAINT_ERR_STATE;
    }
    if (gate->ops.safe_outputs(gate->ops.context)
        != ESCUPDATE_MAINT_IO_DURABLE) {
        return ESCUPDATE_MAINT_ERR_STATE;
    }

    escupdate_session_abort(&gate->session);
    gate->handshake = 0u;
    gate->mode = ESCUPDATE_MAINT_NORMAL;
    return ESCUPDATE_MAINT_OK;
}

escupdate_maint_result_t escupdate_maint_link_lost(escupdate_maint_t *gate)
{
    if (gate == 0) {
        return ESCUPDATE_MAINT_ERR_STATE;
    }
    if (gate->mode == ESCUPDATE_MAINT_NORMAL) {
        /* Normal CTRL timeout recovery belongs to the existing ESC Bus path. */
        return ESCUPDATE_MAINT_OK;
    }
    escupdate_session_abort(&gate->session);
    gate->handshake = 0u;
    gate->mode = ESCUPDATE_MAINT_LOCKED;
    return ESCUPDATE_MAINT_OK;
}
