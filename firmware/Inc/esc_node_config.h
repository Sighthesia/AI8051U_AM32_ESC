/*
 * esc_node_config.h
 *
 * The persistent ESC Bus node identity: a 16-byte record ("ESCN" v1) in the
 * single flash page [0x00FFFA00, 0x00FFFC00).
 *
 * Why a page of its own: with one universal Bootloader image and one universal
 * BootApp image, the node address can no longer be a build-time constant.  It
 * has to survive a full-chip ISP of the program area, so it cannot live inside
 * the loader or the application: reflashing either image would erase it.  The
 * page is chosen to be disjoint from every other region this tree writes:
 *
 *   [0x00FF0000, 0x00FF5000)  Bootloader            (bootloader_iap.c refuses)
 *   [0x00FF5000, 0x00FFF600)  BootApp               (bootloader_iap.c)
 *   [0x00FFF600, 0x00FFF800)  update manifest page  (bootloader_iap.c)
 *   [0x00FFF800, 0x00FFFA00)  AM32 settings page    (eeprom.c)
 *   [0x00FFFA00, 0x00FFFC00)  node identity page    (THIS module only)
 *   [0x00FFFC00, 0x01000000)  nothing writes it
 *
 * Only this module erases or programs that page, and only through
 * esc_node_config_save(), which re-checks the one address it may touch.  The
 * two neighbouring policies stay as they are: bootloader_iap_c251_write_range_ok
 * still refuses everything at or above 0x00FFF800, and eeprom.c still writes
 * only [0x00FFF800, 0x00FFFA00).
 *
 * Record layout (16 bytes, little-endian, CRC32/ISO-HDLC over bytes 0..11):
 *
 *   [0..3]   magic    0x4E435345  wire bytes 45 53 43 4E ("ESCN")
 *   [4..5]   version  1           wire bytes 01 00
 *   [6]      node_id  1..6        the ESC Bus unicast address
 *   [7]      flags    0
 *   [8..11]  reserved 0
 *   [12..15] crc32    CRC32/ISO-HDLC of bytes [0..11]
 *
 * A blank page (all 0xFF), any CRC mismatch, any magic/version/reserved
 * mismatch and any node_id outside 1..6 decode to ESC_NODE_UNASSIGNED (0).
 * "Unassigned" is a state, not an error: an unassigned node stays in the
 * Bootloader, announces itself from address 0x0E and is provisioned by
 * PROV_DISCOVER / PROV_IDENTIFY / PROV_ASSIGN.
 *
 * The record is the universal image's path, and it stays.  A build may instead
 * pin its address at compile time with ESCBUS_FIXED_NODE=n (see the node
 * address block below): the loader and the BootApp then answer as node n from
 * reset, never read this page, and need no provisioning handshake.  The
 * runtime provisioning code is still linked and still answers PROV frames;
 * nothing in a fixed-node image depends on ASSIGN having run.
 *
 * The encode/decode/validate half is compiled for the strict host tests as
 * well, so the byte contract is asserted without an IAP register.  The flash
 * half exists only on the C251 target.
 */

#ifndef ESC_NODE_CONFIG_H
#define ESC_NODE_CONFIG_H

#ifdef ESC_NODE_CONFIG_HOST_TEST
#include <stdint.h>
#else
#include "mcu.h"
#endif

/* ---- Page and record geometry ---- */
#define ESC_NODE_CONFIG_ADDRESS      0x00FFFA00ul
#define ESC_NODE_CONFIG_END          0x00FFFC00ul   /* exclusive */
#define ESC_NODE_CONFIG_PAGE_BYTES   512ul
#define ESC_NODE_CONFIG_RECORD_LEN   16u
#define ESC_NODE_CONFIG_CRC_SPAN     12u            /* bytes [0..11] */

/* ---- Record field values ---- */
#define ESC_NODE_CONFIG_MAGIC        0x4E435345ul
#define ESC_NODE_CONFIG_VERSION      1u
#define ESC_NODE_CONFIG_FLAGS        0u

/* ---- Node addresses ---- */
/* 0 is "no identity yet"; the ESC Bus address used on the wire is 0x0E. */
#define ESC_NODE_UNASSIGNED          0u
#define ESC_NODE_FIRST               1u
#define ESC_NODE_LAST                6u

