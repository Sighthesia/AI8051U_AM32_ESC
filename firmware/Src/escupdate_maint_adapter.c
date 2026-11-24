/*
 * escupdate_maint_adapter.c
 *
 * Typed MAINT dispatch over the pure maintenance gate.  See the header for
 * the boundary, the default failing callbacks and the compact-format ban.
 * This translation unit performs no I/O and touches no MCU register.
 */

#include "escupdate_maint_adapter.h"

static escupdate_maint_t escupdateMaintAdapterGate;
static uint8_t escupdateMaintAdapterNode;
static uint8_t escupdateMaintAdapterUid[7];
static uint16_t escupdateMaintAdapterTokenCounter;
static uint8_t escupdateMaintAdapterReady;

/* ---- Default callback boundary: every durable operation fails ---- */

static escupdate_maint_io_result_t escupdateMaintAdapterStubSafe(void *context)
    ESCUPDATE_C251_REENTRANT
{
    (void)context;
    return ESCUPDATE_MAINT_IO_FAILED;
}

static escupdate_maint_io_result_t escupdateMaintAdapterStubErase(
    void *context, uint16_t image_length, uint32_t image_crc32,
    uint32_t target_origin, uint16_t image_abi) ESCUPDATE_C251_REENTRANT
{
    (void)context;
    (void)image_length;
    (void)image_crc32;
    (void)target_origin;
    (void)image_abi;
    return ESCUPDATE_MAINT_IO_FAILED;
}

static escupdate_maint_io_result_t escupdateMaintAdapterStubWrite(
    void *context, uint32_t address, const uint8_t *bytes, uint16_t length)
    ESCUPDATE_C251_REENTRANT
{
    (void)context;
    (void)address;
    (void)bytes;
    (void)length;
    return ESCUPDATE_MAINT_IO_FAILED;
}

static escupdate_maint_io_result_t escupdateMaintAdapterStubVerify(
    void *context, uint16_t image_length, uint32_t *actual_crc32)
    ESCUPDATE_C251_REENTRANT
{
    (void)context;
    (void)image_length;
    (void)actual_crc32;
    return ESCUPDATE_MAINT_IO_FAILED;
}

static escupdate_maint_io_result_t escupdateMaintAdapterStubCommit(
    void *context, uint16_t image_length, uint32_t image_crc32,
    uint32_t target_origin, uint16_t image_abi) ESCUPDATE_C251_REENTRANT
{
    (void)context;
    (void)image_length;
    (void)image_crc32;
    (void)target_origin;
    (void)image_abi;
    return ESCUPDATE_MAINT_IO_FAILED;
}

static escupdate_maint_io_result_t escupdateMaintAdapterStubRun(void *context)
    ESCUPDATE_C251_REENTRANT
{
    (void)context;
    return ESCUPDATE_MAINT_IO_FAILED;
}

static const escupdate_maint_ops_t escupdateMaintAdapterStubOps = {
    0,
    escupdateMaintAdapterStubSafe,
    escupdateMaintAdapterStubErase,
    escupdateMaintAdapterStubWrite,
    escupdateMaintAdapterStubVerify,
    escupdateMaintAdapterStubCommit,
    escupdateMaintAdapterStubRun
};

/* ---- Small helpers ---- */

static void escupdateMaintAdapterCopyUid(uint8_t *destination,
                                         const uint8_t *source)
{
    uint8_t index;

    for (index = 0u; index < 7u; index++) {
        destination[index] = source[index];
    }
}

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

static void escupdateMaintAdapterClearMessage(escupdate_message_t *msg)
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
        escupdateMaintAdapterCopyUid(escupdateMaintAdapterUid, local_uid);
    }
    escupdateMaintAdapterTokenCounter = 0u;
    escupdate_maint_init(&escupdateMaintAdapterGate,
                         escupdateMaintAdapterUid,
                         escupdateMaintAdapterNode,
                         ops != 0 ? ops : &escupdateMaintAdapterStubOps);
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
        return ESCUPDATE_MAINT_ADAPTER_IGNORED;
    }
    request = frame->type;
    if (escbus_maint_request_for_me(request, frame->src, frame->dst,
                                    escupdateMaintAdapterNode) == 0u) {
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
        escupdateMaintAdapterClearMessage(&msg);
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
            escupdateMaintAdapterCopyUid(ack->uid, escupdateMaintAdapterUid);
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
        escupdateMaintAdapterClearMessage(&msg);
        msg.kind = ESCUPDATE_KIND_ENTER;
        msg.node = enter.node;
        escupdateMaintAdapterCopyUid(msg.uid, enter.uid);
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
                escupdateMaintAdapterCopyUid(ack->uid,
                                             escupdateMaintAdapterUid);
            }
        }
        return ESCUPDATE_MAINT_ADAPTER_ACK;

    case ESCBUS_TYPE_MAINT_ERASE:
        if (escbus_maint_decode_erase(frame->payload, frame->len, &erase) == 0u) {
            return ESCUPDATE_MAINT_ADAPTER_IGNORED;
        }
        escupdateMaintAdapterClearMessage(&msg);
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
        return ESCUPDATE_MAINT_ADAPTER_ACK;

    case ESCBUS_TYPE_MAINT_DATA:
        if (escbus_maint_decode_data(frame->payload, frame->len, &block) == 0u) {
            return ESCUPDATE_MAINT_ADAPTER_IGNORED;
        }
        escupdateMaintAdapterClearMessage(&msg);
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
        escupdateMaintAdapterClearMessage(&msg);
        msg.kind = (request == ESCBUS_TYPE_MAINT_VERIFY)
            ? ESCUPDATE_KIND_VERIFY : ESCUPDATE_KIND_RUN;
        msg.node = frame->dst;
        msg.token = issued_token;
        result = escupdate_maint_accept(&escupdateMaintAdapterGate, &msg, 0,
                                        0u, 0u);
        ack->status = escupdateMaintAdapterStatus(result, request);
        escupdateMaintAdapterEchoToken(ack, ack->status);
        return ESCUPDATE_MAINT_ADAPTER_ACK;

    case ESCBUS_TYPE_MAINT_ABORT:
        if (escbus_maint_decode_empty(frame->payload, frame->len) == 0u) {
            return ESCUPDATE_MAINT_ADAPTER_IGNORED;
        }
        escupdateMaintAdapterClearMessage(&msg);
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
