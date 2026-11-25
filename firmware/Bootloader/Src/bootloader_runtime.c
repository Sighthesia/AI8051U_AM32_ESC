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

/*
 * One slice of the application erase: the first call invalidates the manifest
 * and erases page 1, every later call erases exactly one more page.  *done is 1
 * only when the window is completely erased, so the caller can answer the
 * flight controller between pages instead of going silent for the whole window.
 */
static escupdate_maint_io_result_t bootloader_runtime_erase_app(
    void *context, uint16_t image_length, uint32_t image_crc32,
    uint32_t target_origin, uint16_t image_abi, uint8_t *done)
    ESCUPDATE_C251_REENTRANT
{
    bootloader_runtime_t *runtime;
    escupdate_manifest_t current;
    escupdate_manifest_t pending;
    uint8_t more;

    runtime = (bootloader_runtime_t *)context;
    bootloader_iap_last_flash_error = BOOTLOADER_IAP_STEP_GUARD;
    if (runtime == 0 || done == 0) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    *done = 0u;

    /* The old image is about to be destroyed, so any earlier RUN permission
     * no longer describes what is on flash. */
    runtime->run_pending = 0u;

    /* Invalidate first, then erase: a durable prefix of an erase must never be
     * reachable while a committed record still describes the old image.  Only
     * the first slice does this; the cursor it leaves behind is what the later
     * slices resume, and a failure clears it rather than resuming a half-erased
     * window.
     *
     * A second update must not reuse the previous generation.  Only a record
     * that decodes as committed carries one; anything else starts at 1. */
    if (runtime->iap.erasing == 0u) {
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

        {
            /* series 20 + result names the exact reason the pending manifest
             * could not be written: 21 argument, 22 range, 23 align,
             * 24 protected, 25 not armed, 26 manifest, 27 io, 28 readback. */
            bootloader_iap_result_t invalidated;
            bootloader_iap_last_flash_error =
                BOOTLOADER_IAP_STEP_ERASE_DECLARATION;
            invalidated = bootloader_iap_manifest_invalidate(&runtime->iap,
                                                             &pending);
            if (invalidated != BOOTLOADER_IAP_OK) {
                /* A failed flash command already left a finer step code (the
                 * erase rejected/timeout/readback ladder); only replace the
                 * pre-set sentinel, otherwise the cause is lost. */
                if (bootloader_iap_last_flash_error
                    == BOOTLOADER_IAP_STEP_ERASE_DECLARATION) {
                    bootloader_iap_last_flash_error =
                        (uint8_t)(BOOTLOADER_IAP_STEP_ERASE_INVALIDATE_BASE
                                  + (uint8_t)invalidated);
                }
                return ESCUPDATE_MAINT_IO_FAILED;
            }
        }
        bootloader_iap_last_flash_error = BOOTLOADER_IAP_STEP_ERASE_WINDOW;
        if (bootloader_iap_erase_app_begin(&runtime->iap)
            != BOOTLOADER_IAP_OK) {
            return ESCUPDATE_MAINT_IO_FAILED;
        }
    }
    more = 0u;
    bootloader_iap_last_flash_error = BOOTLOADER_IAP_STEP_ERASE_SLICE;
    if (bootloader_iap_erase_app_step(&runtime->iap, &more)
        != BOOTLOADER_IAP_OK) {
        return ESCUPDATE_MAINT_IO_FAILED;
    }
    *done = (uint8_t)(more == 0u ? 1u : 0u);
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

/*
 * Source address this node puts on the wire: its own address, or 0x0E while it
 * has none (document §6.5.1).
 */
static uint8_t bootloader_runtime_source(const bootloader_runtime_t *runtime)
{
    if (runtime->local_node == ESC_NODE_UNASSIGNED) {
        return (uint8_t)ESCBUS_ADDR_UNASSIGNED;
    }
    return runtime->local_node;
}

/*
 * `self_addr` for escbus_feed().  An unassigned node must not pass 0 here: 0 is
 * the flight controller's address, and the flight-controller receiver accepts
 * frames addressed to it.  ESCBUS_SELF_UNASSIGNED is the sentinel for "I have no
 * address yet", which accepts only a flight-controller broadcast.
 */
static uint8_t bootloader_runtime_self_addr(const bootloader_runtime_t *runtime)
{
    if (runtime->local_node == ESC_NODE_UNASSIGNED) {
        return (uint8_t)ESCBUS_SELF_UNASSIGNED;
    }
    return runtime->local_node;
}

/* 1 only for a node that owns a unicast address (1..6). */
static uint8_t bootloader_runtime_assigned(const bootloader_runtime_t *runtime)
{
    return (uint8_t)(runtime->local_node != ESC_NODE_UNASSIGNED ? 1u : 0u);
}

/*
 * Encode one outbound frame into runtime->reply: sync, TYPE with the version
 * bits, the packed src/dst node byte, SEQ, LEN, payload, then CRC-16 over
 * TYPE..payload.  Returns 0 for a payload that cannot be framed, and leaves
 * reply_len at 0 so nothing malformed can be transmitted.
 *
 * `src` and `dst` are parameters rather than fields of a frame struct because
 * the C251 stack budget is small and every caller already knows them.
 */
static uint8_t bootloader_runtime_encode_frame(bootloader_runtime_t *runtime,
                                               uint8_t type, uint8_t src,
                                               uint8_t dst, uint8_t seq,
                                               const uint8_t *payload,
                                               uint8_t length)
{
    uint16_t crc;
    uint8_t index;

    if (runtime == 0 || payload == 0) {
        return 0u;
    }
    runtime->reply_len = 0u;
    if (length > ESCBUS_MAX_PAYLOAD) {
        return 0u;
    }

    runtime->reply[0] = ESCBUS_SYNC0;
    runtime->reply[1] = ESCBUS_SYNC1;
    runtime->reply[2] = (uint8_t)((ESCBUS_VERSION << ESCBUS_VERSION_SHIFT)
                                  | (uint8_t)(type & 0x3Fu));
    runtime->reply[3] = (uint8_t)(((src & 0x0Fu) << 4) | (dst & 0x0Fu));
    runtime->reply[4] = seq;
    runtime->reply[5] = length;
    for (index = 0u; index < length; index++) {
        runtime->reply[ESCBUS_HEADER_LEN + index] = payload[index];
    }
    crc = escbus_crc16(&runtime->reply[2], (uint8_t)(4u + length));
    runtime->reply[ESCBUS_HEADER_LEN + length] = (uint8_t)(crc >> 8);
    runtime->reply[(uint8_t)(ESCBUS_HEADER_LEN + length) + 1u] =
        (uint8_t)(crc & 0xFFu);
    runtime->reply_len = (uint8_t)(ESCBUS_HEADER_LEN + length + ESCBUS_CRC_LEN);
    return 1u;
}

static uint8_t bootloader_runtime_encode_ack(bootloader_runtime_t *runtime,
                                            const escbus_maint_ack_t *ack)
{
    uint8_t payload[ESCBUS_MAINT_ACK_LEN];

    if (runtime == 0 || ack == 0) {
        return 0u;
    }
    runtime->reply_len = 0u;
    if (escbus_maint_encode_ack(ack, payload, (uint8_t)ESCBUS_MAINT_ACK_LEN)
        == 0u) {
        return 0u;
    }
    /* A failed ERASE carries the flash step code in series, the only field
     * the wire contract leaves free for it.  All other ACKs keep it zero. */
    if (ack->request == ESCBUS_TYPE_MAINT_ERASE
        && ack->status == ESCBUS_MAINT_ERR_IO) {
        payload[4] = bootloader_iap_last_flash_error;
    }
    return bootloader_runtime_encode_frame(runtime, ESCBUS_TYPE_MAINT_ACK,
                                          runtime->local_node,
                                          ESCBUS_ADDR_FC, ack->request_seq,
                                          payload,
                                          (uint8_t)ESCBUS_MAINT_ACK_LEN);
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

    escupdate_maint_adapter_clear_message(&msg);
    msg.kind = (kind == ESCBUS_TYPE_MAINT_LOCK) ? ESCUPDATE_KIND_LOCK
                                                : ESCUPDATE_KIND_ENTER;
    msg.node = runtime->local_node;
    if (kind == ESCBUS_TYPE_MAINT_ENTER) {
        escupdate_uid_copy(msg.uid, uid);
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

    if (escupdate_uid_is_zero(runtime->local_uid) != 0u) {
        return 0u;
    }
    if (entry->node != runtime->local_node) {
        return 0u;
    }
    if (entry->nonce == 0u) {
        return 0u;
    }
    if (escupdate_uid_matches(entry->uid, runtime->local_uid) == 0u) {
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

/* ---- Node provisioning (document §6.5) ---- */

/* 1 when `now_us` is at or past the absolute deadline, wrap-safe. */
static uint8_t bootloader_runtime_due(uint32_t now_us, uint32_t deadline_us)
{
    return (uint8_t)((uint32_t)(now_us - deadline_us) < 0x80000000ul ? 1u
                                                                    : 0u);
}

/*
 * 1 only when `now_us` is strictly past the deadline, wrap-safe.  The
 * identification window lasts `duration_100ms` whole 100 ms units, so the LED
 * is still blinking on the last microsecond of the window; the delayed
 * announcement uses the inclusive form above, because a delay of N us has
 * elapsed at N us.
 */
static uint8_t bootloader_runtime_past(uint32_t now_us, uint32_t deadline_us)
{
    return (uint8_t)((uint32_t)((uint32_t)(now_us - deadline_us) - 1ul)
                             < 0x80000000ul
                         ? 1u
                         : 0u);
}

static void bootloader_runtime_led(bootloader_runtime_t *runtime, uint8_t on)
{
    runtime->led_on = (uint8_t)(on != 0u ? 1u : 0u);
    if (runtime->io != 0 && runtime->io->led_set != 0) {
        runtime->io->led_set(runtime->io->context, runtime->led_on);
    }
}

/*
 * One PROV_ANNOUNCE out of the door: this node's UID, its current address (0
 * while unassigned) and the mode that says which image is running.  Nothing is
 * transmitted when the encoder refuses the field combination, which happens for
 * an all-zero UID -- a part that cannot be identified must not announce.
 */
static uint8_t bootloader_runtime_send_announce(bootloader_runtime_t *runtime)
{
    escbus_prov_announce_t announce;
    uint8_t payload[ESCBUS_PROV_ANNOUNCE_LEN];
    uint8_t index;

    for (index = 0u; index < ESCBUS_PROV_UID_LEN; index++) {
        announce.uid[index] = runtime->local_uid[index];
    }
    announce.current_node = runtime->local_node;
    announce.mode = (uint8_t)(ESCBUS_PROV_MODE_BOOTLOADER
                               | (uint8_t)(runtime->prov_diag != 0u ? 0x80u : 0u));

    if (escbus_prov_encode_announce(&announce, payload,
                                    (uint8_t)ESCBUS_PROV_ANNOUNCE_LEN) == 0u) {
        return 0u;
    }
    if (bootloader_runtime_encode_frame(runtime, ESCBUS_TYPE_PROV_ANNOUNCE,
                                       bootloader_runtime_source(runtime),
                                       ESCBUS_ADDR_FC, runtime->prov_seq,
                                       payload,
                                       (uint8_t)ESCBUS_PROV_ANNOUNCE_LEN)
        == 0u) {
        return 0u;
    }
    runtime->prov_seq++;
    return bootloader_runtime_transmit(runtime);
}

/*
 * One PROV_ACK out of the door.  `assigned_node` is the address the flight
 * controller should use next: 0 for "unchanged/refused", the new address after
 * a successful assignment.
 */
static uint8_t bootloader_runtime_send_prov_ack(bootloader_runtime_t *runtime,
                                                uint8_t request, uint8_t status,
                                                uint8_t request_seq,
                                                uint8_t assigned_node)
{
    escbus_prov_ack_t ack;
    uint8_t payload[ESCBUS_PROV_ACK_LEN];
    uint8_t index;

    ack.request = request;
    ack.status = status;
    ack.request_seq = request_seq;
    for (index = 0u; index < ESCBUS_PROV_UID_LEN; index++) {
        ack.uid[index] = runtime->local_uid[index];
    }
    ack.assigned_node = assigned_node;

    if (escbus_prov_encode_ack(&ack, payload, (uint8_t)ESCBUS_PROV_ACK_LEN)
        == 0u) {
        return 0u;
    }
    if (bootloader_runtime_encode_frame(runtime, ESCBUS_TYPE_PROV_ACK,
                                       bootloader_runtime_source(runtime),
                                       ESCBUS_ADDR_FC, request_seq, payload,
                                       (uint8_t)ESCBUS_PROV_ACK_LEN) == 0u) {
        return 0u;
    }
    return bootloader_runtime_transmit(runtime);
}

/*
 * Rebuild the two objects that cache the node address after a successful
 * PROV_ASSIGN.
 *
 * The boot window is rebuilt only while it is still WAITING, and at its
 * original start time, so its embedded session learns the new address without
 * the assignment also extending the startup deadline.  A window that has
 * already latched a decision is left alone: an assignment must not undo a boot
 * decision that was made for the previous identity.
 */
static void bootloader_runtime_rebind_node(bootloader_runtime_t *runtime)
{
    escupdate_maint_adapter_init(runtime->local_node, runtime->local_uid,
                                &runtime->ops);
    if (runtime->window.state == BOOT_WINDOW_WAITING) {
        boot_window_init(&runtime->window, runtime->local_uid,
                         runtime->local_node, runtime->window.start_us,
                         bootloader_runtime_window_read, runtime);
    }
}

/*
 * Answer one provisioning request.  Returns 1 only when a frame was transmitted
 * (PROV_DISCOVER transmits nothing: it schedules the announcement).
 *
 * The request must be a flight-controller broadcast: an assigned node also
 * receives node-to-node broadcasts, and those are not provisioning requests.
 */
static uint8_t bootloader_runtime_handle_prov(bootloader_runtime_t *runtime,
                                             const escbus_frame_t *frame,
                                             uint32_t now_us)
{
    escbus_prov_discover_t discover;
    escbus_prov_identify_t identify;
    escbus_prov_assign_t assign;

    if (frame->src != ESCBUS_ADDR_FC || frame->dst != ESCBUS_ADDR_BROADCAST) {
        return 0u;
    }
    /* A part whose CHIPID reads as all zero cannot be told apart from any other
     * such part, so it must not announce, acknowledge or accept an identity. */
    if (escupdate_uid_is_zero(runtime->local_uid) != 0u) {
        return 0u;
    }

    switch (frame->type) {
    case ESCBUS_TYPE_PROV_DISCOVER:
        if (escbus_prov_decode_discover(frame->payload, frame->len, &discover)
            == 0u) {
            return 0u;
        }
        /* One slot-delayed announcement, driven from the scheduled poll: a
         * sibling node may be transmitting, and nothing here blocks.  prov_seq
         * is also the loader's "a PROV request was decoded" latch: the LED
         * shows it, because an absent announcement and an unsent one look the
         * same from the flight controller. */
        /* Answer immediately.  A slot-delayed announcement was scheduled here
         * and never reached the wire on hardware, while transmitting straight
         * from the decode path works; the delay exists only to spread six
         * responders, and the flight controller's window is far wider than the
         * frame. */
        runtime->prov_seq = (uint8_t)(runtime->prov_seq | 1u);
        return bootloader_runtime_send_announce(runtime);

    case ESCBUS_TYPE_PROV_IDENTIFY:
        if (escbus_prov_decode_identify(frame->payload, frame->len, &identify)
            == 0u) {
            return 0u;
        }
        /* Another node's identity: silence, not an error answer.  Answering
         * would tell the flight controller that a stranger is present. */
        if (escupdate_uid_matches(identify.uid, runtime->local_uid)
            == 0u) {
            return 0u;
        }
        runtime->identify_active = 1u;
        runtime->led_toggle_us = now_us;
        runtime->identify_until_us = (uint32_t)(
            now_us + (uint32_t)identify.duration_100ms
                    * BOOTLOADER_PROV_UNIT_US);
        bootloader_runtime_led(runtime, 1u);
        return bootloader_runtime_send_prov_ack(runtime,
                                               ESCBUS_TYPE_PROV_IDENTIFY,
                                               ESCBUS_PROV_STATUS_OK,
                                               frame->seq,
                                               runtime->local_node);

    case ESCBUS_TYPE_PROV_ASSIGN:
        if (escbus_prov_decode_assign(frame->payload, frame->len, &assign)
            == 0u) {
            return 0u;
        }
        if (escupdate_uid_matches(assign.uid, runtime->local_uid)
            == 0u) {
            return 0u;
        }
        /* Session-scoped binding only.  The node identity page at 0xFFFA00 was
         * written here and hung this part: the IAP erase either refused or left
         * the core stopped until a power cycle, and the record never became
         * durable either way.  The node number therefore lives in RAM for this
         * session and the flight controller holds the authoritative UID -> node
         * map.  The safety argument is unchanged: outputs are forced safe and
         * confirmed before the address is adopted. */
        if (bootloader_runtime_safe_outputs(runtime)
            != ESCUPDATE_MAINT_IO_DURABLE) {
            /* Surface the refusal in the next announcement: the acknowledge
             * may be lost, and a silent refusal is indistinguishable from a
             * frame that never arrived. */
            runtime->prov_diag = 1u;
            return bootloader_runtime_send_prov_ack(runtime,
                                                   ESCBUS_TYPE_PROV_ASSIGN,
                                                   ESCBUS_PROV_ERR_STATE,
                                                   frame->seq, 0u);
        }
        runtime->prov_diag = 0u;
        runtime->local_node = assign.new_node;
        bootloader_runtime_rebind_node(runtime);
        /* Encoded after the rebind, so src and assigned_node already carry the
         * new address: the flight controller learns where to send the next
         * unicast from this same frame. */
        return bootloader_runtime_send_prov_ack(runtime,
                                               ESCBUS_TYPE_PROV_ASSIGN,
                                               ESCBUS_PROV_STATUS_OK,
                                               frame->seq,
                                               runtime->local_node);

    default:
        return 0u;
    }
}

/*
 * Time-driven half of provisioning: the slot-delayed announcement and the
 * identification blink.  Both are scheduled, not triggered by a byte, which is
 * why this runs from the poll and not from the receive path.
 */
static void bootloader_runtime_service_prov(bootloader_runtime_t *runtime,
                                            uint32_t now_us)
{
    if (runtime->announce_pending != 0u
        && bootloader_runtime_due(now_us, runtime->announce_due_us) != 0u) {
        runtime->announce_pending = 0u;   /* one announcement per request */
        (void)bootloader_runtime_send_announce(runtime);
    }

    if (runtime->identify_active == 0u) {
        return;
    }
    if (bootloader_runtime_past(now_us, runtime->identify_until_us) != 0u) {
        runtime->identify_active = 0u;
        bootloader_runtime_led(runtime, 0u);
        return;
    }
    if ((uint32_t)(now_us - runtime->led_toggle_us)
        >= (uint32_t)BOOTLOADER_PROV_BLINK_HALF_US) {
        runtime->led_toggle_us = now_us;
        bootloader_runtime_led(runtime,
                               (uint8_t)(runtime->led_on == 0u ? 1u : 0u));
    }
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
    /*
     * Fail closed on an identity this engine cannot own: 0 (unassigned) and
     * 1..6 are the only two cases document §6.5 defines, and anything else is
     * treated as unassigned rather than trusted as a node address.
     */
    if (local_node != ESC_NODE_UNASSIGNED
        && (local_node < ESC_NODE_FIRST || local_node > ESC_NODE_LAST)) {
        runtime->local_node = (uint8_t)ESC_NODE_UNASSIGNED;
    } else {
        runtime->local_node = local_node;
    }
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
    runtime->announce_pending = 0u;
    runtime->identify_active = 0u;
    runtime->led_on = 0u;
    runtime->prov_seq = 0u;
    runtime->announce_due_us = now_us;
    runtime->identify_until_us = now_us;
    runtime->led_toggle_us = now_us;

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
    escupdate_maint_adapter_init(runtime->local_node, runtime->local_uid,
                                &runtime->ops);
    boot_window_init(&runtime->window, runtime->local_uid, runtime->local_node,
                     now_us, bootloader_runtime_window_read, runtime);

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
     * means the loader stays, so the maintenance stream keeps being served.
     *
     * An unassigned node is the exception: it keeps parsing, because the only
     * way it can ever get an address is a PROV frame, and a latched BOOT_APP
     * decision must not silence the provisioning channel. */
    state = boot_window_poll(&runtime->window, now_us);
    if (state == BOOT_WINDOW_BOOT_APP
        && bootloader_runtime_assigned(runtime) != 0u) {
        return 0u;
    }

    /* escbus_feed() already drops an R30 own-echo frame (src == self) and
     * answers ESCBUS_ERR_SELF, so no reply is produced for it here.  An
     * unassigned node passes ESCBUS_SELF_UNASSIGNED: it has no address, and 0
     * is the flight controller's. */
    status = escbus_feed(&runtime->rx, byte, &frame,
                         bootloader_runtime_self_addr(runtime));
    if (status != ESCBUS_OK) {
        return 0u;
    }

    /* Provisioning frames are answered by this engine, never by the
     * maintenance gate: they carry no session, no token and no flash request. */
    if (escbus_prov_is_type(frame.type) != 0u) {
        return bootloader_runtime_handle_prov(runtime, &frame, now_us);
    }

    result = escupdate_maint_adapter_handle(&frame, &ack);
    if (result != ESCUPDATE_MAINT_ADAPTER_ACK) {
        return 0u;
    }
    /* The ERASE answer is a progress answer when the window still has pages:
     * ACCEPTED with the count of erased pages in `series`.  A refused erase
     * keeps its BOOTLOADER_IAP_STEP_* code there instead (see bootloader_iap.h).
     */
    if (frame.type == ESCBUS_TYPE_MAINT_ERASE
        && ack.status == ESCBUS_MAINT_STATUS_ACCEPTED
        && escupdate_maint_adapter_erasing() != 0u) {
        ack.series = BOOTLOADER_IAP_ERASE_SERIES(
            bootloader_iap_erase_pages_done(&runtime->iap));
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

/*
 * One erased page and one ACK per poll, so the flight controller hears from the
 * node between pages instead of after the whole window.  A failed page answers
 * MAINT_ERR_IO with the step code and the gate is already locked down, so
 * nothing more is erased and every later request is refused with ERR_STATE.
 */
static uint8_t bootloader_runtime_service_erase(bootloader_runtime_t *runtime,
                                                uint32_t now_us)
{
    escbus_maint_ack_t ack;

    /* The adapter itself reports IGNORED when no erase is in flight, so this
     * does not need a second query of the same fact. */
    if (escupdate_maint_adapter_erase_step(&ack)
        != ESCUPDATE_MAINT_ADAPTER_ACK) {
        return 0u;
    }
    /* Pages still to erase: ACCEPTED with the count so far.  The page that
     * finished the window leaves the gate out of ERASING, and that answer
     * carries series 0 -- the terminal one.  A refused page needs nothing here:
     * bootloader_runtime_encode_ack() puts the failure step code in the same
     * byte for every ERASE answer whose status is MAINT_ERR_IO. */
    if (ack.status == ESCBUS_MAINT_STATUS_ACCEPTED) {
        ack.series = (escupdate_maint_adapter_erasing() != 0u)
            ? BOOTLOADER_IAP_ERASE_SERIES(
                  bootloader_iap_erase_pages_done(&runtime->iap))
            : 0u;
    }
    if (bootloader_runtime_encode_ack(runtime, &ack) == 0u) {
        /* Never put a malformed acknowledgement on the wire; lock down. */
        escupdate_maint_adapter_link_lost();
        return 0u;
    }
    runtime->last_activity_us = now_us;
    return bootloader_runtime_transmit(runtime);
}

/* ---- Scheduled poll ---- */

boot_window_state_t bootloader_runtime_poll(bootloader_runtime_t *runtime,
                                            uint32_t now_us)
{
    boot_window_state_t state;

    if (runtime == 0) {
        return BOOT_WINDOW_BOOT_LOADER;
    }

    /* Scheduled provisioning first: the slot-delayed announcement and the
     * identification blink are both deadlines, not reactions to a byte. */
    bootloader_runtime_service_prov(runtime, now_us);

    /* Then one page of an erase in progress, if any. */
    (void)bootloader_runtime_service_erase(runtime, now_us);

    state = boot_window_poll(&runtime->window, now_us);

    if (state == BOOT_WINDOW_BOOT_APP && runtime->maintenance == 0u
        && runtime->run_pending == 0u && runtime->handoff_done == 0u
        && bootloader_runtime_assigned(runtime) != 0u) {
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
