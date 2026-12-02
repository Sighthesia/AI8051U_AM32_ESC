/*
 * esc_node_config.c
 *
 * The persistent node identity record.  See esc_node_config.h for the page,
 * the record layout and why the page is where it is.
 *
 * Two halves, split by the host-test guard:
 *
 *   encode / decode / validate / range policy   compiled on both sides
 *   pinned load() (ESCBUS_FIXED_NODE)            compiled on both sides
 *   page-reading load() / save over the IAP      C251 target only
 *
 * The pure half is what the strict host tests assert byte for byte, so the
 * wire record cannot drift from the contract without a failing test.  The
 * flash half is the only place in the tree that erases or programs
 * [0x00FFFA00, 0x00FFFC00) and it re-checks that address before every command.
 *
 * C251 rules this file obeys (the same ones escbus.c documents): C90 block-head
 * declarations, no memcpy/memset, no <string.h>.
 */

#include "esc_node_config.h"

/* --------------------------------------------------------------------------
 * Pure record codec
 * -------------------------------------------------------------------------- */

/*
 * CRC32/ISO-HDLC over the record prefix.
 *
 * This is a local copy of the polynomial, initial value and final xor that
 * escupdate_protocol.h names, because the running application needs this codec
 * and must not link the update stack (escupdate_protocol.c) that owns
 * escupdate_crc32(): a BootApp contains no flashing code by construction.  The
 * strict host test computes the same bytes with escupdate_crc32() and pins the
 * resulting value, so the two implementations cannot drift apart silently.
 */
#define ESC_NODE_CONFIG_CRC_POLY    0xEDB88320ul
#define ESC_NODE_CONFIG_CRC_INIT    0xFFFFFFFFul
#define ESC_NODE_CONFIG_CRC_XOROUT  0xFFFFFFFFul

static uint32_t esc_node_config_crc32(const uint8_t *bytes, uint8_t length)
{
    uint32_t crc;
    uint8_t index;
    uint8_t bit_index;

    crc = ESC_NODE_CONFIG_CRC_INIT;
    for (index = 0u; index < length; index++) {
        crc ^= (uint32_t)bytes[index];
        for (bit_index = 0u; bit_index < 8u; bit_index++) {
            if ((crc & 1ul) != 0ul) {
                crc = (crc >> 1) ^ ESC_NODE_CONFIG_CRC_POLY;
            } else {
                crc = crc >> 1;
            }
        }
    }
    return crc ^ ESC_NODE_CONFIG_CRC_XOROUT;
}

uint8_t esc_node_config_node_valid(uint8_t node_id)
{
    return (uint8_t)(node_id >= ESC_NODE_FIRST && node_id <= ESC_NODE_LAST);
}

uint8_t esc_node_config_page_range_ok(uint32_t address, uint32_t length)
{
    uint32_t end;

    if (length == 0ul) {
        return 0u;
    }
    if (address < ESC_NODE_CONFIG_ADDRESS) {
        return 0u;
    }
    /* 32-bit addition: a request that wraps must be refused, not truncated. */
    end = address + length;
    if (end < address) {
        return 0u;
    }
    if (end > ESC_NODE_CONFIG_END) {
        return 0u;
    }
    return 1u;
}

