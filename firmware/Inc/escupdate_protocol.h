/*
 * escupdate_protocol.h
 *
 * Pure update-session state and app-manifest bytes for the AI8051U loader.
 *
 * This module deliberately contains no wire format, no ESC Bus command IDs, no
 * UART, no IAP and no motor access.  A message is a typed semantic object that
 * Task 4 will map to and from the shared 32-byte ESC Bus contract; the byte
 * state machine below is what both the host tests and the loader can run.
 *
 * The manifest is the fixed 24-byte record that the loader commits last:
 *
 *   offset  size  field
 *   0       4     magic 0x314D4241 ("ABM1" on the wire, little-endian)
 *   4       2     manifest format version, currently 2
 *   6       2     image length in bytes, ESCUPDATE_IMAGE_MIN_BYTES..
 *                 ESCUPDATE_MAX_IMAGE_BYTES
 *   8       4     CRC32/ISO-HDLC over the declared image
 *   12      2     generation
 *   14      4     target origin (absolute)
 *   18      2     image ABI, currently ESCUPDATE_IMAGE_ABI
 *   20      2     reserved, must be zero
 *   22      2     commit 0xA55A when committed (wire bytes 5A A5).  Pending
 *                 records carry 0xFFFF (wire bytes FF FF) and are never
 *                 accepted by the decoder.
 *
 * The manifest-format version (`abi`, value 2) and the image ABI
 * (`image_abi`, value 1) are different contracts.  A 16-byte version-1 record
 * and a 24-byte record carrying version 1 are both refused rather than
 * reinterpreted.
 *
 * The BootApp also carries a 16-byte identity record at
 * APP_ORIGIN + ESCUPDATE_IDENTITY_OFFSET:
 *
 *   offset  size  field
 *   0       4     magic 0x52494241 (wire bytes 41 42 49 52, "ABIR")
 *   4       1     record format, currently 1
 *   5       1     reserved, must be zero
 *   6       2     image ABI, currently ESCUPDATE_IMAGE_ABI
 *   8       4     link origin (absolute)
 *   12      4     CRC32/ISO-HDLC over bytes 0..11
 *
 * The loader reads that record from flash before commit and at every boot.  It
 * never synthesizes or patches the record; the record reaches flash only as
 * ordinary image DATA and is covered by the whole-image CRC.
 *
 * Pending and committed encodings are two APIs on purpose.  The caller writes
 * the pending record before the first app erase and can only produce the
 * committed bytes after readback verification, so a torn update never carries
 * a valid commit marker.
 *
 * C251 constraints (same as escbus.c): C90 declarations, no <stdint.h> on the
 * target, no memcpy/memset assumption.
 */

#ifndef ESCUPDATE_PROTOCOL_H
#define ESCUPDATE_PROTOCOL_H

#ifdef ESCUPDATE_HOST_TEST
/* Host tests use the real stdint types so the struct sizes are the host's. */
#include <stdint.h>
#else
#include "mcu.h"
#endif

/*
 * Callback calling convention, and why this macro exists.
 *
 * C251 V5.60 passes the arguments of a non-reentrant function in registers.
 * An indirect call through a function pointer whose arguments do not fit in
 * registers is then refused at compile time:
 *
 *   ERROR C62: actual parameters must fit into registers
 *
 * Declaring both the function-pointer type and the function it may point at
 * `reentrant` moves those arguments onto the hardware stack and the indirect
 * call becomes legal.  The keyword is C251-only, so every callback typedef and
 * its implementations spell the convention through this one macro; on the host
 * (gcc -std=c90) it expands to nothing and the signatures are unchanged.
 *
 * A plain function may not be assigned to a reentrant pointer, so the two
 * halves must always be edited together.
 */
#ifdef __C251__
#define ESCUPDATE_C251_REENTRANT    reentrant
#else
#define ESCUPDATE_C251_REENTRANT
#endif

/* ---- BootApp window (must equal image_manifest.py APP_ORIGIN/APP_LIMIT) ---- */
#define ESCUPDATE_APP_ORIGIN        0x00FF5000ul
#define ESCUPDATE_APP_LIMIT         0x00FFF600ul
#define ESCUPDATE_MAX_IMAGE_BYTES   0xA600u   /* == APP_LIMIT - APP_ORIGIN */

/*
 * Largest DATA chunk.  22 bytes leave the outer ESC Bus payload header and
 * CRC inside the shared 32-byte maximum; Task 4 owns that outer framing.
 */
#define ESCUPDATE_MAX_CHUNK_BYTES   22u