/*
 * Optional compile-time pin: an image built with ESCBUS_FIXED_NODE=n answers as
 * node n from reset, with no PROV_ASSIGN and no identity-page read (see
 * esc_node_config_load()).  It is one image per node, chosen by
 * firmware/Bootloader/tools/build_release_images.py --node n; a build without
 * the define keeps reading the identity page and is universal over 1..6.
 *
 * 0 is not a legal pin: ESC_NODE_UNASSIGNED is the absence of an identity, and
 * a build that self-describes as unassigned could never be provisioned or
 * addressed.
 */
#ifdef ESCBUS_FIXED_NODE
#if (ESCBUS_FIXED_NODE < ESC_NODE_FIRST) || (ESCBUS_FIXED_NODE > ESC_NODE_LAST)
#error "ESCBUS_FIXED_NODE must be 1..6 (see docs/ESC_BUS_PROTOCOL.md section 3.3)"
#endif
#endif

/*
 * 1 only for a node id this record may carry (1..6).  Zero is refused here:
 * an unassigned node is the absence of a record, never a record that says so.
 */
uint8_t esc_node_config_node_valid(uint8_t node_id);

/*
 * Encode a 16-byte v1 record for `node_id` into `out`.  Returns 1 only when the
 * node id is valid and `capacity` is at least ESC_NODE_CONFIG_RECORD_LEN; on
 * failure `out` is untouched.
 */
uint8_t esc_node_config_encode(uint8_t node_id, uint8_t *out, uint8_t capacity);

/*
 * Decode and validate a record.  Returns 1 for a well-formed v1 record and
 * writes its node id to *node_id.  Anything else (short buffer, magic,
 * version, reserved or CRC mismatch, node id outside 1..6) returns 0 and
 * writes ESC_NODE_UNASSIGNED, so a caller that ignores the return value still
 * fails closed.  `node_id` may be null.
 */
uint8_t esc_node_config_decode(const uint8_t *record, uint8_t length,
                               uint8_t *node_id);

/*
 * 1 only for a nonzero length whose whole range is inside
 * [ESC_NODE_CONFIG_ADDRESS, ESC_NODE_CONFIG_END).  The sum is computed in 32
 * bits, so a wrapped request is refused instead of truncated to 24 bits.
 */
uint8_t esc_node_config_page_range_ok(uint32_t address, uint32_t length);

#ifdef ESCBUS_FIXED_NODE
/*
 * The node this image is pinned to.  A compile-time constant: the identity page
 * is never read, so a pinned image needs no PROV_ASSIGN to become addressable.
 * Compiled for the host tests as well, because the constant needs no IAP
 * register.
 */
uint8_t esc_node_config_load(void);
#elif !defined(ESC_NODE_CONFIG_HOST_TEST)
/*
 * Read the record from flash and return its node id, or ESC_NODE_UNASSIGNED
 * when the page is blank or invalid.  Never writes.
 */
uint8_t esc_node_config_load(void);
#endif

#ifndef ESC_NODE_CONFIG_HOST_TEST

/*
 * Erase the node identity page, program a v1 record for `node_id`, then prove
 * the result through a full far-pointer readback of the page: the 16-byte
 * record must read back byte for byte and the remaining 496 bytes must read
 * 0xFF.  Returns 1 only when every step succeeded.
 *
 * Requires ESC_NODE_CONFIG_PAGE_BYTES bytes erased and 16 bytes programmed;
 * the erase and every program command re-check the single permitted address
 * and issue one command with EA clear, so a sticky CMD_FAIL can never be spun
 * on.  A failed step returns 0 and leaves the page blank or partially
 * programmed: the caller must then keep the node out of service rather than
 * report a durable assignment.
 */
uint8_t esc_node_config_save(uint8_t node_id);

/* Diagnostic: step of the last save (0 none/success, 1 encode, 2 erase,
 * 3 program, 4 verify).  Not part of the durable contract. */
extern uint8_t esc_node_config_last_step;
#endif

#endif /* ESC_NODE_CONFIG_H */
