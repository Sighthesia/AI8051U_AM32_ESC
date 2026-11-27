/*
 * loader_transaction.h
 *
 * Host-only composition of one complete loader maintenance transaction.
 *
 * The loader already has four separately tested pieces: the legacy ESC Bus byte
 * parser, the typed maintenance adapter, the startup boot window and the RAM
 * IAP model.  This module connects them with no second codec and no second
 * session state, so a sequence of wire bytes can be driven through the real
 * parser into the real typed gate, answered with real ACK bytes, and recorded
 * against the real manifest/erase/write sequencing.
 *
 * It is an alternative, independently acceptable implementation: nothing in
 * firmware/Bootloader is compiled differently, this file never enters a
 * firmware target, and it embeds the host-only iap_model_t.
 *
 * What is real, not modeled here:
 *   - Bytes -> frame: escbus_feed() from firmware/Src/escbus.c, including the
 *     CRC-16 check, version check, R30 self-drop and unicast/broadcast address
 *     filter.  Compact CTRL bytes have no TYPE/dst/LEN and cannot reach this
 *     path.
 *   - Frame -> typed gate: escupdate_maint_adapter_handle() from
 *     firmware/Src/escupdate_maint_adapter.c.  Node, UID, nonce, token,
 *     sequence, offset, range and durable-operation admission are the product
 *     rules; this module keeps no copy of them.
 *   - ACK bytes: escbus_maint_encode_ack() plus the legacy header and CRC-16.
 *     The encoded frame is handed out as bytes; this module writes no UART.
 *   - Startup policy: boot_window_poll() / boot_window_accept_message() from
 *     firmware/Bootloader/Src/boot_window.c.  The window is informed only
 *     about the LOCK/ENTER the gate itself accepted, and its decision is the
 *     transaction's only boot permission.
 *   - Durable storage: iap_model_t.  A callback returns DURABLE only after the
 *     model reported the erase/program and a readback of the same bytes, so an
 *     ACK never claims an operation the model refused.
 *
 * Fail-closed rules:
 *   - The idle-high deadline is evaluated on every poll, including polls with
 *     no received byte at all; there is no "wait for the next start bit" path.
 *     At or after BOOT_WINDOW_TIMEOUT_US the window latches one decision.  A
 *     BOOT_APP decision is final: no maintenance frame is parsed or answered
 *     after it.  A BOOT_LOADER decision means "stay in the loader", so the
 *     maintenance stream keeps being served there while the window itself
 *     stays latched and is never fed again.
 *   - An ENTER the gate refused never holds the window.  If the gate accepted
 *     an ENTER but the window did not hold, the session is aborted, the ACK is
 *     dropped and the node stays LOCKED.
 *   - LOCK, ABORT, link loss/timeout and a power cycle never restore normal
 *     control: normal_allowed() stays 0 and force_zero() stays 1 until a fresh
 *     LOCK+ENTER and an explicit MAINT_EXIT with a successful safe-output
 *     confirmation.
 *   - A failed ERASE/DATA/VERIFY/RUN callback aborts the session; the reply is
 *     the matching failure status and no success status is produced.
 *
 * What this module does not do:
 *   - No UART, GPIO, timer, interrupt, reset, ISP or flash register access, and
 *     no port is opened.  The caller owns the transport.
 *   - No jump to the application.  loader_transaction_run_permitted() is a
 *     model-level permission produced by a COMMITTED RUN reply, and the boot
 *     window's BOOT_APP is a permission too; neither transfers control.
 *   - No active-session timeout policy.  The caller injects the loss/timeout
 *     event through loader_transaction_link_lost().
 *   - No persistent maintenance lock.  loader_transaction_power_cycle() models
 *     a reboot: flash bytes stay, the volatile session and the IAP permission
 *     latch are cleared, and the boot window reopens.
 *   - No electrical, timing, endurance or silicon claim.  The RAM model proves
 *     ordering only; the settings page is preserved by this model, not by
 *     measured silicon.
 *
 * One node per process: the typed adapter keeps its gate in file scope, so a
 * process models exactly one ESC.  init() resets it.
 */

#ifndef LOADER_TRANSACTION_H
#define LOADER_TRANSACTION_H

