/*
 * loader_transaction.c
 *
 * Host-only loader transaction.  See the header for the composition, the
 * fail-closed rules and the list of things this module deliberately does not
 * do.  This translation unit performs no I/O and touches no MCU register.
 */

#include "loader_transaction.h"

/* ---- Small helpers ---- */

static void loader_transaction_copy_uid(uint8_t *destination,
                                        const uint8_t *source)
{
    uint8_t index;

    for (index = 0u; index < 7u; index++) {
        destination[index] = source[index];
    }
}

static void loader_transaction_clear_message(escupdate_message_t *msg)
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

/* ---- Boot-window read bridge: the RAM model is the byte source ---- */

static boot_window_read_result_t loader_transaction_read(void *context,
                                                         uint32_t address,
                                                         uint8_t *destination,
                                                         uint16_t length)
{
    iap_model_t *model;

    model = (iap_model_t *)context;
    if (model == 0 || destination == 0) {
        return BOOT_WINDOW_READ_FAILED;
    }
    if (iap_read_bytes(model, address, destination, length) != IAP_OK) {
        return BOOT_WINDOW_READ_FAILED;
    }
    return BOOT_WINDOW_READ_OK;
}

/* ---- Durable-operation callbacks injected into the typed gate ---- */

/*
 * This model has no output path at all: no throttle register, PWM channel,
 * gate driver or commutation state exists here, so "all outputs zero and
 * disarmed" is a property of the model rather than a measurement.  A product
 * port must implement this callback over the real disarm path; it must return
 * DURABLE only after that path confirmed zero output.
 */
static escupdate_maint_io_result_t loader_transaction_safe_outputs(
    void *context)
{
    (void)context;
    return ESCUPDATE_MAINT_IO_DURABLE;
}

/*
 * Invalidate the manifest, then erase the application window.  The pending
 * generation is derived from the record that is on flash right now, so a
 * second update cannot reuse the previous generation.  DURABLE is returned
 * only when the invalidation readback and the whole app erase succeeded.
 */
/* The gate's erase callback erases one page per call; this composition keeps
 * the blocking shape (whole window, *done = 1) because its tests assert one
 * finished ERASE.  The staged page-by-page path is covered by the loader
 * runtime suite in test_bootloader_runtime.c. */
