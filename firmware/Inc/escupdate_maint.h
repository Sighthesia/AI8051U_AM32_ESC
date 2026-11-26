/*
 * escupdate_maint.h
 *
 * Pure, host-testable maintenance-mode gate for the AI8051U BootApp.
 *
 * This module owns the safety policy that sits between already-decoded ESC Bus
 * maintenance requests and the Task 2 update session.  It contains no UART,
 * byte parser, wire TYPE, IAP register access, reset, motor or PWM access:
 *
 *   - The caller hands over typed escupdate_message_t values.  Address
 *     filtering of the frame header (src == FC, dst == local Node) and payload
 *     decoding stay in the ESC Bus layer.
 *   - UID, Node, nonce, token, sequence and offset admission is delegated to
 *     the real Task 2 escupdate_session_accept() on the embedded session, so
 *     this module never keeps a second copy of those rules.
 *   - ERASE/DATA/VERIFY/RUN only advance the session after an injected
 *     durable-operation callback has completed and confirmed its own readback.
 *     A failed or absent callback aborts the session; this module never
 *     reports an operation as accepted on trust.
 *   - Normal CTRL and TEL are represented only as policy queries.  The caller
 *     must suppress both while the gate is LOCKED and must drive zero/disarmed
 *     outputs when force_zero() is set.  No motor or UART code is called here.
 *
 * Fail-closed rules:
 *   - init() and reset() start LOCKED.  A volatile gate cannot prove that a
 *     previous MAINT_EXIT happened, so a reset never restores normal control.
 *   - MAINT_LOCK always wins: it latches LOCKED, aborts any session and clears
 *     the fresh-handshake marker.  It is acknowledged only after the
 *     safe_outputs callback confirms zero/disarmed/stopped outputs.
 *   - ABORT, link loss/timeout, a failed durable operation and reset all stay
 *     LOCKED.  They clear the handshake marker, so an EXIT after any of them is
 *     refused until a new LOCK+ENTER handshake succeeds.
 *   - EXIT is the only operation that restores NORMAL.  It requires LOCKED,
 *     a fresh accepted ENTER, a session that has not started an update
 *     operation, and a successful safe_outputs confirmation.  It is not a
 *     replacement for ABORT.
 *
 * Compact CTRL limitation (unchanged, not solved here):
 *   A compact CTRL frame (B5 EC, 12 bytes) has no TYPE, node or LEN field.
 *   Only the legacy ESC Bus parser can dispatch maintenance frames; compact
 *   nodes cannot receive MAINT_LOCK or any other maintenance request.  How a
 *   single byte stream could carry both formats is an explicit runtime
 *   blocker in docs/ESC_BUS_PROTOCOL.md section 6.4.7.  This module does not
 *   accept compact frames, does not add compact maintenance framing, and must
 *   not be wired into a compact-only node.
 *
 * Caller/transport responsibilities (provided later, not by this module):
 *   - Feed only requests that escbus_maint_request_for_me() accepted.
 *   - Generate the random nonzero ENTER token; this module never creates one.
 *   - Translate wire DATA offset (app-relative) to the Task 2 absolute offset
 *     by adding ESCUPDATE_APP_ORIGIN before calling accept().
 *   - Implement the callbacks over the product IAP path.  A callback returns
 *     DURABLE only after the bytes are written and read back; a read-only
 *     verify callback reports read completion separately from the CRC value,
 *     because zero is a valid CRC.
 *   - Honour normal_allowed()/telemetry_allowed()/force_zero() every pass.
 *     The gate does not write the throttle, armed state or TEL itself.
 */

#ifndef ESCUPDATE_MAINT_H
#define ESCUPDATE_MAINT_H

#include "escupdate_protocol.h"

/*
 * Durable-operation result.  DURABLE means the callback completed its own
 * write/erase and readback check; a callback must return FAILED for a queued,
 * partial, unconfirmed or failed operation.  There is deliberately no
 * "accepted" middle state: this gate only reports progress after the callback
 * says the durable boundary is behind it.
 */
