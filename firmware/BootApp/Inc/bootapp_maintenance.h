/*
 * bootapp_maintenance.h
 *
 * C251-side maintenance entry for the experimental BootApp compile profile.
 *
 * This is the project integration boundary, not a maintenance product.  It
 * composes the real legacy ESC Bus byte parser (firmware/Src/escbus.c) with
 * the real typed maintenance adapter and gate
 * (firmware/Src/escupdate_maint_adapter.c over firmware/Src/escupdate_maint.c),
 * so the BootApp build compiles and links exactly the non-host sources the
 * host-tested loader transaction composes.
 *
 * What this module does:
 *   - owns one escbus_rx_t and consumes one byte per call;
 *   - hands every complete legacy frame to escupdate_maint_adapter_handle();
 *   - returns the typed escbus_maint_ack_t for a future transport to encode.
 *
 * What this module deliberately does not do:
 *   - no UART RX/TX register, no interrupt and no timer: the caller owns the
 *     transport, and no transport exists in this slice;
 *   - no IAP, flash, manifest, settings-page or boot-window access: null ops
 *     select the adapter's failing stubs, so every durable operation is
 *     refused;
 *   - no jump, reset or output/PWM/GPIO access;
 *   - no identity provisioning: a null local_uid leaves the all-zero
 *     placeholder identity, which the gate refuses for every operation;
 *   - no ACK encoding.  The typed ack is the seam; encoding and sending are a
 *     later transport decision and must not be duplicated here.
 *
 * Compact CTRL is not accepted: a compact frame has no TYPE/dst/LEN field and
 * the legacy parser cannot produce a frame from it.  This module must not be
 * wired into a compact-only node.
 */

#ifndef BOOTAPP_MAINTENANCE_H
#define BOOTAPP_MAINTENANCE_H

#include "escbus.h"
#include "escupdate_maint_adapter.h"

typedef enum bootapp_maintenance_result {
    BOOTAPP_MAINTENANCE_NONE = 0,     /* byte consumed, no complete frame */
    BOOTAPP_MAINTENANCE_IGNORED = 1,  /* frame complete, not a MAINT request */
    BOOTAPP_MAINTENANCE_ACK = 2       /* *ack holds the typed reply */
} bootapp_maintenance_result_t;

/*
 * Reset the parser and start the maintenance gate LOCKED.  local_node is the
 * ESC Bus unicast address (1..6); local_uid is the seven CHIPID bytes, or null
 * for the all-zero placeholder identity that the gate refuses.
 */
void bootapp_maintenance_init(uint8_t local_node, const uint8_t local_uid[7]);

/*
 * Consume one received byte.
 *
 * Returns ACK only when a complete, CRC-valid legacy frame addressed to this
 * node carried a MAINT request and *ack was filled.  Every other byte or frame
 * returns NONE or IGNORED.  No reply byte is produced or transmitted here.
 */
bootapp_maintenance_result_t bootapp_maintenance_feed(uint8_t byte,
                                                      escbus_maint_ack_t *ack);

/* Model a reboot: parser reset and gate LOCKED again, identity retained. */
void bootapp_maintenance_reset(void);

/* ESC Bus link loss/timeout: abort the session and stay LOCKED. */
void bootapp_maintenance_link_lost(void);

/* 1 only in NORMAL: the caller may apply normal CTRL frames. */
uint8_t bootapp_maintenance_normal_allowed(void);

/* 1 only in NORMAL: the caller may build and send TEL. */
uint8_t bootapp_maintenance_telemetry_allowed(void);

/* 1 while LOCKED: the caller must drive zero/disarmed outputs. */
uint8_t bootapp_maintenance_force_zero(void);

#endif /* BOOTAPP_MAINTENANCE_H */