#ifndef ESCUPDATE_HOST_TEST
#error "loader_transaction.h is host-test only; define ESCUPDATE_HOST_TEST"
#endif

#include "boot_window.h"
#include "escbus.h"
#include "escupdate_maint_adapter.h"
#include "iap_model.h"

typedef struct loader_transaction {
    escbus_rx_t rx;                 /* real legacy receive state machine */
    boot_window_t window;           /* real startup window policy */
    iap_model_t model;              /* RAM IAP surface and durable boundary */
    escupdate_maint_ops_t ops;      /* callbacks the typed gate stores */
    uint8_t local_uid[7];
    uint8_t local_node;
    uint16_t generation;            /* pending/committed record generation */
    uint8_t reply[ESCBUS_MAX_FRAME];/* one encoded MAINT_ACK frame */
    uint8_t reply_len;              /* 0 = nothing pending */
    uint8_t run_permitted;          /* set only by a COMMITTED RUN reply */
} loader_transaction_t;

/*
 * Blank flash, UNLOCKED typed session, LOCKED maintenance gate and a fresh
 * boot window opened at now_us.  A null local_uid leaves the identity all
 * zero, which the gate refuses for every operation.
 */
void loader_transaction_init(loader_transaction_t *transaction,
                             const uint8_t local_uid[7],
                             uint8_t local_node,
                             uint32_t now_us);

/*
 * Scheduled poll.  Call on every main-loop pass, including passes with no
 * received byte and an idle-high bus; that scheduled call is what expires the
 * window.  Returns the window state, which is also the transaction's state.
 */
boot_window_state_t loader_transaction_poll(loader_transaction_t *transaction,
                                            uint32_t now_us);

/*
 * Feed one received byte.
 *
 * Returns 1 when a reply frame is pending in the transaction, 0 otherwise.
 * The deadline is evaluated before the byte is parsed.  After a BOOT_APP
 * decision the byte is dropped without a reply; after a BOOT_LOADER decision
 * the maintenance stream is still parsed and answered, because that decision
 * only means the loader stays in place.  The reply is built only from the
 * gate's own ACK fields; if the ACK encoder refuses that field combination,
 * nothing is queued and the session is locked.
 */
uint8_t loader_transaction_feed(loader_transaction_t *transaction,
                                uint8_t byte,
                                uint32_t now_us);

/*
 * Copy the pending reply frame into out and clear it.  Returns the frame
 * length, or 0 when nothing is pending or capacity is too small (the reply
 * stays pending in the second case).  The caller owns the transport, so it must
 * take the reply before feeding the next frame; a real sender with a queue
 * would own that buffering instead.
 */
uint8_t loader_transaction_take_reply(loader_transaction_t *transaction,
                                      uint8_t *out,
                                      uint8_t capacity);

/* 1 only in NORMAL: the caller may apply normal CTRL frames. */
uint8_t loader_transaction_normal_allowed(
    const loader_transaction_t *transaction);

/* 1 only in NORMAL: the caller may build/send TEL. */
uint8_t loader_transaction_telemetry_allowed(
    const loader_transaction_t *transaction);

/* 1 while LOCKED: the caller must drive zero/disarmed outputs. */
uint8_t loader_transaction_force_zero(const loader_transaction_t *transaction);

/*
 * 1 only after a RUN reply was COMMITTED, i.e. the committed manifest was
 * re-read and decoded for this image.  This module performs no jump; a caller
 * that starts the application does so after sending that ACK.  The permission
 * is cleared by init, by a power cycle and by every manifest invalidation
 * (ERASE), so it can never outlive the image it was granted for.
 */
uint8_t loader_transaction_run_permitted(
    const loader_transaction_t *transaction);

/*
 * ESC Bus link loss or active-session timeout: abort the session, drop any
 * pending reply and stay LOCKED.  Never restores normal control.
 */
void loader_transaction_link_lost(loader_transaction_t *transaction);

/*
 * Model a reboot.  Flash bytes (app, pending/committed record, settings page)
 * are kept; the volatile session, the pending reply, the run permission and
 * the IAP permission latch are cleared; the boot window reopens at now_us.
 */
void loader_transaction_power_cycle(loader_transaction_t *transaction,
                                    uint32_t now_us);

#endif /* LOADER_TRANSACTION_H */