/* ---- Manifest constants ---- */
#define ESCUPDATE_MANIFEST_LEN              24u
#define ESCUPDATE_MANIFEST_MAGIC            0x314D4241ul
#define ESCUPDATE_MANIFEST_ABI              2u
#define ESCUPDATE_MANIFEST_COMMIT           0xA55Au
#define ESCUPDATE_MANIFEST_PENDING          0xFFFFu
#define ESCUPDATE_MANIFEST_COMMIT_OFFSET    22u
#define ESCUPDATE_MANIFEST_COMMIT_BYTES     2u

/* ---- Image identity record and declaration constants ---- */
#define ESCUPDATE_IDENTITY_OFFSET           0x200ul
#define ESCUPDATE_IDENTITY_LEN              16u
#define ESCUPDATE_IDENTITY_MAGIC            0x52494241ul
#define ESCUPDATE_IDENTITY_FORMAT           1u
#define ESCUPDATE_IMAGE_MIN_BYTES           (ESCUPDATE_IDENTITY_OFFSET \
                                             + ESCUPDATE_IDENTITY_LEN)
#define ESCUPDATE_IMAGE_ABI                 1u
#define ESCUPDATE_RESET_OPCODE              0x02u

/* ---- CRC32/ISO-HDLC parameters ---- */
#define ESCUPDATE_CRC32_INIT        0xFFFFFFFFul
#define ESCUPDATE_CRC32_POLY        0xEDB88320ul
#define ESCUPDATE_CRC32_XOROUT      0xFFFFFFFFul

/*
 * Messages are semantic host/runtime objects, not packed wire structs.
 * Field meaning depends on kind:
 *
 *   LOCK       node
 *   ENTER      node, uid[7], nonce
 *   ERASE_APP  node, token, length = expected image bytes, offset = expected
 *              image CRC32, target_origin and image_abi = the declaration from
 *              the wire ERASE.  The declaration and the image-length floor and
 *              ceiling are checked before the ACTIVE -> ERASING transition.
 *              The offset field is a CRC carrier for this kind, not a flash
 *              address: Task 4 must encode it as a distinct wire CRC field so
 *              an address is never used as a CRC.
 *   DATA       node, token, sequence, offset, length = chunk bytes.  An OK
 *              result authorizes one write; the chunk is only counted after
 *              escupdate_session_mark_written().
 *   VERIFY     node, token
 *   RUN        node, token; legal only after escupdate_session_mark_committed()
 *   ABORT      node
 */
typedef enum escupdate_kind {
    ESCUPDATE_KIND_NONE = 0,
    ESCUPDATE_KIND_LOCK,
    ESCUPDATE_KIND_ENTER,
    ESCUPDATE_KIND_ERASE_APP,
    ESCUPDATE_KIND_DATA,
    ESCUPDATE_KIND_VERIFY,
    ESCUPDATE_KIND_RUN,
    ESCUPDATE_KIND_ABORT
} escupdate_kind_t;

typedef struct escupdate_message {
    escupdate_kind_t kind;
    uint8_t  node;
    uint8_t  uid[7];
    uint16_t nonce;
    uint16_t token;
    uint16_t sequence;
    uint32_t offset;
    uint16_t length;
    uint32_t target_origin;  /* ERASE_APP declaration, absolute */
    uint16_t image_abi;      /* ERASE_APP declaration */
} escupdate_message_t;

typedef enum escupdate_result {
    ESCUPDATE_OK = 0,
    ESCUPDATE_ERR_KIND,       /* unknown message kind */
    ESCUPDATE_ERR_NODE,       /* destination is not the local node */
    ESCUPDATE_ERR_STATE,      /* command is not allowed in this state */
    ESCUPDATE_ERR_UID,        /* UID does not match the local device */
    ESCUPDATE_ERR_NONCE,      /* zero or already used nonce */
    ESCUPDATE_ERR_TOKEN,      /* missing or mismatched session token */
    ESCUPDATE_ERR_SEQUENCE,   /* duplicate or gapped DATA sequence */
    ESCUPDATE_ERR_OFFSET,     /* offset is not the exact next offset */
    ESCUPDATE_ERR_LENGTH,     /* length outside its permitted range */
    ESCUPDATE_ERR_RANGE,      /* chunk outside the app window or image */
    ESCUPDATE_ERR_CRC,        /* verified CRC does not match the manifest */
    ESCUPDATE_ERR_MANIFEST,   /* manifest magic/ABI/length/commit invalid */
    ESCUPDATE_ERR_DECLARATION,/* origin or image ABI does not match */
    ESCUPDATE_ERR_CAPACITY    /* output buffer smaller than manifest */
} escupdate_result_t;

typedef enum escupdate_action {
    ESCUPDATE_ACTION_NONE = 0,
    ESCUPDATE_ACTION_LOCKED,
    ESCUPDATE_ACTION_ENTERED,
    ESCUPDATE_ACTION_ERASE_APP,
    ESCUPDATE_ACTION_WRITE_CHUNK,
    ESCUPDATE_ACTION_VERIFY,
    ESCUPDATE_ACTION_RUN,
    ESCUPDATE_ACTION_ABORTED
} escupdate_action_t;