typedef enum escupdate_maint_io_result {
    ESCUPDATE_MAINT_IO_FAILED = 0,
    ESCUPDATE_MAINT_IO_DURABLE = 1
} escupdate_maint_io_result_t;

/*
 * Force zero/disarmed/stopped outputs and confirm it.  Called before a LOCK
 * is acknowledged and again before EXIT restores normal control.  Return
 * DURABLE only when every output is zero, the motor is disarmed and
 * commutation is stopped.
 */
typedef escupdate_maint_io_result_t (*escupdate_maint_safe_fn)(void *context)
    ESCUPDATE_C251_REENTRANT;

/*
 * Invalidate the manifest and start erasing the application window.
 * image_crc32 is the expected full-image CRC carried by ERASE;
 * target_origin and image_abi are the already-checked declaration that the
 * pending manifest must record.
 *
 * The erase is staged: one call erases at most one page, so the caller can
 * answer the flight controller between pages instead of going silent for the
 * whole window.  Return DURABLE only when the page erased and read back, and
 * set *done to 1 only when **no page is left**; *done == 0 means the window is
 * still being erased and the gate is still in ESCUPDATE_STATE_ERASING.  The
 * caller then advances it with escupdate_maint_erase_step().
 */
typedef escupdate_maint_io_result_t (*escupdate_maint_erase_fn)(
    void *context, uint16_t image_length, uint32_t image_crc32,
    uint32_t target_origin, uint16_t image_abi, uint8_t *done)
    ESCUPDATE_C251_REENTRANT;

/*
 * Program exactly `length` bytes at the absolute application address and read
 * them back.  Return DURABLE only after the write and its readback succeeded.
 */
typedef escupdate_maint_io_result_t (*escupdate_maint_write_fn)(
    void *context, uint32_t address, const uint8_t *bytes, uint16_t length)
    ESCUPDATE_C251_REENTRANT;

/*
 * Read the complete declared application image and compute its CRC32.  Return
 * DURABLE only when every requested byte was read; write the computed CRC to
 * *actual_crc32.  Zero is a valid CRC, so read completion cannot be inferred
 * from the value.
 */
typedef escupdate_maint_io_result_t (*escupdate_maint_verify_fn)(
    void *context, uint16_t image_length, uint32_t *actual_crc32)
    ESCUPDATE_C251_REENTRANT;

/*
 * Write the committed 24-byte manifest last and decode its full readback.
 * Return DURABLE only after the readback decodes as a committed record for
 * this image length, CRC, target origin and image ABI.
 */
typedef escupdate_maint_io_result_t (*escupdate_maint_commit_fn)(
    void *context, uint16_t image_length, uint32_t image_crc32,
    uint32_t target_origin, uint16_t image_abi) ESCUPDATE_C251_REENTRANT;

/*
 * Re-confirm that the committed manifest is readable and valid before RUN is
 * acknowledged.  This is the pre-jump boundary; the caller performs the jump
 * only after the ACK has been sent.
 */
typedef escupdate_maint_io_result_t (*escupdate_maint_run_fn)(void *context)
    ESCUPDATE_C251_REENTRANT;

/*
 * Durable-operation callbacks.  Every member is declared with
 * ESCUPDATE_C251_REENTRANT because escupdate_maint.c calls it indirectly with
 * arguments that do not fit in the C251 argument registers; an implementation
 * assigned here must spell the same macro.  With no ops, or with a null
 * callback, the affected operation fails closed.
 */
typedef struct escupdate_maint_ops {
    void *context;
    escupdate_maint_safe_fn safe_outputs;
    escupdate_maint_erase_fn erase_app;
    escupdate_maint_write_fn write_chunk;
    escupdate_maint_verify_fn verify_app;
    escupdate_maint_commit_fn commit_manifest;
    escupdate_maint_run_fn confirm_run;
} escupdate_maint_ops_t;

typedef enum escupdate_maint_mode {
    ESCUPDATE_MAINT_LOCKED = 0,   /* fail-closed; normal CTRL/TEL refused */
    ESCUPDATE_MAINT_NORMAL = 1    /* handshake + explicit EXIT completed */
} escupdate_maint_mode_t;

