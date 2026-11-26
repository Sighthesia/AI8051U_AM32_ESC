/*
 * escupdate_maint_adapter.c
 *
 * Typed MAINT dispatch over the pure maintenance gate.  See the header for
 * the boundary, the default failing callbacks and the compact-format ban.
 * This translation unit performs no I/O and touches no MCU register.
 */

#include "escupdate_maint_adapter.h"
#include "escupdate_maint.h"

static escupdate_maint_t escupdateMaintAdapterGate;
static uint8_t escupdateMaintAdapterNode;
static uint8_t escupdateMaintAdapterUid[7];
static uint16_t escupdateMaintAdapterTokenCounter;
static uint8_t escupdateMaintAdapterReady;
/* Request SEQ of the ERASE whose staged erase is still running, so every
 * progress ACK answers that same request. */
static uint8_t escupdateMaintAdapterEraseSeq;
static uint8_t escupdateMaintAdapterVerifySeq;

/* ---- Small helpers ---- */

static void escupdateMaintAdapterClearAck(escbus_maint_ack_t *ack)
{
    uint8_t index;

    ack->request = 0u;
    ack->status = ESCBUS_MAINT_ERR_STATE;
    ack->node = 0u;
    ack->request_seq = 0u;
    ack->series = 0u;
    ack->token = 0u;
    for (index = 0u; index < 7u; index++) {
        ack->uid[index] = 0u;
    }
}

