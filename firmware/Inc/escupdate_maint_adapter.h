/*
 * escupdate_maint_adapter.h
 *
 * Typed maintenance-request adapter between an already-decoded legacy ESC Bus
 * frame and the pure escupdate_maint_* gate.
 *
 * Scope and limits:
 *   - The input is an escbus_frame_t that the legacy ESC Bus parser has
 *     already validated (CRC, version, source, destination).  This module
 *     performs no byte parsing, UART access, IAP access, reset, jump or motor
 *     control.
 *   - Only MAINT request types 0x08..0x10 addressed to the local node are
 *     dispatched.  Broadcast, node-to-node and non-MAINT frames are ignored.
 *   - The compact CTRL format has no TYPE, node or LEN field, so this adapter
 *     cannot be used on a compact-only node.  It is a compile error to build
 *     it with ESC_BUS_COMPACT_CTRL enabled.
 *   - Identity, nonce, token, sequence and offset admission stays in the Task
 *     2 session reached through escupdate_maint_accept().  The adapter checks
 *     only the frame/payload node match and the HELLO identity probe itself.
 *   - The adapter owns a default set of callbacks that return
 *     ESCUPDATE_MAINT_IO_FAILED for every durable operation, including the
 *     safe-output confirmation.  Passing no ops therefore leaves LOCK, ERASE,
 *     DATA, VERIFY, RUN and EXIT refused.  Real output and IAP integration
 *     must inject escupdate_maint_ops_t built over the product paths.
 *   - The default callbacks are stubs.  They are not a claim that output is
 *     zero, that flash is durable, or that an application can be started.
 *
 * Failure policy:
 *   - A reset starts LOCKED and keeps it that way.  A link loss or timeout
 *     while maintenance is active aborts the session and stays LOCKED.  The
 *     only route back to NORMAL is a fresh LOCK+ENTER handshake followed by an
 *     explicit EXIT with a successful safe-output callback.
 *   - While LOCKED, the caller must drive zero/disarmed outputs and must not
 *     apply CTRL or send TEL.  Query normal_allowed(), telemetry_allowed() and
 *     force_zero() on every pass; this module cannot enforce them itself.
 *   - No code path reports a flash operation as completed before the injected
 *     callback returned DURABLE.  With the default stubs no success status is
 *     produced for ERASE, DATA, VERIFY or RUN.
 *
 * ENTER token:
 *   The adapter mixes the local node/UID, the request nonce and a monotonic
 *   counter into a nonzero 16-bit token.  This is a protocol token, not a
 *   cryptographic secret: the software-only profile has no hardware entropy
 *   source.  A real port should replace it with a hardware-backed source.
 *
 * ACK context:
 *   The generated escbus_maint_ack_t carries the request TYPE, the matching
 *   request SEQ, the local node, DATA's sequence low byte, the ENTER-issued /
 *   session token per the wire rules, and UID only for successful HELLO or
 *   ENTER.  Callers still have to encode it with escbus_maint_encode_ack()
 *   and send it from the transport.
 */

#ifndef ESCUPDATE_MAINT_ADAPTER_H
#define ESCUPDATE_MAINT_ADAPTER_H

#include "escbus.h"
#include "escupdate_maint.h"

#if defined(ESC_BUS_COMPACT_CTRL) && ESC_BUS_COMPACT_CTRL
#error "escupdate_maint_adapter requires legacy frames; compact CTRL has no TYPE/dst/LEN"
#endif

typedef enum escupdate_maint_adapter_result {
    ESCUPDATE_MAINT_ADAPTER_IGNORED = 0,  /* not dispatched; *ack untouched */
    ESCUPDATE_MAINT_ADAPTER_ACK = 1       /* *ack holds the reply to send */
} escupdate_maint_adapter_result_t;

/*
 * Start LOCKED.  local_node is the unicast address (1..6) and local_uid is
 * the seven CHIPID bytes.  ops may be null; null selects the failing stubs.
 * Individual null callbacks inside a non-null ops are also fail-closed in the
 * gate.
 */
void escupdate_maint_adapter_init(uint8_t local_node,
                                  const uint8_t local_uid[7],
                                  const escupdate_maint_ops_t *ops);

/* Model a reboot: session and handshake cleared, gate LOCKED, ops retained. */
void escupdate_maint_adapter_reset(void);

/* Link loss/timeout while maintenance is active: stay LOCKED, clear handshake. */
void escupdate_maint_adapter_link_lost(void);
void escupdate_maint_adapter_timeout(void);

/* 1 only in NORMAL: the caller may apply normal CTRL frames. */
uint8_t escupdate_maint_adapter_normal_allowed(void);

/* 1 only in NORMAL: the caller may build/send TEL. */
uint8_t escupdate_maint_adapter_telemetry_allowed(void);

/*
 * Staged ERASE, driven from the caller's poll loop.
 *
 * escupdate_maint_erasing() is 1 while an accepted ERASE still has pages to
 * erase.  The caller then calls escupdate_maint_adapter_erase_step() once per
 * poll and transmits the returned ACK: the same request TYPE and request SEQ as
 * the ERASE it is answering, status ACCEPTED (or MAINT_ERR_IO on a failed
 * page), the session token and no UID.  The `series` byte is left at 0 for the
 * caller, which is the only layer that knows the page count or the failure
 * step; see BOOTLOADER_IAP_ERASE_SERIES in bootloader_iap.h for the two
 * meanings.
 */
/* Clear a typed message to its defaults.  Exported because the loader engine
 * builds the same escupdate_message_t values and two byte-identical copies of
 * this initialiser were being linked into a window that has no room for one. */
void escupdate_maint_adapter_clear_message(escupdate_message_t *msg);

uint8_t escupdate_maint_adapter_erasing(void);

/* Run the deferred VERIFY once.  IGNORED when no VERIFY is pending, so the
 * poll loop can call it unconditionally next to the erase step. */
escupdate_maint_adapter_result_t escupdate_maint_adapter_verify_step(
    escbus_maint_ack_t *ack);

escupdate_maint_adapter_result_t escupdate_maint_adapter_erase_step(
    escbus_maint_ack_t *ack);

/* 1 while LOCKED: the caller must drive zero/disarmed outputs. */
uint8_t escupdate_maint_adapter_force_zero(void);

/*
 * Dispatch one pre-decoded legacy frame.
 *
 * Returns ACK when the frame is a MAINT request for this node and *ack was
 * filled.  Returns IGNORED for every other frame, including malformed MAINT
 * payloads (wire contract section 6.4.2 requires those to be dropped without
 * an ACK) and calls made before init/reset.
 */
escupdate_maint_adapter_result_t escupdate_maint_adapter_handle(
    const escbus_frame_t *frame, escbus_maint_ack_t *ack);

#endif /* ESCUPDATE_MAINT_ADAPTER_H */