/*
 * Gate result.  The Task 2 results map one-to-one except ERR_OPERATION, which
 * means a required durable callback was absent or returned FAILED.  The
 * session is LOCKED after every error.
 *
 * Wire mapping for the Task 4 runtime (the gate itself carries no TYPE):
 *   OK for LOCK/ENTER/ERASE/DATA/ABORT/EXIT -> ACCEPTED
 *   OK for VERIFY                           -> VERIFIED
 *   OK for RUN                              -> COMMITTED
 *   ERR_*                                   -> the matching MAINT_ERR_*;
 *   ERR_DECLARATION                         -> MAINT_ERR_DECLARATION (0x1C);
 *   ERR_OPERATION                           -> MAINT_ERR_IO (0x1D), because a
 *   missing/failed durable callback is not a state violation; never a success.
 */
typedef enum escupdate_maint_result {
    ESCUPDATE_MAINT_OK = 0,
    ESCUPDATE_MAINT_ERR_KIND,
    ESCUPDATE_MAINT_ERR_NODE,
    ESCUPDATE_MAINT_ERR_UID,
    ESCUPDATE_MAINT_ERR_STATE,
    ESCUPDATE_MAINT_ERR_NONCE,
    ESCUPDATE_MAINT_ERR_TOKEN,
    ESCUPDATE_MAINT_ERR_SEQUENCE,
    ESCUPDATE_MAINT_ERR_OFFSET,
    ESCUPDATE_MAINT_ERR_LENGTH,
    ESCUPDATE_MAINT_ERR_RANGE,
    ESCUPDATE_MAINT_ERR_CRC,
    ESCUPDATE_MAINT_ERR_MANIFEST,
    ESCUPDATE_MAINT_ERR_DECLARATION,
    ESCUPDATE_MAINT_ERR_OPERATION
} escupdate_maint_result_t;

typedef struct escupdate_maint {
    escupdate_session_t session;
    escupdate_maint_ops_t ops;
    escupdate_maint_mode_t mode;
    uint8_t handshake;    /* a fresh ENTER was accepted after the last lock/abort/loss */
    uint8_t identity_ok;  /* UID is nonzero and Node is 1..6 */
    /* Set when VERIFY was admitted and acknowledged as progress only.  The read
     * and the manifest commit then run from the poll loop: a whole-image CRC
     * takes longer than the answer window the flight controller allows. */
    uint8_t verify_pending;
} escupdate_maint_t;

/*
 * Start LOCKED.  The embedded Task 2 session starts UNLOCKED, so the first
 * ENTER requires an external LOCK, exactly like the Task 2 API.  ops may be
 * null or contain null callbacks; the affected operations then fail closed.
 */
void escupdate_maint_init(escupdate_maint_t *gate,
                          const uint8_t local_uid[7],
                          uint8_t local_node,
                          const escupdate_maint_ops_t *ops);

/*
 * Model a reboot: volatile session/handshake state is cleared, the gate starts
 * LOCKED again and the stored ops callbacks are kept.  This is intentionally
 * not a way to restore normal control.
 */
void escupdate_maint_reset(escupdate_maint_t *gate);

escupdate_maint_mode_t escupdate_maint_mode(const escupdate_maint_t *gate);
const escupdate_session_t *escupdate_maint_session(
    const escupdate_maint_t *gate);

/* 1 only in NORMAL: the caller may apply normal CTRL frames. */
uint8_t escupdate_maint_normal_allowed(const escupdate_maint_t *gate);

/* 1 only in NORMAL: the caller may build and send TEL. */
uint8_t escupdate_maint_telemetry_allowed(const escupdate_maint_t *gate);

/* 1 while LOCKED: the caller must drive zero/disarmed outputs. */
uint8_t escupdate_maint_force_zero(const escupdate_maint_t *gate);

