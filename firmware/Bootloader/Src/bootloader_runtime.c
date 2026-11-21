/*
 * bootloader_runtime.c
 *
 * C251 loader main-loop engine.  See bootloader_runtime.h for the injected
 * hardware boundary, the durable callback contracts, the hand-off ordering and
 * the warm-entry rules.
 *
 * This translation unit performs no I/O and touches no MCU register: every
 * hardware action goes through the injected bootloader_runtime_io_t, which is
 * also why the strict host tests compile this file unchanged.
 */

#include "bootloader_runtime.h"

#include "bootloader_validation.h"

/* ---- Small helpers ---- */

static void bootloader_runtime_copy_uid(uint8_t *destination,
                                        const uint8_t *source)
{
    uint8_t index;

    for (index = 0u; index < 7u; index++) {
        destination[index] = source[index];
    }
}

static uint8_t bootloader_runtime_uid_is_zero(const uint8_t uid[7])
{
    uint8_t combined;
    uint8_t index;

    combined = 0u;
    for (index = 0u; index < 7u; index++) {
        combined = (uint8_t)(combined | uid[index]);
    }
    return (uint8_t)(combined == 0u ? 1u : 0u);
}

static uint8_t bootloader_runtime_uid_matches(const uint8_t *left,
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

static void bootloader_runtime_clear_message(escupdate_message_t *msg)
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
 * Fill the constants of a synthetic request.  Only four parameters: C251 passes
 * non-reentrant arguments in registers and rejects a longer list with C62, and
 * this helper is not worth a reentrant frame.  `dst` and `seq` are set by the
 * caller because they are the two fields that differ per request.
 */
static void bootloader_runtime_build_frame(escbus_frame_t *frame, uint8_t type,
                                           uint8_t *payload, uint8_t length)
{
    frame->type = type;
    frame->src = ESCBUS_ADDR_FC;
    frame->seq = 0u;
    frame->len = length;
    frame->payload = payload;
}

/* ---- Boot-window read bridge ----

 * bootloader_read_range_ok() is the already-tested policy for the only two
 * regions the startup decision reads: the exact 24-byte manifest record at
 * BOOT_WINDOW_MANIFEST_ADDRESS and requests inside the application window of
 * at most BOOT_WINDOW_MAX_READ_BYTES.  Reusing it keeps one spelling of the
 * read bound in the tree. */
static boot_window_read_result_t bootloader_runtime_window_read(
    void *context, uint32_t address, uint8_t *destination, uint16_t length)
    ESCUPDATE_C251_REENTRANT
{
    bootloader_runtime_t *runtime;
    const bootloader_iap_flash_t *flash;

    runtime = (bootloader_runtime_t *)context;
    if (runtime == 0 || destination == 0) {
        return BOOT_WINDOW_READ_FAILED;
    }
    flash = runtime->iap.flash;
    if (flash == 0 || flash->read == 0) {
        return BOOT_WINDOW_READ_FAILED;
    }
    if (bootloader_read_range_ok(address, length) == 0u) {
        return BOOT_WINDOW_READ_FAILED;
    }
    if (flash->read(flash->context, address, destination, length) == 0u) {
        return BOOT_WINDOW_READ_FAILED;
    }
    return BOOT_WINDOW_READ_OK;
}

/* ---- Durable callbacks injected into the typed gate ---- */

static escupdate_maint_io_result_t bootloader_runtime_safe_outputs(
    void *context) ESCUPDATE_C251_REENTRANT
{
    bootloader_runtime_t *runtime;

    runtime = (bootloader_runtime_t *)context;
    if (runtime == 0 || runtime->io == 0) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    if (runtime->io->confirm_outputs_safe == 0) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    if (runtime->io->confirm_outputs_safe(runtime->io->context) == 0u) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    return ESCUPDATE_MAINT_IO_DURABLE;
}

static escupdate_maint_io_result_t bootloader_runtime_erase_app(
    void *context, uint16_t image_length, uint32_t image_crc32,
    uint32_t target_origin, uint16_t image_abi) ESCUPDATE_C251_REENTRANT
{
    bootloader_runtime_t *runtime;
    escupdate_manifest_t current;
    escupdate_manifest_t pending;

    runtime = (bootloader_runtime_t *)context;
    if (runtime == 0) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }

    /* The old image is about to be destroyed, so any earlier RUN permission
     * no longer describes what is on flash. */
    runtime->run_pending = 0u;

    /* A second update must not reuse the previous generation.  Only a record
     * that decodes as committed carries one; anything else starts at 1. */
    if (bootloader_iap_manifest_valid(&runtime->iap, &current)
        == BOOTLOADER_IAP_OK) {
        runtime->generation = (uint16_t)(current.generation + 1u);
    } else {
        runtime->generation = 1u;
    }

    pending.magic = ESCUPDATE_MANIFEST_MAGIC;
    pending.abi = ESCUPDATE_MANIFEST_ABI;
    pending.image_length = image_length;
    pending.crc32 = image_crc32;
    pending.generation = runtime->generation;
    pending.target_origin = target_origin;
    pending.image_abi = image_abi;

    /* Invalidate first, then erase: a durable prefix of an erase must never be
     * reachable while a committed record still describes the old image. */
    if (bootloader_iap_manifest_invalidate(&runtime->iap, &pending)
        != BOOTLOADER_IAP_OK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    if (bootloader_iap_erase_app(&runtime->iap) != BOOTLOADER_IAP_OK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    return ESCUPDATE_MAINT_IO_DURABLE;
}

static escupdate_maint_io_result_t bootloader_runtime_write_chunk(
    void *context, uint32_t address, const uint8_t *bytes, uint16_t length)
    ESCUPDATE_C251_REENTRANT
{
    bootloader_runtime_t *runtime;

    runtime = (bootloader_runtime_t *)context;
    if (runtime == 0) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    if (bootloader_iap_write_chunk(&runtime->iap, address, bytes, length)
        != BOOTLOADER_IAP_OK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    return ESCUPDATE_MAINT_IO_DURABLE;
}

static escupdate_maint_io_result_t bootloader_runtime_verify_app(
    void *context, uint16_t image_length, uint32_t *actual_crc32)
    ESCUPDATE_C251_REENTRANT
{
    bootloader_runtime_t *runtime;

    runtime = (bootloader_runtime_t *)context;
    if (runtime == 0 || actual_crc32 == 0) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    if (bootloader_iap_read_crc(&runtime->iap, ESCUPDATE_APP_ORIGIN,
                                image_length, actual_crc32)
        != BOOTLOADER_IAP_OK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    return ESCUPDATE_MAINT_IO_DURABLE;
}

static escupdate_maint_io_result_t bootloader_runtime_commit_manifest(
    void *context, uint16_t image_length, uint32_t image_crc32,
    uint32_t target_origin, uint16_t image_abi) ESCUPDATE_C251_REENTRANT
{
    bootloader_runtime_t *runtime;
    escupdate_manifest_t manifest;

    runtime = (bootloader_runtime_t *)context;
    if (runtime == 0) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    manifest.magic = ESCUPDATE_MANIFEST_MAGIC;
    manifest.abi = ESCUPDATE_MANIFEST_ABI;
    manifest.image_length = image_length;
    manifest.crc32 = image_crc32;
    manifest.generation = runtime->generation;
    manifest.target_origin = target_origin;
    manifest.image_abi = image_abi;

    if (bootloader_iap_manifest_commit(&runtime->iap, &manifest)
        != BOOTLOADER_IAP_OK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    return ESCUPDATE_MAINT_IO_DURABLE;
}

static escupdate_maint_io_result_t bootloader_runtime_confirm_run(
    void *context) ESCUPDATE_C251_REENTRANT
{
    bootloader_runtime_t *runtime;

    runtime = (bootloader_runtime_t *)context;
    if (runtime == 0) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    /* The pre-jump boundary: the committed record, the image identity record,
     * the reset target and the complete declared image are re-read from flash
     * and re-verified.  A failure here must not produce a COMMITTED answer. */
    if (bootloader_iap_boot_check(&runtime->iap, 0) == 0u) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    /* Not yet permitted to leave: the acknowledgement is still to be sent. */
    runtime->run_pending = 1u;
    return ESCUPDATE_MAINT_IO_DURABLE;
}

/* ---- Acknowledgement encoding ---- */

static uint8_t bootloader_runtime_encode_ack(bootloader_runtime_t *runtime,
                                            const escbus_maint_ack_t *ack)
{
    uint8_t payload[ESCBUS_MAINT_ACK_LEN];
    uint16_t crc;
    uint8_t index;

    if (runtime == 0 || ack == 0) {
        return 0u;
    }
    runtime->reply_len = 0u;
    if (escbus_maint_encode_ack(ack, payload, (uint8_t)ESCBUS_MAINT_ACK_LEN)
        == 0u) {
        return 0u;
    }

    runtime->reply[0] = ESCBUS_SYNC0;
    runtime->reply[1] = ESCBUS_SYNC1;
    runtime->reply[2] = (uint8_t)((ESCBUS_VERSION << ESCBUS_VERSION_SHIFT)
                                  | ESCBUS_TYPE_MAINT_ACK);
    runtime->reply[3] = (uint8_t)(((runtime->local_node & 0x0Fu) << 4)
                                  | (ESCBUS_ADDR_FC & 0x0Fu));
    runtime->reply[4] = ack->request_seq;
    runtime->reply[5] = (uint8_t)ESCBUS_MAINT_ACK_LEN;
    for (index = 0u; index < ESCBUS_MAINT_ACK_LEN; index++) {
        runtime->reply[ESCBUS_HEADER_LEN + index] = payload[index];
    }
    crc = escbus_crc16(&runtime->reply[2],
                       (uint8_t)(4u + ESCBUS_MAINT_ACK_LEN));
    runtime->reply[ESCBUS_HEADER_LEN + ESCBUS_MAINT_ACK_LEN] =
        (uint8_t)(crc >> 8);
    runtime->reply[ESCBUS_HEADER_LEN + ESCBUS_MAINT_ACK_LEN + 1u] =
        (uint8_t)(crc & 0xFFu);
    runtime->reply_len = (uint8_t)(ESCBUS_HEADER_LEN + ESCBUS_MAINT_ACK_LEN
                                   + ESCBUS_CRC_LEN);
    return 1u;
}

/* Transmit whatever encode_ack produced.  Clears reply_len either way: a frame
 * that could not be sent must not be retried by the next pass, because the
 * request it answers is already consumed. */
static uint8_t bootloader_runtime_transmit(bootloader_runtime_t *runtime)
{
    uint8_t sent;
    uint8_t length;

    if (runtime->reply_len == 0u) {
        return 0u;
    }
    length = runtime->reply_len;
    runtime->reply_len = 0u;
    if (runtime->io == 0 || runtime->io->tx_frame == 0) {
        return 0u;
    }
    sent = runtime->io->tx_frame(runtime->io->context, runtime->reply, length);
    return (uint8_t)(sent != 0u ? 1u : 0u);
}

/* ---- Startup-window hold policy ---- */

static void bootloader_runtime_hold_window(bootloader_runtime_t *runtime,
                                          uint8_t kind, const uint8_t *uid,
                                          uint16_t nonce, uint16_t token,
                                          uint32_t now_us)
{
    escupdate_message_t msg;

    bootloader_runtime_clear_message(&msg);
    msg.kind = (kind == ESCBUS_TYPE_MAINT_LOCK) ? ESCUPDATE_KIND_LOCK
                                                : ESCUPDATE_KIND_ENTER;
    msg.node = runtime->local_node;
    if (kind == ESCBUS_TYPE_MAINT_ENTER) {
        bootloader_runtime_copy_uid(msg.uid, uid);
        msg.nonce = nonce;
    }
    (void)boot_window_accept_message(&runtime->window, &msg, token, now_us);
}

/*
 * Inform the startup window about a LOCK or ENTER the gate itself accepted, so
 * the window's embedded session sees exactly the accepted handshake and the
 * loader is held for maintenance.  The ENTER token is the one the gate issued,
 * never a locally invented value.
 *
 * Returns 0 only for the one inconsistency that must not be acknowledged: the
 * gate accepted an ENTER but the window did not hold.
 */
static uint8_t bootloader_runtime_apply_hold(bootloader_runtime_t *runtime,
                                            const escbus_frame_t *frame,
                                            const escbus_maint_ack_t *ack,
                                            uint32_t now_us)
{
    escbus_maint_enter_t enter;
    uint8_t node;

    /* Only an accepted handshake may be replayed into the window: a refused
     * ENTER carries no token, and holding the window on it would create a
     * session the gate never granted. */
    if (ack->status != ESCBUS_MAINT_STATUS_ACCEPTED) {
        return 1u;
    }
    if (frame->type == ESCBUS_TYPE_MAINT_LOCK) {
        if (escbus_maint_decode_lock(frame->payload, frame->len, &node) == 0u) {
            return 1u;
        }
        if (runtime->window.state == BOOT_WINDOW_WAITING) {
            bootloader_runtime_hold_window(runtime, ESCBUS_TYPE_MAINT_LOCK, 0,
                                          0u, 0u, now_us);
        }
        return 1u;
    }
    if (frame->type != ESCBUS_TYPE_MAINT_ENTER) {
        return 1u;
    }
    if (escbus_maint_decode_enter(frame->payload, frame->len, &enter) == 0u) {
        return 1u;
    }
    if (runtime->window.state == BOOT_WINDOW_WAITING) {
        /* Replay the external LOCK the gate already accepted, so the window's
         * own session is in LOCKED before its ENTER is offered. */
        bootloader_runtime_hold_window(runtime, ESCBUS_TYPE_MAINT_LOCK, 0, 0u,
                                      0u, now_us);
        bootloader_runtime_hold_window(runtime, ESCBUS_TYPE_MAINT_ENTER,
                                      enter.uid, enter.nonce, ack->token,
                                      now_us);
        if (runtime->window.state != BOOT_WINDOW_HELD) {
            return 0u;
        }
    }
    /* A later expiry decision is no longer reachable, and the loader stays for
     * maintenance regardless of whether the window could still be informed
     * (it may already have latched a BOOT_LOADER decision). */
    runtime->maintenance = 1u;
    return 1u;
}

/* ---- Warm entry from the XDATA mailbox ---- */

/*
 * Replay the handshake the previous power cycle accepted.  Everything the
 * mailbox claims is checked against this device first; only then are the LOCK
 * and ENTER driven through the ordinary adapter, which applies the same node,
 * UID, nonce and state rules a live handshake would.
 *
 * Returns 1 when a MAINT_ACK(ENTER, ACCEPTED, token) was transmitted with the
 * mailbox's request SEQ.  Returns 0 for a mailbox that is not ours and for a
 * handshake the gate refused; in both cases the loader simply starts cold.
 */
static uint8_t bootloader_runtime_warm_enter(
    bootloader_runtime_t *runtime, const bootloader_handoff_mailbox_t *entry,
    uint32_t now_us)
{
    uint8_t lock_payload[ESCBUS_MAINT_LOCK_LEN];
    uint8_t enter_payload[ESCBUS_MAINT_ENTER_LEN];
    escbus_frame_t frame;
    escbus_maint_ack_t ack;
    uint8_t index;

    if (bootloader_runtime_uid_is_zero(runtime->local_uid) != 0u) {
        return 0u;
    }
    if (entry->node != runtime->local_node) {
        return 0u;
    }
    if (entry->nonce == 0u) {
        return 0u;
    }
    if (bootloader_runtime_uid_matches(entry->uid, runtime->local_uid) == 0u) {
        return 0u;
    }

    lock_payload[0] = runtime->local_node;
    bootloader_runtime_build_frame(&frame, ESCBUS_TYPE_MAINT_LOCK, lock_payload,
                                   (uint8_t)ESCBUS_MAINT_LOCK_LEN);
    frame.dst = runtime->local_node;
    if (escupdate_maint_adapter_handle(&frame, &ack)
        != ESCUPDATE_MAINT_ADAPTER_ACK) {
        return 0u;
    }
    if (ack.status != ESCBUS_MAINT_STATUS_ACCEPTED) {
        return 0u;
    }

    enter_payload[0] = runtime->local_node;
    for (index = 0u; index < 7u; index++) {
        enter_payload[1u + index] = entry->uid[index];
    }
    enter_payload[8] = (uint8_t)(entry->nonce & 0xFFu);
    enter_payload[9] = (uint8_t)(entry->nonce >> 8);
    bootloader_runtime_build_frame(&frame, ESCBUS_TYPE_MAINT_ENTER,
                                   enter_payload,
                                   (uint8_t)ESCBUS_MAINT_ENTER_LEN);
    frame.dst = runtime->local_node;
    frame.seq = entry->frame_seq;
    if (escupdate_maint_adapter_handle(&frame, &ack)
        != ESCUPDATE_MAINT_ADAPTER_ACK) {
        return 0u;
    }
    if (ack.status != ESCBUS_MAINT_STATUS_ACCEPTED || ack.token == 0u) {
        return 0u;
    }

    if (bootloader_runtime_apply_hold(runtime, &frame, &ack, now_us) == 0u) {
        /* The gate has a live session the window does not match; refuse to
         * keep it rather than answer a handshake the loader cannot hold. */
        escupdate_maint_adapter_link_lost();
        return 0u;
    }

    if (bootloader_runtime_encode_ack(runtime, &ack) == 0u) {
        escupdate_maint_adapter_link_lost();
        runtime->maintenance = 0u;
        return 0u;
    }
    runtime->warm_entry = 1u;
    runtime->last_activity_us = now_us;
    return bootloader_runtime_transmit(runtime);
}

/* ---- Lifecycle ---- */

void bootloader_runtime_init(bootloader_runtime_t *runtime, uint8_t local_node,
                            const uint8_t local_uid[7], uint32_t now_us,
                            const bootloader_runtime_io_t *io,
                            const bootloader_handoff_mailbox_t *warm_entry)
{
    uint8_t index;

    if (runtime == 0) {
        return;
    }

    runtime->io = io;
    runtime->local_node = local_node;
    for (index = 0u; index < 7u; index++) {
        runtime->local_uid[index] = (uint8_t)(local_uid != 0
                                              ? local_uid[index] : 0u);
    }
    runtime->maintenance = 0u;
    runtime->run_pending = 0u;
    runtime->handoff_done = 0u;
    runtime->warm_entry = 0u;
    runtime->reply_len = 0u;
    runtime->generation = 1u;
    runtime->last_activity_us = now_us;

    bootloader_iap_init(&runtime->iap, io != 0 ? io->flash : 0);
    escbus_rx_reset(&runtime->rx);

    runtime->ops.context = runtime;
    runtime->ops.safe_outputs = bootloader_runtime_safe_outputs;
    runtime->ops.erase_app = bootloader_runtime_erase_app;
    runtime->ops.write_chunk = bootloader_runtime_write_chunk;
    runtime->ops.verify_app = bootloader_runtime_verify_app;
    runtime->ops.commit_manifest = bootloader_runtime_commit_manifest;
    runtime->ops.confirm_run = bootloader_runtime_confirm_run;

    /* One node per process: the typed adapter keeps its gate in file scope, so
     * this call is also the reset of the previous instance. */
    escupdate_maint_adapter_init(local_node, runtime->local_uid, &runtime->ops);
    boot_window_init(&runtime->window, runtime->local_uid, local_node, now_us,
                     bootloader_runtime_window_read, runtime);

    if (warm_entry == 0) {
        return;
    }
    (void)bootloader_runtime_warm_enter(runtime, warm_entry, now_us);
}

/* ---- Receive path ---- */

uint8_t bootloader_runtime_feed_byte(bootloader_runtime_t *runtime,
                                    uint8_t byte, uint32_t now_us)
{
    escbus_frame_t frame;
    escbus_status_t status;
    escbus_maint_ack_t ack;
    escupdate_maint_adapter_result_t result;
    boot_window_state_t state;
    uint8_t sent;

    if (runtime == 0 || runtime->io == 0) {
        return 0u;
    }
    if (runtime->handoff_done != 0u) {
        return 0u;
    }

    /* The deadline has precedence over input, exactly as
     * boot_window_accept_message() applies it.  A BOOT_APP decision is final:
     * no maintenance frame is parsed or answered after it.  BOOT_LOADER only
     * means the loader stays, so the maintenance stream keeps being served. */
    state = boot_window_poll(&runtime->window, now_us);
    if (state == BOOT_WINDOW_BOOT_APP) {
        return 0u;
    }

    /* escbus_feed() already drops an R30 own-echo frame (src == self) and
     * answers ESCBUS_ERR_SELF, so no reply is produced for it here. */
    status = escbus_feed(&runtime->rx, byte, &frame, runtime->local_node);
    if (status != ESCBUS_OK) {
        return 0u;
    }

    result = escupdate_maint_adapter_handle(&frame, &ack);
    if (result != ESCUPDATE_MAINT_ADAPTER_ACK) {
        return 0u;
    }

    if (runtime->window.state == BOOT_WINDOW_WAITING) {
        if (bootloader_runtime_apply_hold(runtime, &frame, &ack, now_us)
            == 0u) {
            escupdate_maint_adapter_link_lost();
            return 0u;
        }
    } else if (frame.type == ESCBUS_TYPE_MAINT_ENTER
               && ack.status == ESCBUS_MAINT_STATUS_ACCEPTED) {
        /* The window is already latched, but the gate has a live session, so
         * the loader must stay. */
        runtime->maintenance = 1u;
    }

    if (bootloader_runtime_encode_ack(runtime, &ack) == 0u) {
        /* Never put a malformed acknowledgement on the wire; lock down. */
        escupdate_maint_adapter_link_lost();
        return 0u;
    }

    runtime->last_activity_us = now_us;
    sent = bootloader_runtime_transmit(runtime);

    /* Transfer only after the COMMITTED acknowledgement reached the transport:
     * a lost answer must stay distinguishable from a refused request. */
    if (runtime->run_pending != 0u && sent != 0u) {
        runtime->run_pending = 0u;
        runtime->handoff_done = 1u;
        if (runtime->io->handoff_app != 0) {
            runtime->io->handoff_app(runtime->io->context);
        }
    }
    return sent;
}

/* ---- Scheduled poll ---- */

boot_window_state_t bootloader_runtime_poll(bootloader_runtime_t *runtime,
                                            uint32_t now_us)
{
    boot_window_state_t state;

    if (runtime == 0) {
        return BOOT_WINDOW_BOOT_LOADER;
    }

    state = boot_window_poll(&runtime->window, now_us);

    if (state == BOOT_WINDOW_BOOT_APP && runtime->maintenance == 0u
        && runtime->run_pending == 0u && runtime->handoff_done == 0u) {
        runtime->handoff_done = 1u;
        if (runtime->io != 0 && runtime->io->handoff_app != 0) {
            runtime->io->handoff_app(runtime->io->context);
        }
    }

    /* An active maintenance session that went quiet is aborted; the loader
     * stays in loader mode and never turns a timeout into a boot decision. */
    if (runtime->maintenance != 0u
        && (uint32_t)(now_us - runtime->last_activity_us)
           >= (uint32_t)BOOTLOADER_MAINT_TIMEOUT_US) {
        escupdate_maint_adapter_timeout();
        runtime->last_activity_us = now_us;
    }
    return state;
}