uint8_t esc_node_config_encode(uint8_t node_id, uint8_t *out, uint8_t capacity)
{
    uint32_t crc;
    uint16_t version;

    if (out == 0 || capacity < (uint8_t)ESC_NODE_CONFIG_RECORD_LEN) {
        return 0u;
    }
    if (esc_node_config_node_valid(node_id) == 0u) {
        return 0u;
    }

    out[0] = (uint8_t)(ESC_NODE_CONFIG_MAGIC & 0xFFul);
    out[1] = (uint8_t)((ESC_NODE_CONFIG_MAGIC >> 8) & 0xFFul);
    out[2] = (uint8_t)((ESC_NODE_CONFIG_MAGIC >> 16) & 0xFFul);
    out[3] = (uint8_t)((ESC_NODE_CONFIG_MAGIC >> 24) & 0xFFul);

    version = (uint16_t)ESC_NODE_CONFIG_VERSION;
    out[4] = (uint8_t)(version & 0xFFu);
    out[5] = (uint8_t)(version >> 8);

    out[6] = node_id;
    out[7] = (uint8_t)ESC_NODE_CONFIG_FLAGS;
    out[8] = 0u;
    out[9] = 0u;
    out[10] = 0u;
    out[11] = 0u;

    crc = esc_node_config_crc32(out, (uint8_t)ESC_NODE_CONFIG_CRC_SPAN);
    out[12] = (uint8_t)(crc & 0xFFul);
    out[13] = (uint8_t)((crc >> 8) & 0xFFul);
    out[14] = (uint8_t)((crc >> 16) & 0xFFul);
    out[15] = (uint8_t)((crc >> 24) & 0xFFul);
    return 1u;
}

uint8_t esc_node_config_decode(const uint8_t *record, uint8_t length,
                               uint8_t *node_id)
{
    uint32_t computed;
    uint8_t node;

    if (node_id != 0) {
        *node_id = ESC_NODE_UNASSIGNED;
    }
    if (record == 0 || length < (uint8_t)ESC_NODE_CONFIG_RECORD_LEN) {
        return 0u;
    }

    /* Field by field, in wire order: magic, version, node, flags+reserved, and
     * only then the CRC.  Comparing bytes rather than assembling 32-bit values
     * keeps this check small enough for the loader window, and it is the same
     * contract either way. */
    if (record[0] != (uint8_t)(ESC_NODE_CONFIG_MAGIC & 0xFFul)
        || record[1] != (uint8_t)((ESC_NODE_CONFIG_MAGIC >> 8) & 0xFFul)
        || record[2] != (uint8_t)((ESC_NODE_CONFIG_MAGIC >> 16) & 0xFFul)
        || record[3] != (uint8_t)((ESC_NODE_CONFIG_MAGIC >> 24) & 0xFFul)) {
        return 0u;
    }

    if (record[4] != (uint8_t)(ESC_NODE_CONFIG_VERSION & 0xFFu)
        || record[5] != (uint8_t)(ESC_NODE_CONFIG_VERSION >> 8)) {
        return 0u;
    }

    node = record[6];
    if (esc_node_config_node_valid(node) == 0u) {
        return 0u;
    }

    /* flags and reserved must be zero: a future version that uses them changes
     * the version field too, so accepting a nonzero value here would be reading
     * a record this code does not understand. */
    if (record[7] != 0u || record[8] != 0u || record[9] != 0u
        || record[10] != 0u || record[11] != 0u) {
        return 0u;
    }

    computed = esc_node_config_crc32(record,
                                    (uint8_t)ESC_NODE_CONFIG_CRC_SPAN);
    if (record[12] != (uint8_t)(computed & 0xFFul)
        || record[13] != (uint8_t)((computed >> 8) & 0xFFul)
        || record[14] != (uint8_t)((computed >> 16) & 0xFFul)
        || record[15] != (uint8_t)((computed >> 24) & 0xFFul)) {
        return 0u;
    }

    if (node_id != 0) {
        *node_id = node;
    }
    return 1u;
}

/* --------------------------------------------------------------------------
 * Session node
 * -------------------------------------------------------------------------- */

/*
 * A pinned build answers from the constant and never touches flash: no record
 * read, no IAP register, and no dependence on PROV_ASSIGN having run.  The
 * constant is range-checked in esc_node_config.h before this is compiled.
 *
 * It lives here rather than in the flash half so the strict host tests can
 * assert the value a pinned image reports without an MCU header.
 */
#ifdef ESCBUS_FIXED_NODE
uint8_t esc_node_config_load(void)
{
    return (uint8_t)ESCBUS_FIXED_NODE;
}
#endif