typedef enum escupdate_state {
    ESCUPDATE_STATE_UNLOCKED = 0,
    ESCUPDATE_STATE_LOCKED,
    ESCUPDATE_STATE_ACTIVE,
    ESCUPDATE_STATE_ERASING,
    ESCUPDATE_STATE_RECEIVING,
    ESCUPDATE_STATE_VERIFYING,
    ESCUPDATE_STATE_VERIFIED,   /* CRC matched; committed manifest unconfirmed */
    ESCUPDATE_STATE_COMMITTED   /* commit/readback confirmed; RUN allowed */
} escupdate_state_t;

/*
 * Session state.  Fields are observable for host tests and loader replies, but
 * only the functions below may change them.  last_nonce survives ABORT, but
 * only the immediately previous accepted nonce is refused; older nonces are
 * not tracked.
 */
typedef struct escupdate_session {
    escupdate_state_t state;
    uint8_t  local_uid[7];
    uint8_t  local_node;
    uint16_t nonce;
    uint16_t last_nonce;
    uint16_t token;
    uint16_t next_sequence;
    uint16_t image_length;
    uint16_t received;
    uint32_t next_offset;
    uint32_t image_crc32;
    uint32_t target_origin;
    uint16_t image_abi;
    uint8_t  write_pending;
    uint16_t pending_length;
} escupdate_session_t;

typedef struct escupdate_manifest {
    uint32_t magic;
    uint16_t abi;           /* manifest format version, ESCUPDATE_MANIFEST_ABI */
    uint16_t image_length;
    uint32_t crc32;
    uint16_t generation;
    uint32_t target_origin; /* absolute application origin */
    uint16_t image_abi;     /* image/layout ABI, ESCUPDATE_IMAGE_ABI */
} escupdate_manifest_t;

typedef struct escupdate_identity {
    uint32_t target_origin;
    uint16_t image_abi;
} escupdate_identity_t;

/* Copy the local identity.  The session starts UNLOCKED. */
void escupdate_session_init(escupdate_session_t *state,
                            const uint8_t local_uid[7],
                            uint8_t local_node);

/*
 * 1 only when all seven UID bytes are equal, with the same early exit every
 * caller used.  One spelling of the comparison: the gate, the protocol session
 * and the loader engine all need it, and three identical loops cost 120 bytes
 * of a 20 480-byte window for nothing.
 */
uint8_t escupdate_uid_matches(const uint8_t *left, const uint8_t *right);

/* Copy all seven UID bytes; 1 only when all seven are zero.  Same reason as
 * above: four byte-identical copies of each loop were linked into the loader. */
void escupdate_uid_copy(uint8_t *destination, const uint8_t *source);
uint8_t escupdate_uid_is_zero(const uint8_t uid[7]);

/*
 * Apply one semantic message.  The returned result is OK only when the
 * requested transition was accepted; *action then names the operation the
 * caller should perform.  A rejected message leaves the session unchanged.
 *
 * WRITE_CHUNK is an authorization, not a completion: the session counts the
 * chunk only after escupdate_session_mark_written().  The semantic message
 * carries no data bytes, so every DATA while a write is pending is refused,
 * including one with identical metadata; the caller must finish that write
 * with mark_written() or abort before sending the next contiguous chunk.
 *
 * issued_token is the random nonzero token for ENTER; it is ignored for other
 * kinds.  Every message, including ABORT, must be addressed to the local node.
 */
escupdate_result_t escupdate_session_accept(escupdate_session_t *state,
                                            const escupdate_message_t *msg,
                                            uint16_t issued_token,
                                            escupdate_action_t *action);

/* Caller finished the ERASE_APP action; DATA becomes legal. */
escupdate_result_t escupdate_session_mark_erased(escupdate_session_t *state);

/*
 * Caller successfully wrote the chunk authorized by the last DATA action.
 * Without this acknowledgement the chunk is not counted as received, so a
 * dropped write cannot reach VERIFY.  A failed write must call
 * escupdate_session_abort(); the session never advances on trust alone.
 */
escupdate_result_t escupdate_session_mark_written(escupdate_session_t *state);

/*
 * Caller finished the VERIFY action and read back actual_crc32.  The caller
 * must pass a CRC produced by a successful readback of the full declared app
 * image; a failed or incomplete readback must call
 * escupdate_session_abort() and must not call this function.  Zero is a valid
 * CRC, not a failure sentinel.  A mismatch aborts the session to LOCKED and
 * returns ESCUPDATE_ERR_CRC.  A match leaves the session in VERIFIED: the CRC
 * is good, but the committed manifest has not been confirmed yet, so RUN is
 * still refused.
 */
