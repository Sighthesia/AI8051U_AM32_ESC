/*
 * bootapp_runtime_maint.c
 *
 * LOCK / HELLO / ENTER / ABORT handling for the running AM32 application.
 * See bootapp_runtime_maint.h for the boundary, the fail-closed rules and the
 * wire rules this module inherits.
 *
 * Nothing here touches a register: the safe-output confirmation, the frame
 * transport and the mailbox-plus-reset hand-off are injected callbacks.  That
 * is what lets the strict host tests drive the exact decision logic with real
 * escbus frame bytes, including the case where the hand-off is requested.
 */

#include "bootapp_runtime_maint.h"

/* ---- Identity helpers ---- */

static uint8_t bootapp_runtime_maint_uid_zero(const uint8_t *uid)
{
    uint8_t index;

    for (index = 0u; index < 7u; index++) {
        if (uid[index] != 0u) {
            return 0u;
        }
    }
    return 1u;
}

static uint8_t bootapp_runtime_maint_uid_matches(const uint8_t *left,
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

/* 1 only after the injected callback forced and confirmed a zero/disarmed
 * output state.  An absent callback fails closed. */
static uint8_t bootapp_runtime_maint_outputs_safe(
    const bootapp_runtime_maint_t *maint)
{
    if (maint->ops.confirm_safe_outputs == 0) {
        return 0u;
    }
    if (maint->ops.confirm_safe_outputs(maint->ops.context) == 0u) {
        return 0u;
    }
    return 1u;
}

/* ---- Frame construction ---- */

/*
 * Build one ESC Bus frame: sync, TYPE with the version bits, the packed
 * src/dst node byte, SEQ, LEN, payload, then CRC-16 over the header and
 * payload.  Returns 0 for a payload longer than the protocol maximum, which
 * cannot be framed.
 */
static uint8_t bootapp_runtime_maint_build_frame(uint8_t *out, uint8_t type,
                                                 uint8_t src, uint8_t dst,
                                                 uint8_t seq,
                                                 const uint8_t *payload,
                                                 uint8_t len)
{
    uint16_t crc;
    uint8_t index;

    if (out == 0 || payload == 0) {
        return 0u;
    }
    if (len > ESCBUS_MAX_PAYLOAD) {
        return 0u;
    }

    out[0] = ESCBUS_SYNC0;
    out[1] = ESCBUS_SYNC1;
    out[2] = (uint8_t)((uint8_t)(type & 0x3Fu)
                       | (uint8_t)(ESCBUS_VERSION << ESCBUS_VERSION_SHIFT));
    out[3] = (uint8_t)((uint8_t)(src << 4) | (uint8_t)(dst & 0x0Fu));
    out[4] = seq;
    out[5] = len;
    for (index = 0u; index < len; index++) {
        out[ESCBUS_HEADER_LEN + index] = payload[index];
    }

    /* The CRC covers TYPE/node/SEQ/LEN and the payload, never the sync bytes;
     * this is the span escbus_finish() recomputes on receive. */
    crc = escbus_crc16(&out[2], (uint8_t)(len + 4u));
    out[ESCBUS_HEADER_LEN + len] = (uint8_t)(crc >> 8);
    out[(uint8_t)(ESCBUS_HEADER_LEN + len) + 1u] = (uint8_t)(crc & 0xFFu);
    return 1u;
}

/* ---- ACK path ---- */

static bootapp_runtime_maint_result_t bootapp_runtime_maint_send_ack(
    bootapp_runtime_maint_t *maint, const escbus_frame_t *frame,
    uint8_t request, uint8_t status, uint16_t token, const uint8_t *uid)
{
    escbus_maint_ack_t ack;
    uint8_t payload[ESCBUS_MAINT_ACK_LEN];
    uint8_t index;

    if (maint->ops.tx_frame == 0) {
        return BOOTAPP_RUNTIME_MAINT_ACK_FAILED;
    }

    ack.request = request;
    ack.status = status;
    ack.node = maint->local_node;
    ack.request_seq = frame->seq;
    ack.series = 0u;
    ack.token = token;
    for (index = 0u; index < 7u; index++) {
        ack.uid[index] = (uid != 0) ? uid[index] : 0u;
    }

    /* The encoder refuses a field combination the contract forbids (a UID
     * outside a successful HELLO/ENTER, a token on LOCK/ABORT, a missing token
     * on a successful ENTER), so a contract violation cannot reach the wire. */
    if (escbus_maint_encode_ack(&ack, payload, ESCBUS_MAINT_ACK_LEN) == 0u) {
        return BOOTAPP_RUNTIME_MAINT_ACK_FAILED;
    }
    if (bootapp_runtime_maint_build_frame(
            maint->reply, ESCBUS_TYPE_MAINT_ACK, maint->local_node,
            ESCBUS_ADDR_FC, maint->reply_seq, payload,
            (uint8_t)ESCBUS_MAINT_ACK_LEN) == 0u) {
        return BOOTAPP_RUNTIME_MAINT_ACK_FAILED;
    }
    maint->reply_seq++;

    if (maint->ops.tx_frame(maint->ops.context, maint->reply,
                            (uint8_t)BOOTAPP_RUNTIME_MAINT_FRAME_LEN) == 0u) {
        return BOOTAPP_RUNTIME_MAINT_ACK_FAILED;
    }
    return BOOTAPP_RUNTIME_MAINT_ACK_SENT;
}

/* ---- Per-request handlers ---- */

static bootapp_runtime_maint_result_t bootapp_runtime_maint_lock(
    bootapp_runtime_maint_t *maint, const escbus_frame_t *frame)
{
    uint8_t node;

    if (escbus_maint_decode_lock(frame->payload, frame->len, &node) == 0u) {
        return BOOTAPP_RUNTIME_MAINT_IGNORED;
    }
    if (node != maint->local_node) {
        return bootapp_runtime_maint_send_ack(
            maint, frame, ESCBUS_TYPE_MAINT_LOCK, ESCBUS_MAINT_ERR_NODE, 0u, 0);
    }

    /* Latch first, confirm second: once maintenance owns the node, a failed
     * confirmation must not hand the outputs back to the throttle path.  Only
     * a confirmed safe state produces ACCEPTED. */
    maint->locked = 1u;
    if (bootapp_runtime_maint_outputs_safe(maint) == 0u) {
        return bootapp_runtime_maint_send_ack(
            maint, frame, ESCBUS_TYPE_MAINT_LOCK, ESCBUS_MAINT_ERR_STATE, 0u,
            0);
    }
    return bootapp_runtime_maint_send_ack(
        maint, frame, ESCBUS_TYPE_MAINT_LOCK, ESCBUS_MAINT_STATUS_ACCEPTED, 0u,
        0);
}

static bootapp_runtime_maint_result_t bootapp_runtime_maint_hello(
    bootapp_runtime_maint_t *maint, const escbus_frame_t *frame)
{
    escbus_maint_hello_t hello;

    if (escbus_maint_decode_hello(frame->payload, frame->len, &hello) == 0u) {
        return BOOTAPP_RUNTIME_MAINT_IGNORED;
    }
    if (hello.node != maint->local_node) {
        return bootapp_runtime_maint_send_ack(
            maint, frame, ESCBUS_TYPE_MAINT_HELLO, ESCBUS_MAINT_ERR_NODE, 0u,
            0);
    }
    /* An all-zero local UID cannot identify this device, and an all-zero
     * request UID cannot identify any device: both are refused. */
    if (bootapp_runtime_maint_uid_zero(maint->local_uid) != 0u) {
        return bootapp_runtime_maint_send_ack(
            maint, frame, ESCBUS_TYPE_MAINT_HELLO, ESCBUS_MAINT_ERR_UID, 0u, 0);
    }
    if (bootapp_runtime_maint_uid_matches(hello.uid, maint->local_uid) == 0u) {
        return bootapp_runtime_maint_send_ack(
            maint, frame, ESCBUS_TYPE_MAINT_HELLO, ESCBUS_MAINT_ERR_UID, 0u, 0);
    }
    return bootapp_runtime_maint_send_ack(
        maint, frame, ESCBUS_TYPE_MAINT_HELLO, ESCBUS_MAINT_STATUS_ACCEPTED,
        0u, maint->local_uid);
}

static bootapp_runtime_maint_result_t bootapp_runtime_maint_enter(
    bootapp_runtime_maint_t *maint, const escbus_frame_t *frame)
{
    escbus_maint_enter_t request;

    if (escbus_maint_decode_enter(frame->payload, frame->len, &request) == 0u) {
        return BOOTAPP_RUNTIME_MAINT_IGNORED;
    }
    /* Order matters: the state rule is checked before the identity, so an
     * ENTER that arrives before LOCK cannot be used to probe the UID. */
    if (maint->locked == 0u) {
        return bootapp_runtime_maint_send_ack(
            maint, frame, ESCBUS_TYPE_MAINT_ENTER, ESCBUS_MAINT_ERR_STATE, 0u,
            0);
    }
    if (request.node != maint->local_node) {
        return bootapp_runtime_maint_send_ack(
            maint, frame, ESCBUS_TYPE_MAINT_ENTER, ESCBUS_MAINT_ERR_NODE, 0u,
            0);
    }
    if (bootapp_runtime_maint_uid_zero(maint->local_uid) != 0u) {
        return bootapp_runtime_maint_send_ack(
            maint, frame, ESCBUS_TYPE_MAINT_ENTER, ESCBUS_MAINT_ERR_UID, 0u, 0);
    }
    if (bootapp_runtime_maint_uid_matches(request.uid, maint->local_uid)
        == 0u) {
        return bootapp_runtime_maint_send_ack(
            maint, frame, ESCBUS_TYPE_MAINT_ENTER, ESCBUS_MAINT_ERR_UID, 0u, 0);
    }
    if (request.nonce == 0u) {
        return bootapp_runtime_maint_send_ack(
            maint, frame, ESCBUS_TYPE_MAINT_ENTER, ESCBUS_MAINT_ERR_NONCE, 0u,
            0);
    }
    if (bootapp_runtime_maint_outputs_safe(maint) == 0u) {
        return bootapp_runtime_maint_send_ack(
            maint, frame, ESCBUS_TYPE_MAINT_ENTER, ESCBUS_MAINT_ERR_STATE, 0u,
            0);
    }
    if (maint->ops.write_mailbox_and_reset == 0) {
        return bootapp_runtime_maint_send_ack(
            maint, frame, ESCBUS_TYPE_MAINT_ENTER, ESCBUS_MAINT_ERR_STATE, 0u,
            0);
    }

    /* No acknowledgement is encoded here: the bootloader that starts next owns
     * the session token and answers this same request SEQ. */
    maint->ops.write_mailbox_and_reset(maint->ops.context, maint->local_node,
                                       maint->local_uid, request.nonce,
                                       frame->seq);
    return BOOTAPP_RUNTIME_MAINT_ENTER_REQUESTED;
}

static bootapp_runtime_maint_result_t bootapp_runtime_maint_abort(
    bootapp_runtime_maint_t *maint, const escbus_frame_t *frame)
{
    if (escbus_maint_decode_empty(frame->payload, frame->len) == 0u) {
        return BOOTAPP_RUNTIME_MAINT_IGNORED;
    }
    /* ABORT never returns the node to normal control; it only re-forces the
     * safe state.  ACCEPTED is the only success status the contract defines
     * for ABORT -- there is no separate "aborted" wire code. */
    maint->locked = 1u;
    (void)bootapp_runtime_maint_outputs_safe(maint);
    return bootapp_runtime_maint_send_ack(
        maint, frame, ESCBUS_TYPE_MAINT_ABORT, ESCBUS_MAINT_STATUS_ACCEPTED,
        0u, 0);
}

/* ---- Lifecycle ---- */

void bootapp_runtime_maint_init(bootapp_runtime_maint_t *maint,
                                uint8_t local_node,
                                const uint8_t local_uid[7],
                                const bootapp_runtime_maint_ops_t *ops)
{
    uint8_t index;

    if (maint == 0) {
        return;
    }
    maint->ops.context = 0;
    maint->ops.confirm_safe_outputs = 0;
    maint->ops.tx_frame = 0;
    maint->ops.write_mailbox_and_reset = 0;
    if (ops != 0) {
        maint->ops = *ops;
    }
    for (index = 0u; index < 7u; index++) {
        maint->local_uid[index] = (local_uid != 0) ? local_uid[index] : 0u;
    }
    maint->local_node = local_node;
    maint->identity_ok = (uint8_t)(local_node >= ESCBUS_ADDR_FIRST_NODE
                                   && local_node <= ESCBUS_ADDR_LAST_NODE);
    maint->locked = 0u;
    maint->reply_seq = 0u;
    for (index = 0u; index < (uint8_t)BOOTAPP_RUNTIME_MAINT_FRAME_LEN;
         index++) {
        maint->reply[index] = 0u;
    }
}

void bootapp_runtime_maint_reset(bootapp_runtime_maint_t *maint)
{
    if (maint == 0) {
        return;
    }
    maint->locked = 0u;
    maint->reply_seq = 0u;
}

uint8_t bootapp_runtime_maint_is_locked(
    const bootapp_runtime_maint_t *maint)
{
    if (maint == 0) {
        /* A missing gate is not a reason to resume driving. */
        return 1u;
    }
    return maint->locked;
}

uint8_t bootapp_runtime_maint_normal_allowed(
    const bootapp_runtime_maint_t *maint)
{
    return (uint8_t)(bootapp_runtime_maint_is_locked(maint) == 0u ? 1u : 0u);
}

bootapp_runtime_maint_result_t bootapp_runtime_maint_handle(
    bootapp_runtime_maint_t *maint, const escbus_frame_t *frame)
{
    if (maint == 0 || frame == 0 || frame->payload == 0) {
        return BOOTAPP_RUNTIME_MAINT_IGNORED;
    }
    /* A node address outside 1..6 cannot be addressed and must not answer. */
    if (maint->identity_ok == 0u) {
        return BOOTAPP_RUNTIME_MAINT_IGNORED;
    }
    /* R30 bridges the two directions of the shared bus, so this node receives
     * its own ACKs.  An own-echo is dropped without a reply, and without an
     * error count, exactly like escbus_feed() drops it. */
    if (frame->src == maint->local_node) {
        return BOOTAPP_RUNTIME_MAINT_IGNORED;
    }
    /* Unicast MAINT request from the flight controller to this node.  A
     * broadcast, a node-to-node frame and a non-MAINT type all fail here. */
    if (escbus_maint_request_for_me(frame->type, frame->src, frame->dst,
                                    maint->local_node) == 0u) {
        return BOOTAPP_RUNTIME_MAINT_IGNORED;
    }

    switch (frame->type) {
    case ESCBUS_TYPE_MAINT_LOCK:
        return bootapp_runtime_maint_lock(maint, frame);
    case ESCBUS_TYPE_MAINT_HELLO:
        return bootapp_runtime_maint_hello(maint, frame);
    case ESCBUS_TYPE_MAINT_ENTER:
        return bootapp_runtime_maint_enter(maint, frame);
    case ESCBUS_TYPE_MAINT_ABORT:
        return bootapp_runtime_maint_abort(maint, frame);
    default:
        /* ERASE, DATA, VERIFY, RUN and EXIT are answered with a failure and
         * never reach a flash callback: this image contains no flashing code.
         * A well-formed request still gets its answer, so the flight
         * controller learns the node is in the wrong state instead of waiting
         * for a timeout. */
        return bootapp_runtime_maint_send_ack(maint, frame, frame->type,
                                              ESCBUS_MAINT_ERR_STATE, 0u, 0);
    }
}