static escupdate_maint_io_result_t loader_transaction_erase_app(
    void *context, uint16_t image_length, uint32_t image_crc32,
    uint32_t target_origin, uint16_t image_abi, uint8_t *done)
{
    loader_transaction_t *transaction;
    escupdate_manifest_t current;
    escupdate_manifest_t pending;

    transaction = (loader_transaction_t *)context;
    if (transaction == 0 || done == 0) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    *done = 0u;

    /* The old image is about to be destroyed: any earlier RUN permission is
     * no longer a statement about what is on flash. */
    transaction->run_permitted = 0u;

    if (iap_manifest_valid(&transaction->model, &current) == IAP_OK) {
        transaction->generation = (uint16_t)(current.generation + 1u);
    } else {
        transaction->generation = 1u;
    }

    pending.magic = ESCUPDATE_MANIFEST_MAGIC;
    pending.abi = ESCUPDATE_MANIFEST_ABI;
    pending.image_length = image_length;
    pending.crc32 = image_crc32;
    pending.generation = transaction->generation;
    pending.target_origin = target_origin;
    pending.image_abi = image_abi;

    if (iap_manifest_invalidate(&transaction->model, &pending) != IAP_OK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    if (iap_erase_app(&transaction->model) != IAP_OK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    *done = 1u;
    return ESCUPDATE_MAINT_IO_DURABLE;
}

/* Program the chunk, then require the same bytes back before DURABLE. */
static escupdate_maint_io_result_t loader_transaction_write_chunk(
    void *context, uint32_t address, const uint8_t *bytes, uint16_t length)
{
    loader_transaction_t *transaction;
    uint8_t readback[ESCUPDATE_MAX_CHUNK_BYTES];
    uint16_t index;

    transaction = (loader_transaction_t *)context;
    if (transaction == 0 || bytes == 0) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    if (length == 0u || length > ESCUPDATE_MAX_CHUNK_BYTES) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    if (iap_write_chunk(&transaction->model, address, bytes, length)
        != IAP_OK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    if (iap_read_bytes(&transaction->model, address, readback, length)
        != IAP_OK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    for (index = 0u; index < length; index++) {
        if (readback[index] != bytes[index]) {
            return ESCUPDATE_MAINT_IO_FAILED;
        }
    }
    return ESCUPDATE_MAINT_IO_DURABLE;
}

/* Full declared-image readback CRC.  Zero is a valid CRC value. */
static escupdate_maint_io_result_t loader_transaction_verify_app(
    void *context, uint16_t image_length, uint32_t *actual_crc32)
{
    loader_transaction_t *transaction;
    uint32_t crc;

    transaction = (loader_transaction_t *)context;
    if (transaction == 0 || actual_crc32 == 0 || image_length == 0u) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    crc = 0ul;
    if (iap_read_crc(&transaction->model, ESCUPDATE_APP_ORIGIN, image_length,
                     &crc) != IAP_OK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    *actual_crc32 = crc;
    return ESCUPDATE_MAINT_IO_DURABLE;
}

/*
 * Read the identity record and reset target from the modeled image and check
 * them against the manifest.  The RAM model deliberately owns only manifest
 * sequencing; this is the live-path G6 metadata check.
 */
static uint8_t loader_transaction_image_ok(
    loader_transaction_t *transaction, const escupdate_manifest_t *manifest)
{
    uint8_t record[ESCUPDATE_IDENTITY_LEN];
    uint8_t reset[3];

    if (manifest->image_length < ESCUPDATE_IMAGE_MIN_BYTES) {
        return 0u;
    }
    if (iap_read_bytes(&transaction->model,
                       manifest->target_origin + ESCUPDATE_IDENTITY_OFFSET,
                       record, ESCUPDATE_IDENTITY_LEN) != IAP_OK) {
        return 0u;
    }
    if (iap_read_bytes(&transaction->model, manifest->target_origin,
                       reset, 3u) != IAP_OK) {
        return 0u;
    }
    return (uint8_t)(escupdate_image_check(manifest, record, reset)
                     == ESCUPDATE_OK ? 1u : 0u);
}

/* Write the committed record last and decode its readback. */
static escupdate_maint_io_result_t loader_transaction_commit_manifest(
    void *context, uint16_t image_length, uint32_t image_crc32,
    uint32_t target_origin, uint16_t image_abi)
{
    loader_transaction_t *transaction;
    escupdate_manifest_t manifest;

    transaction = (loader_transaction_t *)context;
    if (transaction == 0) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    manifest.magic = ESCUPDATE_MANIFEST_MAGIC;
    manifest.abi = ESCUPDATE_MANIFEST_ABI;
    manifest.image_length = image_length;
    manifest.crc32 = image_crc32;
    manifest.generation = transaction->generation;
    manifest.target_origin = target_origin;
    manifest.image_abi = image_abi;

    if (loader_transaction_image_ok(transaction, &manifest) == 0u) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    if (iap_manifest_commit(&transaction->model, &manifest) != IAP_OK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    return ESCUPDATE_MAINT_IO_DURABLE;
}

/* Pre-jump boundary: re-read the committed record and the whole image. */
static escupdate_maint_io_result_t loader_transaction_confirm_run(void *context)
{
    loader_transaction_t *transaction;
    escupdate_manifest_t manifest;

    transaction = (loader_transaction_t *)context;
    if (transaction == 0) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    if (iap_manifest_valid(&transaction->model, &manifest) != IAP_OK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    if (loader_transaction_image_ok(transaction, &manifest) == 0u) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    if (iap_boot_decision(&transaction->model, &manifest) != IAP_BOOT_RUN_APP) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    return ESCUPDATE_MAINT_IO_DURABLE;
}

/* ---- Lifecycle ---- */

void loader_transaction_init(loader_transaction_t *transaction,
                             const uint8_t local_uid[7],
                             uint8_t local_node,
                             uint32_t now_us)
{
    uint8_t index;

    if (transaction == 0) {
        return;
    }

    for (index = 0u; index < 7u; index++) {
        transaction->local_uid[index] = (uint8_t)(local_uid != 0
                                                  ? local_uid[index] : 0u);
    }
    transaction->local_node = local_node;
    transaction->generation = 1u;
    transaction->reply_len = 0u;
    transaction->run_permitted = 0u;

    escbus_rx_reset(&transaction->rx);
    iap_model_init(&transaction->model);

    transaction->ops.context = transaction;
    transaction->ops.safe_outputs = loader_transaction_safe_outputs;
    transaction->ops.erase_app = loader_transaction_erase_app;
    transaction->ops.write_chunk = loader_transaction_write_chunk;
    transaction->ops.verify_app = loader_transaction_verify_app;
    transaction->ops.commit_manifest = loader_transaction_commit_manifest;
    transaction->ops.confirm_run = loader_transaction_confirm_run;

    escupdate_maint_adapter_init(local_node, transaction->local_uid,
                                 &transaction->ops);
    boot_window_init(&transaction->window, transaction->local_uid, local_node,
                     now_us, loader_transaction_read, &transaction->model);
}

boot_window_state_t loader_transaction_poll(loader_transaction_t *transaction,
                                            uint32_t now_us)
{
    if (transaction == 0) {
        return BOOT_WINDOW_BOOT_LOADER;
    }
    return boot_window_poll(&transaction->window, now_us);
}

/* ---- Reply encoding ---- */

/*
 * One MAINT_ACK frame: SYNC, version|TYPE, (src<<4)|dst, SEQ, LEN, payload,
 * CRC-16 over TYPE..payload.  The frame SEQ echoes the request SEQ, which is
 * also what the ACK payload carries as request_seq.  No UART write happens
 * here; the caller's transport owns the bytes.
 */
static uint8_t loader_transaction_encode_reply(
    loader_transaction_t *transaction, const escbus_maint_ack_t *ack)
{
    uint8_t payload[ESCBUS_MAINT_ACK_LEN];
    uint16_t crc;
    uint8_t index;

    if (transaction == 0 || ack == 0) {
        return 0u;
    }
    if (escbus_maint_encode_ack(ack, payload, ESCBUS_MAINT_ACK_LEN) == 0u) {
        return 0u;
    }

    transaction->reply[0] = ESCBUS_SYNC0;
    transaction->reply[1] = ESCBUS_SYNC1;
    transaction->reply[2] = (uint8_t)((ESCBUS_VERSION << ESCBUS_VERSION_SHIFT)
                                      | ESCBUS_TYPE_MAINT_ACK);
    transaction->reply[3] = (uint8_t)(((transaction->local_node & 0x0Fu) << 4)
                                      | (ESCBUS_ADDR_FC & 0x0Fu));
    transaction->reply[4] = ack->request_seq;
    transaction->reply[5] = ESCBUS_MAINT_ACK_LEN;
    for (index = 0u; index < ESCBUS_MAINT_ACK_LEN; index++) {
        transaction->reply[ESCBUS_HEADER_LEN + index] = payload[index];
    }
    crc = escbus_crc16(&transaction->reply[2],
                       (uint8_t)(4u + ESCBUS_MAINT_ACK_LEN));
    transaction->reply[ESCBUS_HEADER_LEN + ESCBUS_MAINT_ACK_LEN] =
        (uint8_t)(crc >> 8);
    transaction->reply[ESCBUS_HEADER_LEN + ESCBUS_MAINT_ACK_LEN + 1u] =
        (uint8_t)(crc & 0xFFu);
    transaction->reply_len = (uint8_t)(ESCBUS_HEADER_LEN + ESCBUS_MAINT_ACK_LEN
                                       + ESCBUS_CRC_LEN);
    return 1u;
}

/* ---- Startup-window hold policy ---- */

/*
 * Inform the window about a LOCK/ENTER the gate accepted.  The typed message is
 * rebuilt with the same real payload decoder the gate used, and the ENTER
 * carries the token the gate issued, so the window's embedded session sees
 * exactly the accepted handshake.
 *
 * Returns 0 only for the one inconsistency that must not be acknowledged: the
 * gate accepted an ENTER but the window did not hold.  Everything else returns
 * 1 (nothing to do, or the window is now held).
 */
static uint8_t loader_transaction_hold(loader_transaction_t *transaction,
                                       const escbus_frame_t *frame,
                                       const escbus_maint_ack_t *ack,
                                       uint32_t now_us)
{
    escupdate_message_t msg;
    escbus_maint_enter_t enter;
    uint8_t node;

    if (ack->status != ESCBUS_MAINT_STATUS_ACCEPTED) {
        return 1u;
    }
    if (frame->type == ESCBUS_TYPE_MAINT_LOCK) {
        if (escbus_maint_decode_lock(frame->payload, frame->len, &node) == 0u) {
            return 1u;
        }
        loader_transaction_clear_message(&msg);
        msg.kind = ESCUPDATE_KIND_LOCK;
        msg.node = node;
        (void)boot_window_accept_message(&transaction->window, &msg, 0u,
                                         now_us);
        return 1u;
    }
    if (frame->type == ESCBUS_TYPE_MAINT_ENTER) {
        if (escbus_maint_decode_enter(frame->payload, frame->len, &enter)
            == 0u) {
            return 1u;
        }
        loader_transaction_clear_message(&msg);
        msg.kind = ESCUPDATE_KIND_ENTER;
        msg.node = enter.node;
        loader_transaction_copy_uid(msg.uid, enter.uid);
        msg.nonce = enter.nonce;
        if (boot_window_accept_message(&transaction->window, &msg, ack->token,
                                       now_us) == BOOT_WINDOW_HELD) {
            return 1u;
        }
        return 0u;
    }
    return 1u;
}

/* ---- Receive path ---- */

uint8_t loader_transaction_feed(loader_transaction_t *transaction,
                                uint8_t byte,
                                uint32_t now_us)
{
    escbus_frame_t frame;
    escbus_status_t status;
    escbus_maint_ack_t ack;
    escupdate_maint_adapter_result_t result;
    boot_window_state_t state;

    if (transaction == 0) {
        return 0u;
    }

    /*
     * Deadline first.  Only BOOT_APP is final for this transaction: a committed
     * image decision must not be followed by maintenance traffic.  BOOT_LOADER
     * means "stay in the loader", so the maintenance stream keeps being served
     * there; the window itself stays latched and is not fed again.
     */
    state = boot_window_poll(&transaction->window, now_us);
    if (state == BOOT_WINDOW_BOOT_APP) {
        return (uint8_t)(transaction->reply_len != 0u ? 1u : 0u);
    }

    status = escbus_feed(&transaction->rx, byte, &frame,
                         transaction->local_node);
    if (status != ESCBUS_OK) {
        return (uint8_t)(transaction->reply_len != 0u ? 1u : 0u);
    }

    result = escupdate_maint_adapter_handle(&frame, &ack);
    if (result != ESCUPDATE_MAINT_ADAPTER_ACK) {
        return (uint8_t)(transaction->reply_len != 0u ? 1u : 0u);
    }

    if (state == BOOT_WINDOW_WAITING) {
        if (loader_transaction_hold(transaction, &frame, &ack, now_us) == 0u) {
            escupdate_maint_adapter_link_lost();
            transaction->reply_len = 0u;
            return 0u;
        }
    }

    if (loader_transaction_encode_reply(transaction, &ack) == 0u) {
        /* Never put a malformed ACK on the wire; lock down instead. */
        escupdate_maint_adapter_link_lost();
        transaction->reply_len = 0u;
        return 0u;
    }

    if (ack.request == ESCBUS_TYPE_MAINT_RUN
        && ack.status == ESCBUS_MAINT_STATUS_COMMITTED) {
        transaction->run_permitted = 1u;
    }
    return 1u;
}

uint8_t loader_transaction_take_reply(loader_transaction_t *transaction,
                                      uint8_t *out,
                                      uint8_t capacity)
{
    uint8_t length;
    uint8_t index;

    if (transaction == 0 || out == 0 || transaction->reply_len == 0u) {
        return 0u;
    }
    length = transaction->reply_len;
    if (capacity < length) {
        return 0u;
    }
    for (index = 0u; index < length; index++) {
        out[index] = transaction->reply[index];
    }
    transaction->reply_len = 0u;
    return length;
}

/* ---- Policy queries ---- */

uint8_t loader_transaction_normal_allowed(
    const loader_transaction_t *transaction)
{
    if (transaction == 0) {
        return 0u;
    }
    return escupdate_maint_adapter_normal_allowed();
}

uint8_t loader_transaction_telemetry_allowed(
    const loader_transaction_t *transaction)
{
    if (transaction == 0) {
        return 0u;
    }
    return escupdate_maint_adapter_telemetry_allowed();
}

uint8_t loader_transaction_force_zero(const loader_transaction_t *transaction)
{
    if (transaction == 0) {
        return 1u;
    }
    return escupdate_maint_adapter_force_zero();
}

uint8_t loader_transaction_run_permitted(
    const loader_transaction_t *transaction)
{
    if (transaction == 0) {
        return 0u;
    }
    return transaction->run_permitted;
}

/* ---- Recovery boundaries ---- */

void loader_transaction_link_lost(loader_transaction_t *transaction)
{
    if (transaction == 0) {
        return;
    }
    escupdate_maint_adapter_link_lost();
    transaction->reply_len = 0u;
}

void loader_transaction_power_cycle(loader_transaction_t *transaction,
                                    uint32_t now_us)
{
    if (transaction == 0) {
        return;
    }
    escbus_rx_reset(&transaction->rx);
    iap_model_reset_ram(&transaction->model);
    escupdate_maint_adapter_reset();
    boot_window_init(&transaction->window, transaction->local_uid,
                     transaction->local_node, now_us, loader_transaction_read,
                     &transaction->model);
    transaction->reply_len = 0u;
    transaction->run_permitted = 0u;
}
