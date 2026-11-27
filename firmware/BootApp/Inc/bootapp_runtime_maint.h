/*
 * bootapp_runtime_maint.h
 *
 * The running AM32 application's maintenance entry: LOCK the outputs, answer
 * HELLO, and hand the node over to the bootloader on ENTER.
 *
 * Why this module exists at all: an application that is flying cannot accept
 * an update over its own flash path -- the erase would delete the code that is
 * executing.  The only safe route is for the application to stop driving,
 * record the accepted ENTER in the reset-surviving mailbox, and reset into the
 * bootloader, which then owns the flash and answers the ENTER the flight
 * controller is already waiting for.  This module is that decision; the
 * hardware lives behind injected callbacks.
 *
 * Boundary:
 *   - The input is an escbus_frame_t that the legacy ESC Bus parser already
 *     validated (CRC, version, source, destination).  Nothing here parses
 *     bytes, opens a UART, touches a register or writes flash.
 *   - Exactly four requests are answered: MAINT_LOCK, MAINT_HELLO,
 *     MAINT_ENTER and MAINT_ABORT.  ERASE, DATA, VERIFY, RUN and EXIT are
 *     refused with MAINT_ERR_STATE and never reach a flash callback: this
 *     image has no flashing code in it.
 *   - ENTER is the only request that produces no acknowledgement here.  It
 *     calls write_mailbox_and_reset(), which on the target records the mailbox
 *     at 0x7FE0 and resets into the bootloader; the bootloader generates the
 *     session token and sends MAINT_ACK(ENTER, ACCEPTED, token) itself.  An
 *     ACK from this side would either be a second answer for one request or a
 *     token this image does not own.
 *
 * Fail-closed rules:
 *   - init() starts UNLOCKED, because this module runs inside a normal
 *     application that has to be able to drive before anyone asks for
 *     maintenance.
 *   - LOCK latches `locked` before the safe-output callback is consulted, and
 *     ABORT never clears it.  Once the outputs have been handed to
 *     maintenance, only a reset returns the node to normal control -- the
 *     bootloader consumes the ENTER and does not boot this image again.
 *   - While `locked`, the caller must force zero throttle, call allOff(),
 *     clear the gate driver enable and ignore CTRL.  It must not send TEL
 *     either.  bootapp_runtime_maint_normal_allowed() is the one query that
 *     drives all of it.
 *   - A refused or failed transmit still leaves the node locked.  A lost ACK
 *     is a lost ACK, not a reason to resume driving.
 *
 * Wire rules inherited from the ESC Bus contract:
 *   - Only unicast requests from the flight controller are accepted
 *     (src = 0x0, dst = local node).  A broadcast is not a maintenance
 *     request, and a frame whose source is this node is this node's own echo
 *     on the shared bus, so it is dropped without an answer.
 *   - A malformed MAINT payload is dropped without an ACK (protocol section
 *     6.4.2); only a well-formed request produces an answer.
 *   - MAINT_ACK carries the request TYPE, the echoed request SEQ, this node's
 *     address, this node's UID for a successful HELLO, and zero everywhere the
 *     contract requires zero.
 */

#ifndef BOOTAPP_RUNTIME_MAINT_H
#define BOOTAPP_RUNTIME_MAINT_H

#include "bootloader_handoff.h"
#include "escbus.h"
#include "escupdate_protocol.h"

/* One whole ACK frame: 6-byte header + 14-byte ACK payload + 2-byte CRC. */
#define BOOTAPP_RUNTIME_MAINT_FRAME_LEN \
    (ESCBUS_HEADER_LEN + ESCBUS_MAINT_ACK_LEN + ESCBUS_CRC_LEN)

/*
 * Identification blink: 10 Hz, so the LED changes state every 50 ms, for the
 * duration PROV_IDENTIFY asked for (one 100 ms unit each).  The caller supplies
 * the microsecond clock; nothing here measures the pin.
 */
#define BOOTAPP_RUNTIME_MAINT_PROV_BLINK_HALF_US  50000ul
#define BOOTAPP_RUNTIME_MAINT_PROV_UNIT_US        100000ul

/*
 * Confirm that the drive outputs are zero, the motor is disarmed and
 * commutation is stopped.  Return nonzero only after forcing and reading that
 * state back.  A zero return keeps the node locked and refuses ENTER.
 */
typedef uint8_t (*bootapp_runtime_maint_safe_fn)(void *context)
    ESCUPDATE_C251_REENTRANT;

/*
 * Send one complete, already-framed ESC Bus frame.  Return nonzero only when
 * every byte left the device.  The frame buffer belongs to the caller and is
 * reused by the next call.
 */
typedef uint8_t (*bootapp_runtime_maint_tx_fn)(void *context,
                                               const uint8_t *bytes,
                                               uint8_t length)
    ESCUPDATE_C251_REENTRANT;

/*
 * Record the accepted ENTER in the reset-surviving mailbox and reset into the
 * bootloader.  On the target this does not return.  `uid` is this node's
 * seven CHIPID bytes, `nonce` is the accepted ENTER nonce and `frame_seq` is
 * the SEQ of the ENTER request the bootloader must acknowledge.
 */
typedef void (*bootapp_runtime_maint_enter_fn)(void *context, uint8_t node,
                                               const uint8_t uid[7],
                                               uint16_t nonce,
                                               uint8_t frame_seq)
    ESCUPDATE_C251_REENTRANT;