escupdate_result_t escupdate_session_mark_verified(escupdate_session_t *state,
                                                   uint32_t actual_crc32);

/*
 * Caller wrote the committed manifest and verified its readback.  Only this
 * acknowledgement moves the session to COMMITTED and makes RUN legal.  A
 * commit failure must call escupdate_session_abort().
 */
escupdate_result_t escupdate_session_mark_committed(escupdate_session_t *state);

/*
 * Drop all session material and return to LOCKED.  Safe from any state.  The
 * caller must keep the output zero and disarmed; ABORT does not restore normal
 * control.
 */
void escupdate_session_abort(escupdate_session_t *state);

/*
 * Check one ERASE declaration before any session transition: the length must
 * be inside [ESCUPDATE_IMAGE_MIN_BYTES, ESCUPDATE_MAX_IMAGE_BYTES], the target
 * origin must equal ESCUPDATE_APP_ORIGIN and the image ABI must equal
 * ESCUPDATE_IMAGE_ABI.  A mismatch returns ERR_LENGTH or ERR_DECLARATION and
 * changes nothing.
 */
escupdate_result_t escupdate_declaration_check(uint16_t image_length,
                                               uint32_t target_origin,
                                               uint16_t image_abi);

/*
 * Encode the 16-byte identity record.  target_origin must be an absolute
 * address in the upper code bank and image_abi must be supported.  The record
 * CRC covers bytes 0..11.
 */
escupdate_result_t escupdate_identity_encode(uint32_t target_origin,
                                             uint16_t image_abi,
                                             uint8_t *raw,
                                             uint16_t capacity);

/*
 * Decode and check a 16-byte identity record.  Format, magic, reserved byte
 * and record CRC are checked first; a record whose literal origin or image
 * ABI differs from the expected values returns ERR_DECLARATION.  `identity`
 * may be null.
 */
escupdate_result_t escupdate_identity_decode(const uint8_t *raw,
                                             uint16_t len,
                                             uint32_t expected_origin,
                                             uint16_t expected_image_abi,
                                             escupdate_identity_t *identity);

/*
 * 1 only when `reset` starts with the C251 LJMP opcode 02 and its same-bank
 * 16-bit target is inside [origin, origin + image_length).  The operand is a
 * 16-bit offset inside the current 64 KiB code bank, not an absolute address.
 */
uint8_t escupdate_reset_target_ok(const uint8_t *reset,
                                  uint32_t origin,
                                  uint16_t image_length);

/*
 * Check the identity record, the reset target and the manifest declaration of
 * one image.  `identity_record` is the 16 bytes at
 * origin + ESCUPDATE_IDENTITY_OFFSET and `reset` is the first three bytes at
 * origin.  Returns ERR_LENGTH, ERR_DECLARATION, ERR_MANIFEST or ERR_RANGE; OK
 * means the image metadata is consistent.  The whole-image CRC is checked
 * separately by the caller.
 */
escupdate_result_t escupdate_image_check(const escupdate_manifest_t *manifest,
                                         const uint8_t *identity_record,
                                         const uint8_t *reset);

/*
 * Decode a committed record using an explicit expected origin/image ABI.
 * Product callers use escupdate_manifest_decode(), which passes the compiled
 * constants; the explicit form exists for synthetic byte-contract fixtures.
 */
escupdate_result_t escupdate_manifest_decode_expected(
    const uint8_t *raw,
    uint16_t len,
    uint32_t expected_origin,
    uint16_t expected_image_abi,
    escupdate_manifest_t *manifest);

/* Decode a committed 24-byte record.  Pending, torn or wrong-origin bytes are
 * rejected. */
escupdate_result_t escupdate_manifest_decode(const uint8_t *raw,
                                             uint16_t len,
                                             escupdate_manifest_t *manifest);

/* Encode the pending record: commit bytes are 0xFF,0xFF. */
escupdate_result_t escupdate_manifest_encode_pending(
    const escupdate_manifest_t *manifest, uint8_t *raw, uint16_t capacity);

/* Encode the committed record: commit 0xA55A, wire bytes 5A A5. */
escupdate_result_t escupdate_manifest_encode_committed(
    const escupdate_manifest_t *manifest, uint8_t *raw, uint16_t capacity);

/* CRC32/ISO-HDLC.  escupdate_crc32() applies INIT and XOROUT. */
uint32_t escupdate_crc32_update(uint32_t crc,
                                const uint8_t *bytes,
                                uint16_t length);
uint32_t escupdate_crc32(const uint8_t *bytes, uint16_t length);

#endif /* ESCUPDATE_PROTOCOL_H */