/* --------------------------------------------------------------------------
 * C251 flash half
 * -------------------------------------------------------------------------- */

#ifndef ESC_NODE_CONFIG_HOST_TEST

#include "mcu.h"

/* IAP register values.  The three opcodes, the enable byte and the trigger
 * handshake are the same ones bootloader_iap_c251.c uses; they are repeated
 * here rather than shared because this module must not depend on the loader's
 * backend, whose address policy deliberately refuses this page. */
#define ESC_NODE_CONFIG_IAP_ENABLE      0x80u
#define ESC_NODE_CONFIG_IAP_CMD_PROG    0x02u
#define ESC_NODE_CONFIG_IAP_CMD_ERASE   0x03u
#define ESC_NODE_CONFIG_IAP_TRIGGER_1   0x5Au
#define ESC_NODE_CONFIG_IAP_TRIGGER_2   0xA5u

/* Return the IAP block to idle.  Called after every command, successful or
 * not, so a rejected command cannot leave the controller armed. */
static void esc_node_config_iap_disable(void)
{
    IAP_CONTR = 0;
    IAP_CMD = 0;
    IAP_TRIG = 0;
    IAP_ADDRE = 0;
    IAP_ADDRH = 0xFFu;
    IAP_ADDRL = 0xFFu;
}

static void esc_node_config_iap_set_address(uint32_t address)
{
    IAP_ADDRE = (uint8_t)(address >> 16);
    IAP_ADDRH = (uint8_t)(address >> 8);
    IAP_ADDRL = (uint8_t)address;
}

/*
 * Trigger one command and report whether the controller refused it.  CMD_FAIL
 * is sticky and only software clears it, so it is cleared before the trigger
 * and inspected exactly once afterwards: a wait loop would never terminate on
 * a refused command.
 */
static uint8_t esc_node_config_iap_single_shot(void)
{
    uint8_t failed;

    CMD_FAIL = 0;
    IAP_TRIG = ESC_NODE_CONFIG_IAP_TRIGGER_1;
    IAP_TRIG = ESC_NODE_CONFIG_IAP_TRIGGER_2;
    _nop_();
    _nop_();
    _nop_();
    _nop_();
    failed = (uint8_t)CMD_FAIL;
    return (uint8_t)(failed != 0u ? 0u : 1u);
}

/* Erase the one permitted page.  The address is a compile-time constant and is
 * re-checked against the page policy before the command, so no caller can aim
 * this at a different page. */
static uint8_t esc_node_config_erase_page(void)
{
    if (esc_node_config_page_range_ok(ESC_NODE_CONFIG_ADDRESS,
                                      ESC_NODE_CONFIG_PAGE_BYTES) == 0u) {
        return 0u;
    }

    EA = 0;
    /* Same enable span as the product's proven settings writer: the block
     * stays enabled across the erase and the program that follows. */
    IAP_CONTR = ESC_NODE_CONFIG_IAP_ENABLE;
    CMD_FAIL = 0;
    IAP_CMD = ESC_NODE_CONFIG_IAP_CMD_ERASE;
    esc_node_config_iap_set_address(ESC_NODE_CONFIG_ADDRESS);
    if (esc_node_config_iap_single_shot() == 0u) {
        return 0u;
    }
    return 1u;
}

/* Program the 16 record bytes, one byte per trigger.  Stops at the first
 * refused command and reports failure: a durable prefix must never be
 * reported as a complete record. */
static uint8_t esc_node_config_program_record(const uint8_t *record)
{
    uint16_t index;
    uint32_t address;

    if (esc_node_config_page_range_ok(ESC_NODE_CONFIG_ADDRESS,
                                      (uint32_t)ESC_NODE_CONFIG_RECORD_LEN)
        == 0u) {
        return 0u;
    }

    EA = 0;
    IAP_CMD = ESC_NODE_CONFIG_IAP_CMD_PROG;
    for (index = 0u; index < (uint16_t)ESC_NODE_CONFIG_RECORD_LEN; index++) {
        address = ESC_NODE_CONFIG_ADDRESS + (uint32_t)index;
        esc_node_config_iap_set_address(address);
        IAP_DATA = record[index];
        if (esc_node_config_iap_single_shot() == 0u) {
            return 0u;
        }
    }
    return 1u;
}