typedef struct bootapp_runtime_maint_ops {
    void *context;
    bootapp_runtime_maint_safe_fn confirm_safe_outputs;
    bootapp_runtime_maint_tx_fn tx_frame;
    bootapp_runtime_maint_enter_fn write_mailbox_and_reset;

    /*
     * PROV_ASSIGN: erase, program and read back the identity page
     * (esc_node_config_save on the target).  Return 1 only when the record was
     * read back byte for byte.  A null callback refuses every assignment with
     * PROV_ERR_FLASH: without a durable write, PROV_OK would be a lie.
     */
    uint8_t (*save_node_id)(void *context, uint8_t node_id)
        ESCUPDATE_C251_REENTRANT;

    /* PROV_IDENTIFY: drive the identification LED (P4.1): 1 = on. */
    void (*led_set)(void *context, uint8_t on) ESCUPDATE_C251_REENTRANT;
} bootapp_runtime_maint_ops_t;

typedef enum bootapp_runtime_maint_result {
    BOOTAPP_RUNTIME_MAINT_IGNORED = 0,  /* not for this node, echo or malformed */
    BOOTAPP_RUNTIME_MAINT_ACK_SENT = 1, /* one ACK frame was handed to tx_frame */
    BOOTAPP_RUNTIME_MAINT_ACK_FAILED = 2, /* encode or transmit failed */
    BOOTAPP_RUNTIME_MAINT_ENTER_REQUESTED = 3 /* mailbox written; reset follows */
} bootapp_runtime_maint_result_t;

typedef struct bootapp_runtime_maint {
    bootapp_runtime_maint_ops_t ops;
    uint8_t local_uid[7];
    uint8_t local_node;
    uint8_t identity_ok;   /* Node is 1..6 and the UID is not all zero */
    uint8_t locked;        /* maintenance owns the outputs until reset */
    uint8_t reply_seq;     /* this node's own frame sequence for its ACKs */
    uint8_t reply[BOOTAPP_RUNTIME_MAINT_FRAME_LEN];

    /* Drive state, reported by the caller (bootapp_runtime_maint_set_state).
     * PROV_IDENTIFY and PROV_ASSIGN are refused while either is set. */
    uint8_t armed;
    uint8_t running;

    /* Node provisioning (document §6.5), same shape as the loader's. */
    uint8_t announce_pending;
    uint8_t identify_active;
    uint8_t led_on;
    uint8_t prov_seq;
    uint32_t announce_due_us;
    uint32_t identify_until_us;
    uint32_t led_toggle_us;
} bootapp_runtime_maint_t;

/*
 * Start UNLOCKED.  `ops` may be null or contain null callbacks; the affected
 * request then fails closed (no ACK is transmitted and ENTER is refused).
 * `local_uid` may be null, which leaves the all-zero identity that refuses
 * HELLO and ENTER.
 */
void bootapp_runtime_maint_init(bootapp_runtime_maint_t *maint,
                                uint8_t local_node,
                                const uint8_t local_uid[7],
                                const bootapp_runtime_maint_ops_t *ops);

/* Model a reset: unlocked, ACK sequence back to zero, identity and ops kept. */
void bootapp_runtime_maint_reset(bootapp_runtime_maint_t *maint);

/* 1 once a LOCK or ABORT has latched maintenance control. */
uint8_t bootapp_runtime_maint_is_locked(
    const bootapp_runtime_maint_t *maint);

/*
 * 1 only while unlocked: the caller may apply CTRL frames and send TEL.
 * While this returns 0 the caller must force zero throttle, call allOff(),
 * clear the gate driver enable and suppress every outbound frame.
 */
uint8_t bootapp_runtime_maint_normal_allowed(
    const bootapp_runtime_maint_t *maint);

/*
 * Apply one pre-decoded legacy frame.  Returns ACK_SENT when an ACK was
 * transmitted, ENTER_REQUESTED when the mailbox was written and the reset
 * follows, ACK_FAILED when the ACK could not be encoded or sent, and IGNORED
 * for every frame this module does not answer.
 */
bootapp_runtime_maint_result_t bootapp_runtime_maint_handle(
    bootapp_runtime_maint_t *maint, const escbus_frame_t *frame);

/*
 * Report whether the application is armed or running, once per main-loop pass
 * and before any frame is applied.  PROV_IDENTIFY and PROV_ASSIGN are answered
 * with PROV_ERR_STATE while either is true: identifying a node or rewriting its
 * identity page is a maintenance action, never a flight action.
 */
void bootapp_runtime_maint_set_state(bootapp_runtime_maint_t *maint,
                                     uint8_t armed, uint8_t running);

/*
 * Apply one pre-decoded PROV frame at `now_us` (document §6.5).  Returns
 * ACK_SENT when a PROV_ACK frame was transmitted, ACK_FAILED when it could not
 * be encoded or sent, and IGNORED for every frame this module does not answer
 * (another node's UID, a non-broadcast, a malformed payload, an all-zero local
 * UID).  PROV_DISCOVER transmits nothing: it schedules the announcement that
 * bootapp_runtime_maint_tick() sends.
 *
 * `now_us` is free-running and modulo-2^32; only differences are compared.
 */
bootapp_runtime_maint_result_t bootapp_runtime_maint_handle_prov(
    bootapp_runtime_maint_t *maint, const escbus_frame_t *frame,
    uint32_t now_us);

/*
 * Scheduled half of provisioning: send the slot-delayed PROV_ANNOUNCE when it
 * comes due and drive the 10 Hz identification blink.  Call once per main-loop
 * pass, including passes with no received byte.
 */
void bootapp_runtime_maint_tick(bootapp_runtime_maint_t *maint,
                                uint32_t now_us);

/* 1 while the identification blink is running (diagnostics and tests). */
uint8_t bootapp_runtime_maint_identifying(
    const bootapp_runtime_maint_t *maint);

#endif /* BOOTAPP_RUNTIME_MAINT_H */