/*
 * Identity probe.  Checks the exact local Node and the exact seven-byte UID.
 * It never changes the gate or session state, and is allowed before LOCK.
 * An all-zero local identity, an all-zero request UID or any mismatch fails.
 */
escupdate_maint_result_t escupdate_maint_hello(escupdate_maint_t *gate,
                                               uint8_t node,
                                               const uint8_t uid[7]);

/*
 * Apply one typed Task 2 message.
 *
 * chunk/chunk_len are used only for DATA; for every other kind chunk_len must
 * be zero.  DATA requires a non-null chunk whose length equals msg->length
 * (1..ESCUPDATE_MAX_CHUNK_BYTES).  msg->offset is the Task 2 absolute
 * application address, not the relative wire offset.
 *
 * Only LOCK and HELLO are accepted while NORMAL.  ENTER/ERASE/DATA/VERIFY/RUN/
 * ABORT require LOCKED, and every update operation additionally requires a
 * fresh accepted ENTER (handshake).  A successful VERIFY returns only after
 * the CRC readback and the committed-manifest readback both succeeded; a
 * successful RUN returns only after confirm_run() re-confirmed the committed
 * record.  On every failure the session is LOCKED and the handshake marker is
 * cleared, so the caller must start again with LOCK.
 */
escupdate_maint_result_t escupdate_maint_accept(
    escupdate_maint_t *gate,
    const escupdate_message_t *msg,
    const uint8_t *chunk,
    uint8_t chunk_len,
    uint16_t issued_token);

/*
 * 1 while an accepted ERASE has pages left to erase.  This is exactly the
 * session state ESCUPDATE_STATE_ERASING: the first page moves the session there
 * and only the page that completes the window moves it to RECEIVING, so a
 * separate flag would be a second spelling of the same fact.  The caller must
 * keep calling escupdate_maint_erase_step() until *done reports 1; DATA and
 * every other update request are refused with ERR_STATE in the meantime.
 */
uint8_t escupdate_maint_erasing(const escupdate_maint_t *gate);

/* VERIFY admitted, terminal answer still owed. */
uint8_t escupdate_maint_verifying(const escupdate_maint_t *gate);

/* Run the deferred VERIFY: read the image, compare its CRC and commit the
 * manifest.  Returns the same result the synchronous path used to return, and
 * clears the pending flag.  Call only while escupdate_maint_verifying() is 1. */
escupdate_maint_result_t escupdate_maint_verify_step(escupdate_maint_t *gate);

/*
 * Advance a staged erase by one page.  *done is set to 1 when the last page
 * completed, which is also the moment the session moves to RECEIVING.  A
 * failed page locks the gate down (session aborted to LOCKED, handshake
 * cleared) and returns ERR_OPERATION; no further page is erased afterwards.
 * With no erase in progress this returns ERR_STATE and touches nothing.
 */
escupdate_maint_result_t escupdate_maint_erase_step(escupdate_maint_t *gate,
                                                    uint8_t *done);

/*
 * Explicit maintenance exit.  Legal only in LOCKED with a fresh accepted
 * ENTER, no update operation started (session ACTIVE) and a successful
 * safe_outputs confirmation.  On success the session is aborted back to
 * LOCKED, the token is dropped and the gate becomes NORMAL.
 */
escupdate_maint_result_t escupdate_maint_exit(escupdate_maint_t *gate,
                                              uint8_t node);

/*
 * ESC Bus link timeout/loss event.  While LOCKED this aborts any session and
 * clears the handshake marker; the gate stays LOCKED.  While NORMAL it is a
 * no-op because normal CTRL timeout recovery is owned by the existing ESC Bus
 * application path.  This function never restores normal control.
 */
escupdate_maint_result_t escupdate_maint_link_lost(escupdate_maint_t *gate);

/* Bench diagnostic: 0 none, 1 gate latched (mode/handshake), 2 declaration,
 * 3 session refused, 4 action mismatch.  Set by the ERASE admission path and
 * cleared once it has been reported on the wire. */
extern unsigned char escupdate_maint_last_reject;

#endif /* ESCUPDATE_MAINT_H */