/* Read one byte of code flash through a 24-bit far pointer. */
static uint8_t esc_node_config_read_byte(uint32_t address)
{
    const uint8_t volatile far *source;

    source = (const uint8_t volatile far *)address;
    return source[0];
}

/*
 * Full-page far-pointer readback: the record must read back byte for byte and
 * every other byte of the page must read 0xFF.  The second half is the proof
 * that the erase covered the whole page, which a record-only compare would not
 * show.
 */
static uint8_t esc_node_config_verify_page(const uint8_t *record)
{
    uint16_t offset;
    uint8_t value;

    for (offset = 0u; offset < (uint16_t)ESC_NODE_CONFIG_PAGE_BYTES; offset++) {
        value = esc_node_config_read_byte(ESC_NODE_CONFIG_ADDRESS
                                          + (uint32_t)offset);
        if (offset < (uint16_t)ESC_NODE_CONFIG_RECORD_LEN) {
            if (value != record[offset]) {
                return 0u;
            }
        } else if (value != 0xFFu) {
            return 0u;
        }
    }
    return 1u;
}

#ifndef ESCBUS_FIXED_NODE
/*
 * Universal image: the address is the ESCN record, so one HEX serves nodes 1..6.
 * A blank or invalid page decodes to ESC_NODE_UNASSIGNED, which keeps the loader
 * in loader mode and answers only broadcast provisioning frames.
 */
uint8_t esc_node_config_load(void)
{
    uint8_t record[ESC_NODE_CONFIG_RECORD_LEN];
    uint8_t node_id;
    uint16_t index;

    for (index = 0u; index < (uint16_t)ESC_NODE_CONFIG_RECORD_LEN; index++) {
        record[index] = esc_node_config_read_byte(ESC_NODE_CONFIG_ADDRESS
                                                  + (uint32_t)index);
    }
    if (esc_node_config_decode(record, (uint8_t)ESC_NODE_CONFIG_RECORD_LEN,
                               &node_id) == 0u) {
        return (uint8_t)ESC_NODE_UNASSIGNED;
    }
    return node_id;
}
#endif /* ESCBUS_FIXED_NODE */

/* Which step the last save stopped at: 0 none/success, 1 encode, 2 erase,
 * 3 program, 4 verify.  A diagnostic read-out only; the boolean contract of
 * esc_node_config_save() is unchanged. */
uint8_t esc_node_config_last_step;

uint8_t esc_node_config_save(uint8_t node_id)
{
    uint8_t record[ESC_NODE_CONFIG_RECORD_LEN];

    esc_node_config_last_step = 0u;

    if (esc_node_config_encode(node_id, record,
                               (uint8_t)ESC_NODE_CONFIG_RECORD_LEN) == 0u) {
        esc_node_config_last_step = 1u;
        return 0u;
    }

    /* Interrupts stay off for the whole erase/program/readback sequence: a
     * handler that touches flash or reads the code being programmed would break
     * both the command and the readback. */
    EA = 0;

    if (esc_node_config_erase_page() == 0u) {
        esc_node_config_last_step = 2u;
        esc_node_config_iap_disable();
        return 0u;
    }
    if (esc_node_config_program_record(record) == 0u) {
        esc_node_config_last_step = 3u;
        esc_node_config_iap_disable();
        return 0u;
    }
    esc_node_config_iap_disable();
    if (esc_node_config_verify_page(record) == 0u) {
        esc_node_config_last_step = 4u;
        return 0u;
    }
    return 1u;
}

#endif /* ESC_NODE_CONFIG_HOST_TEST */
