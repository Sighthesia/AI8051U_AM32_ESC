/*
 * bootloader_iap_c251.h
 *
 * Physical C251 IAP backend for bootloader_iap.c.
 *
 * bootloader_iap.c owns the address policy and the durable sequencing; this
 * module is only the byte-level command driver behind the injected
 * bootloader_iap_flash_t.  It contains no manifest, no session, no frame, no
 * UART and no jump.
 *
 * Hardware rules, from the AI8051U manual chapter 20 ("EEPROM/IAP") and the
 * EEPROM-partition-0 configuration documented in docs/FLASHING.md section 5:
 *
 *   - The device is flashed with a zero-byte EEPROM partition, so the whole
 *     64 KiB is code flash and is addressed by the 24-bit IAP_ADDRE/H/L
 *     registers as 0xFFxxxx.
 *   - One erase covers BOOTLOADER_IAP_PAGE_BYTES (512) bytes and requires a
 *     page-aligned address.  Program is one byte per trigger.
 *   - IAP_CONTR.IAPEN must be set before a command and cleared afterwards.
 *     A command is started by the 0x5A/0xA5 trigger handshake; the CPU does
 *     not return from the trigger until the operation finished.
 *   - IAP_CONTR.CMD_FAIL is a sticky, software-cleared failure flag.  It is
 *     cleared immediately before the trigger and polled afterwards under the
 *     bounded wait of BOOTLOADER_IAP_C251_FAIL_POLLS.  An unbounded wait
 *     (`while (CMD_FAIL);`) spins forever on a rejected command, because
 *     nothing but software clears it -- the same defect the product's
 *     eeprom.c documents for its own bounded wait, and the reason this driver
 *     returns a failure the gate turns into ESCBUS_MAINT_ERR_IO instead of
 *     holding the erase callback open.
 *   - The enable span and the per-command write order follow the product's
 *     proven save_flash_nolib(): IAP_CONTR, IAP_CMD and the address first,
 *     CMD_FAIL cleared last, then the 0x5A/0xA5 handshake, then the bounded
 *     poll.
 *   - Interrupts stay off.  The loader runs with EA clear from reset to the
 *     hand-off, and this driver clears it again rather than restoring a
 *     caller's state, so a command can never be interleaved with an
 *     interrupt that touches flash.
 *
 * What is NOT proven here: erase/program atomicity, endurance, retention,
 * command timing on silicon and the behaviour of a power loss inside a
 * command.  Those remain bench measurements, not properties of this code.
 */

#ifndef BOOTLOADER_IAP_C251_H
#define BOOTLOADER_IAP_C251_H

#include "bootloader_iap.h"

/* IAP_CMD opcodes.  Idle is 0; these are the three commands this driver uses. */
#define BOOTLOADER_IAP_C251_CMD_READ     0x01u
#define BOOTLOADER_IAP_C251_CMD_PROGRAM  0x02u
#define BOOTLOADER_IAP_C251_CMD_ERASE    0x03u

/* Size of the EEPROM data area reserved by the ISP download option, and the
 * code-space address it starts at.
 *
 * STC32G/AI8051U reference manual 18.3: "使用 IAP 方式时，地址数据为 EEPROM 的
 * 目标地址，地址从 0000 开始" -- the IAP address registers carry the offset
 * INSIDE the data area, not the code-space address.  The data area itself sits
 * at the top of flash, so code address A maps to A - (0x1000000 - SIZE).  Only
 * that area is erasable or programmable at all. */
#define BOOTLOADER_IAP_C251_EEPROM_BYTES  0xB000ul                    /* 44 K */
#define BOOTLOADER_IAP_C251_EEPROM_BASE   (0x01000000ul - BOOTLOADER_IAP_C251_EEPROM_BYTES)

/* IAP_CONTR value for "IAP enabled, no reset request, no failure flag". */
#define BOOTLOADER_IAP_C251_ENABLE       0x80u

/* Upper bound on one command's CMD_FAIL poll, matching the bound in the
 * product's proven settings writer (eeprom.c: iap_wait_command()).  A command
 * the controller never completes inside it is reported as a failure, never
 * waited on further. */
#define BOOTLOADER_IAP_C251_FAIL_POLLS   0xFFFFu

/* The manual's trigger handshake.  Both writes are required, in this order,
 * and the operation completes during the sequence. */
#define BOOTLOADER_IAP_C251_TRIGGER_1    0x5Au
#define BOOTLOADER_IAP_C251_TRIGGER_2    0xA5u

/* Erase granularity of the code flash.  One shared value with the address
 * policy in bootloader_iap.h, so an alignment rule cannot drift from the
 * hardware page the manual describes. */
#define BOOTLOADER_IAP_C251_PAGE_BYTES   BOOTLOADER_IAP_PAGE_BYTES

/*
 * 1 only for a nonzero length whose whole range is inside
 * [ESCUPDATE_APP_ORIGIN, BOOTLOADER_IAP_PROTECTED_START).
 *
 * This is the loader's own no-write proof, expressed as code instead of a
 * scan: the loader window [0xFF0000, ESCUPDATE_APP_ORIGIN), the protected
 * tail [0xFFF800, 0x1000000) and any 32-bit wrapped request are refused
 * before a register is touched.  The manifest page [0xFFF600, 0xFFF800) is
 * inside the accepted range by design -- bootloader_iap_manifest_page_ok()
 * and bootloader_iap_manifest_record_ok() keep the record the only part of
 * it that is ever written.
 *
 * Compiled for both the C251 target and the strict host tests.
 */
uint8_t bootloader_iap_c251_write_range_ok(uint32_t address, uint32_t length);

#ifndef BOOTLOADER_HOST_TEST
/*
 * The static backend over the IAP registers.  The returned table is constant
 * and takes no context; every address rule it relies on was already checked
 * by bootloader_iap.c, and each callback re-checks the range it was given
 * because the backend is also reachable directly.
 */
const bootloader_iap_flash_t *bootloader_iap_c251_flash_ops(void);
#endif

#endif /* BOOTLOADER_IAP_C251_H */