void escupdate_maint_adapter_clear_message(escupdate_message_t *msg)
{
    uint8_t index;

    msg->kind = ESCUPDATE_KIND_NONE;
    msg->node = 0u;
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

/*
 * A protocol token, not an authentication secret.  No hardware entropy is
 * available in this software-only profile; a real port should replace this
 * source.  The result is always nonzero because ENTER requires that.
 */
static uint16_t escupdateMaintAdapterNextToken(uint16_t nonce)
{
    uint16_t mixed;
    uint8_t index;

    mixed = (uint16_t)(nonce ^ 0xA55Au);
    mixed = (uint16_t)(mixed + (uint16_t)((uint16_t)escupdateMaintAdapterNode
                                          << 8));
    for (index = 0u; index < 7u; index++) {
        mixed = (uint16_t)((mixed << 1) | (mixed >> 15));
        mixed = (uint16_t)(mixed ^ escupdateMaintAdapterUid[index]);
    }
    mixed = (uint16_t)(mixed + escupdateMaintAdapterTokenCounter);
    escupdateMaintAdapterTokenCounter++;
    if (mixed == 0u) {
        mixed = 0x5A5Au;
    }
    return mixed;
}

/* Task 2 / gate result -> wire status for the request being answered. */
static uint8_t escupdateMaintAdapterStatus(escupdate_maint_result_t result,
                                           uint8_t request)
{
    switch (result) {
    case ESCUPDATE_MAINT_OK:
        if (request == ESCBUS_TYPE_MAINT_VERIFY) {
            return ESCBUS_MAINT_STATUS_VERIFIED;
        }
        if (request == ESCBUS_TYPE_MAINT_RUN) {
            return ESCBUS_MAINT_STATUS_COMMITTED;
        }
        return ESCBUS_MAINT_STATUS_ACCEPTED;
    case ESCUPDATE_MAINT_ERR_KIND:
        return ESCBUS_MAINT_ERR_KIND;
    case ESCUPDATE_MAINT_ERR_NODE:
        return ESCBUS_MAINT_ERR_NODE;
    case ESCUPDATE_MAINT_ERR_UID:
        return ESCBUS_MAINT_ERR_UID;
    case ESCUPDATE_MAINT_ERR_STATE:
        return ESCBUS_MAINT_ERR_STATE;
    case ESCUPDATE_MAINT_ERR_NONCE:
        return ESCBUS_MAINT_ERR_NONCE;
    case ESCUPDATE_MAINT_ERR_TOKEN:
        return ESCBUS_MAINT_ERR_TOKEN;
    case ESCUPDATE_MAINT_ERR_SEQUENCE:
        return ESCBUS_MAINT_ERR_SEQUENCE;
    case ESCUPDATE_MAINT_ERR_OFFSET:
        return ESCBUS_MAINT_ERR_OFFSET;
    case ESCUPDATE_MAINT_ERR_LENGTH:
        return ESCBUS_MAINT_ERR_LENGTH;
    case ESCUPDATE_MAINT_ERR_RANGE:
        return ESCBUS_MAINT_ERR_RANGE;
    case ESCUPDATE_MAINT_ERR_CRC:
        return ESCBUS_MAINT_ERR_CRC;
    case ESCUPDATE_MAINT_ERR_MANIFEST:
        return ESCBUS_MAINT_ERR_MANIFEST;
    case ESCUPDATE_MAINT_ERR_DECLARATION:
        return ESCBUS_MAINT_ERR_DECLARATION;
    case ESCUPDATE_MAINT_ERR_OPERATION:
        /* A durable callback was absent or failed.  That is not a state
         * violation, so it gets its own code: reporting it as ERR_STATE made
         * every refused ERASE look like a broken handshake. */
        return ESCBUS_MAINT_ERR_IO;
    }
    return ESCBUS_MAINT_ERR_STATE;
}

/* Echo the live session token for ERASE/DATA/VERIFY/RUN responses. */
static void escupdateMaintAdapterEchoToken(escbus_maint_ack_t *ack,
                                           uint8_t status)
{
    const escupdate_session_t *session;

    if (status == ESCBUS_MAINT_ERR_TOKEN) {
        ack->token = 0u;
        return;
    }
    session = escupdate_maint_session(&escupdateMaintAdapterGate);
    if (session == 0) {
        ack->token = 0u;
        return;
    }
    ack->token = session->token;
}

/* ---- Lifecycle ---- */

void escupdate_maint_adapter_init(uint8_t local_node,
                                  const uint8_t local_uid[7],
                                  const escupdate_maint_ops_t *ops)
{
    uint8_t index;

    escupdateMaintAdapterNode = local_node;
    if (local_uid == 0) {
        for (index = 0u; index < 7u; index++) {
            escupdateMaintAdapterUid[index] = 0u;
        }
    } else {
        escupdate_uid_copy(escupdateMaintAdapterUid, local_uid);
    }
    escupdateMaintAdapterTokenCounter = 0u;
    /* A null ops is the fail-closed default: the gate clears every callback and
     * refuses LOCK, ERASE, DATA, VERIFY, RUN and EXIT itself, so no stub set of
     * our own is needed to say the same thing twice. */
    escupdate_maint_init(&escupdateMaintAdapterGate,
                         escupdateMaintAdapterUid,
                         escupdateMaintAdapterNode,
                         ops);
    escupdateMaintAdapterReady = 1u;
}

void escupdate_maint_adapter_reset(void)
{
    escupdate_maint_reset(&escupdateMaintAdapterGate);
    escupdateMaintAdapterTokenCounter++;
}

void escupdate_maint_adapter_link_lost(void)
{
    (void)escupdate_maint_link_lost(&escupdateMaintAdapterGate);
}

void escupdate_maint_adapter_timeout(void)
{
    (void)escupdate_maint_link_lost(&escupdateMaintAdapterGate);
}

uint8_t escupdate_maint_adapter_normal_allowed(void)
{
    return escupdate_maint_normal_allowed(&escupdateMaintAdapterGate);
}

uint8_t escupdate_maint_adapter_telemetry_allowed(void)
{
    return escupdate_maint_telemetry_allowed(&escupdateMaintAdapterGate);
}

uint8_t escupdate_maint_adapter_force_zero(void)
{
    return escupdate_maint_force_zero(&escupdateMaintAdapterGate);
}

/* ---- Dispatch ---- */

escupdate_maint_adapter_result_t escupdate_maint_adapter_handle(
    const escbus_frame_t *frame, escbus_maint_ack_t *ack)
{
    escupdate_message_t msg;
    escupdate_maint_result_t result;
    const escupdate_session_t *session;
    uint16_t issued_token;
    uint8_t node;
    uint8_t request;
    escbus_maint_hello_t hello;
    escbus_maint_enter_t enter;
    escbus_maint_erase_t erase;
    escbus_maint_data_t block;

    if (escupdateMaintAdapterReady == 0u || frame == 0 || ack == 0) {
        escupdate_maint_last_reject = 11u;   /* adapter not initialised */
        return ESCUPDATE_MAINT_ADAPTER_IGNORED;
    }
    request = frame->type;
    if (escbus_maint_request_for_me(request, frame->src, frame->dst,
                                    escupdateMaintAdapterNode) == 0u) {
        /* 12 = not addressed to this node (or not from the flight controller),
         * 13 = addressed to us but rejected by the type/session gate.  A silent
         * ignore here is what makes BEGIN look like a dead UART. */
        escupdate_maint_last_reject =
            (uint8_t)(frame->dst == escupdateMaintAdapterNode ? 13u : 12u);
        return ESCUPDATE_MAINT_ADAPTER_IGNORED;
    }

    escupdateMaintAdapterClearAck(ack);
    ack->request = request;
    ack->node = escupdateMaintAdapterNode;
    ack->request_seq = frame->seq;

    switch (request) {
    case ESCBUS_TYPE_MAINT_LOCK:
        if (escbus_maint_decode_lock(frame->payload, frame->len, &node) == 0u) {
            return ESCUPDATE_MAINT_ADAPTER_IGNORED;
        }
        if (node != frame->dst) {
            ack->status = ESCBUS_MAINT_ERR_NODE;
            return ESCUPDATE_MAINT_ADAPTER_ACK;
        }
        escupdate_maint_adapter_clear_message(&msg);
        msg.kind = ESCUPDATE_KIND_LOCK;
        msg.node = node;
        result = escupdate_maint_accept(&escupdateMaintAdapterGate, &msg,
                                        0, 0u, 0u);
        ack->status = escupdateMaintAdapterStatus(result, request);
        return ESCUPDATE_MAINT_ADAPTER_ACK;

    case ESCBUS_TYPE_MAINT_HELLO:
        if (escbus_maint_decode_hello(frame->payload, frame->len, &hello) == 0u) {
            return ESCUPDATE_MAINT_ADAPTER_IGNORED;
        }
        if (hello.node != frame->dst) {
            ack->status = ESCBUS_MAINT_ERR_NODE;
            return ESCUPDATE_MAINT_ADAPTER_ACK;
        }
        result = escupdate_maint_hello(&escupdateMaintAdapterGate, hello.node,
                                       hello.uid);
        ack->status = escupdateMaintAdapterStatus(result, request);
        if (result == ESCUPDATE_MAINT_OK) {
            escupdate_uid_copy(ack->uid, escupdateMaintAdapterUid);
        }
        return ESCUPDATE_MAINT_ADAPTER_ACK;

    case ESCBUS_TYPE_MAINT_ENTER:
        if (escbus_maint_decode_enter(frame->payload, frame->len, &enter) == 0u) {
            return ESCUPDATE_MAINT_ADAPTER_IGNORED;
        }
        if (enter.node != frame->dst) {
            ack->status = ESCBUS_MAINT_ERR_NODE;
            return ESCUPDATE_MAINT_ADAPTER_ACK;
        }
        escupdate_maint_adapter_clear_message(&msg);
        msg.kind = ESCUPDATE_KIND_ENTER;
        msg.node = enter.node;
        escupdate_uid_copy(msg.uid, enter.uid);
        msg.nonce = enter.nonce;
        issued_token = escupdateMaintAdapterNextToken(enter.nonce);
        result = escupdate_maint_accept(&escupdateMaintAdapterGate, &msg, 0,
                                        0u, issued_token);
        ack->status = escupdateMaintAdapterStatus(result, request);
        if (result == ESCUPDATE_MAINT_OK) {
            session = escupdate_maint_session(&escupdateMaintAdapterGate);
            if (session == 0 || session->token == 0u) {
                ack->status = ESCBUS_MAINT_ERR_TOKEN;
            } else {
                ack->token = session->token;
                escupdate_uid_copy(ack->uid,
                                             escupdateMaintAdapterUid);
            }
        }
        return ESCUPDATE_MAINT_ADAPTER_ACK;

    case ESCBUS_TYPE_MAINT_ERASE:
        if (escbus_maint_decode_erase(frame->payload, frame->len, &erase) == 0u) {
            return ESCUPDATE_MAINT_ADAPTER_IGNORED;
        }
        escupdate_maint_adapter_clear_message(&msg);
        msg.kind = ESCUPDATE_KIND_ERASE_APP;
        msg.node = frame->dst;
        msg.token = erase.token;
        msg.length = erase.image_length;
        msg.offset = erase.image_crc32;
        msg.target_origin = erase.target_origin;
        msg.image_abi = erase.image_abi;
        result = escupdate_maint_accept(&escupdateMaintAdapterGate, &msg, 0,
                                        0u, 0u);
        ack->status = escupdateMaintAdapterStatus(result, request);
        escupdateMaintAdapterEchoToken(ack, ack->status);
        /* A staged erase answers this request again from the poll loop, so the
         * SEQ to echo is kept whether or not there are pages left.  `series`
         * stays 0 here: only the caller that drives bootloader_iap knows the
         * page count. */
        escupdateMaintAdapterEraseSeq = frame->seq;
        return ESCUPDATE_MAINT_ADAPTER_ACK;

    case ESCBUS_TYPE_MAINT_DATA:
        if (escbus_maint_decode_data(frame->payload, frame->len, &block) == 0u) {
            return ESCUPDATE_MAINT_ADAPTER_IGNORED;
        }
        escupdate_maint_adapter_clear_message(&msg);
        msg.kind = ESCUPDATE_KIND_DATA;
        msg.node = frame->dst;
        msg.token = block.token;
        /* The wire contract starts at 1; Task 2 keeps a zero-based internal
         * counter for compatibility with its existing host model. */
        if (block.sequence == 0u) {
            ack->status = ESCBUS_MAINT_ERR_SEQUENCE;
            ack->series = 0u;
            return ESCUPDATE_MAINT_ADAPTER_ACK;
        }
        msg.sequence = (uint16_t)(block.sequence - 1u);
        msg.offset = ESCUPDATE_APP_ORIGIN + block.offset;
        msg.length = (uint16_t)block.chunk_len;
        result = escupdate_maint_accept(&escupdateMaintAdapterGate, &msg,
                                        block.chunk, block.chunk_len, 0u);
        ack->status = escupdateMaintAdapterStatus(result, request);
        ack->series = (uint8_t)(block.sequence & 0xFFu);
        escupdateMaintAdapterEchoToken(ack, ack->status);
        return ESCUPDATE_MAINT_ADAPTER_ACK;

    case ESCBUS_TYPE_MAINT_VERIFY:
    case ESCBUS_TYPE_MAINT_RUN:
        if (escbus_maint_decode_token(frame->payload, frame->len,
                                      &issued_token) == 0u) {
            return ESCUPDATE_MAINT_ADAPTER_IGNORED;
        }
        escupdate_maint_adapter_clear_message(&msg);
        msg.kind = (request == ESCBUS_TYPE_MAINT_VERIFY)
            ? ESCUPDATE_KIND_VERIFY : ESCUPDATE_KIND_RUN;
        msg.node = frame->dst;
        msg.token = issued_token;
        result = escupdate_maint_accept(&escupdateMaintAdapterGate, &msg, 0,
                                        0u, 0u);
        if (request == ESCBUS_TYPE_MAINT_VERIFY
            && result == ESCUPDATE_MAINT_OK
            && escupdate_maint_verifying(&escupdateMaintAdapterGate) != 0u) {
            /* Progress only: reading the image and committing the manifest run
             * from the poll loop, which answers this same request again. */
            escupdateMaintAdapterVerifySeq = frame->seq;
            ack->status = ESCBUS_MAINT_STATUS_ACCEPTED;
            escupdateMaintAdapterEchoToken(ack, ack->status);
            return ESCUPDATE_MAINT_ADAPTER_ACK;
        }
        ack->status = escupdateMaintAdapterStatus(result, request);
        escupdateMaintAdapterEchoToken(ack, ack->status);
        return ESCUPDATE_MAINT_ADAPTER_ACK;

    case ESCBUS_TYPE_MAINT_ABORT:
        if (escbus_maint_decode_empty(frame->payload, frame->len) == 0u) {
            return ESCUPDATE_MAINT_ADAPTER_IGNORED;
        }
        escupdate_maint_adapter_clear_message(&msg);
        msg.kind = ESCUPDATE_KIND_ABORT;
        msg.node = frame->dst;
        result = escupdate_maint_accept(&escupdateMaintAdapterGate, &msg, 0,
                                        0u, 0u);
        ack->status = escupdateMaintAdapterStatus(result, request);
        return ESCUPDATE_MAINT_ADAPTER_ACK;

    case ESCBUS_TYPE_MAINT_EXIT:
        if (escbus_maint_decode_empty(frame->payload, frame->len) == 0u) {
            return ESCUPDATE_MAINT_ADAPTER_IGNORED;
        }
        result = escupdate_maint_exit(&escupdateMaintAdapterGate, frame->dst);
        ack->status = escupdateMaintAdapterStatus(result, request);
        return ESCUPDATE_MAINT_ADAPTER_ACK;

    default:
        return ESCUPDATE_MAINT_ADAPTER_IGNORED;
    }
}

/* ---- Staged ERASE ---- */

uint8_t escupdate_maint_adapter_erasing(void)
{
    return escupdate_maint_erasing(&escupdateMaintAdapterGate);
}

escupdate_maint_adapter_result_t escupdate_maint_adapter_verify_step(
    escbus_maint_ack_t *ack)
{
    escupdate_maint_result_t result;

    if (escupdateMaintAdapterReady == 0u || ack == 0) {
        return ESCUPDATE_MAINT_ADAPTER_IGNORED;
    }
    if (escupdate_maint_verifying(&escupdateMaintAdapterGate) == 0u) {
        return ESCUPDATE_MAINT_ADAPTER_IGNORED;
    }
    result = escupdate_maint_verify_step(&escupdateMaintAdapterGate);

    escupdateMaintAdapterClearAck(ack);
    ack->request = ESCBUS_TYPE_MAINT_VERIFY;
    ack->node = escupdateMaintAdapterNode;
    ack->request_seq = escupdateMaintAdapterVerifySeq;
    ack->status = escupdateMaintAdapterStatus(result, ESCBUS_TYPE_MAINT_VERIFY);
    escupdateMaintAdapterEchoToken(ack, ack->status);
    return ESCUPDATE_MAINT_ADAPTER_ACK;
}

escupdate_maint_adapter_result_t escupdate_maint_adapter_erase_step(
    escbus_maint_ack_t *ack)
{
    escupdate_maint_result_t result;

    if (escupdateMaintAdapterReady == 0u || ack == 0) {
        return ESCUPDATE_MAINT_ADAPTER_IGNORED;
    }
    if (escupdate_maint_erasing(&escupdateMaintAdapterGate) == 0u) {
        return ESCUPDATE_MAINT_ADAPTER_IGNORED;
    }
    result = escupdate_maint_erase_step(&escupdateMaintAdapterGate, 0);

    escupdateMaintAdapterClearAck(ack);
    ack->request = ESCBUS_TYPE_MAINT_ERASE;
    ack->node = escupdateMaintAdapterNode;
    ack->request_seq = escupdateMaintAdapterEraseSeq;
    ack->status = escupdateMaintAdapterStatus(result, ESCBUS_TYPE_MAINT_ERASE);
    escupdateMaintAdapterEchoToken(ack, ack->status);
    return ESCUPDATE_MAINT_ADAPTER_ACK;
}
