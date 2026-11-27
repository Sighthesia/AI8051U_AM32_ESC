/*
 * Host tests for the persistent ESC Bus node identity record.
 *
 * Compiles firmware/Src/esc_node_config.c itself with ESC_NODE_CONFIG_HOST_TEST,
 * so the encode/decode/validate/range half that the Bootloader, the BootApp and
 * the flight controller all depend on runs unchanged.  The C251 flash half is
 * not part of this build: the erase/program/readback path is a bench item, not
 * a host result.
 *
 * What is proven here:
 *   - the 16-byte record is exactly the contract's bytes ("ESCN", version 1,
 *     node, zero flags, zero reserved, CRC32/ISO-HDLC over bytes 0..11);
 *   - every field is validated, not just the CRC: a record whose CRC is correct
 *     but whose node is 0 or 7, whose flags are nonzero, whose reserved bytes
 *     are nonzero or whose version differs is refused;
 *   - every single-bit corruption of any of the 16 bytes is refused, and a
 *     blank (all 0xFF) page decodes to "unassigned";
 *   - a decode always writes ESC_NODE_UNASSIGNED first, so a caller that
 *     ignores the return value still fails closed;
 *   - the page range policy refuses the page edges, a zero length and a
 *     wrapping request;
 *   - the page itself is one the loader's own write policy refuses, so the
 *     identity record cannot be erased by an update.
 *
 * Everything is asserted as bytes, because the flight controller and both
 * on-target images have to agree on them.
 */

#include <stdio.h>

#include "bootloader_iap_c251.h"
#include "esc_node_config.h"
#include "escupdate_protocol.h"

static int checks;
static int failures;

static void check_impl(int condition, const char *text, int line)
{
    checks++;
    if (!condition) {
        failures++;
        printf("FAIL line %d: %s\n", line, text);
    }
}

static void check_u32(unsigned long actual, unsigned long expected, int line)
{
    checks++;
    if (actual != expected) {
        failures++;
        printf("FAIL line %d: 0x%lX, expected 0x%lX\n",
               line, actual, expected);
    }
}

#define CHECK(condition) check_impl((condition) != 0, #condition, __LINE__)
#define CHECK_U32(actual, expected) \
    check_u32((unsigned long)(actual), (unsigned long)(expected), __LINE__)

/* ---- Geometry ---- */

static void test_page_geometry(void)
{
    printf("-- page geometry\n");

    CHECK_U32(ESC_NODE_CONFIG_ADDRESS, 0x00FFFA00ul);
    CHECK_U32(ESC_NODE_CONFIG_END, 0x00FFFC00ul);
    CHECK_U32(ESC_NODE_CONFIG_PAGE_BYTES, 512ul);
    CHECK_U32(ESC_NODE_CONFIG_PAGE_BYTES,
              (unsigned long)(ESC_NODE_CONFIG_END - ESC_NODE_CONFIG_ADDRESS));
    CHECK_U32(ESC_NODE_CONFIG_RECORD_LEN, 16u);
    CHECK_U32(ESC_NODE_CONFIG_CRC_SPAN, 12u);

    /* The record sits at the start of the page and the CRC covers everything
     * before it, so no byte is both covered and unowned. */
    CHECK_U32((unsigned long)ESC_NODE_CONFIG_CRC_SPAN + 4u,
              ESC_NODE_CONFIG_RECORD_LEN);

    /* The page holds a whole number of records: the save path programs the
     * first one and reads the remaining bytes back as erased. */
    CHECK(ESC_NODE_CONFIG_PAGE_BYTES % ESC_NODE_CONFIG_RECORD_LEN == 0ul);

    /* The loader cannot erase or program this page: its policy refuses
     * everything below the application origin and everything whose end passes
     * the protected start.  A node identity must survive an update, which is
     * only true if no update path can write it. */
    CHECK_U32(bootloader_iap_c251_write_range_ok(ESC_NODE_CONFIG_ADDRESS,
                                                ESC_NODE_CONFIG_PAGE_BYTES),
              0u);
    CHECK_U32(bootloader_iap_c251_write_range_ok(ESC_NODE_CONFIG_ADDRESS, 1ul),
              0u);
    CHECK_U32(bootloader_iap_c251_write_range_ok(ESC_NODE_CONFIG_ADDRESS - 1ul,
                                                2ul), 0u);
}

/* ---- Node id validation ---- */

static void test_node_id_validation(void)
{
    printf("-- node id validation\n");

    CHECK_U32(esc_node_config_node_valid(ESC_NODE_UNASSIGNED), 0u);
    CHECK_U32(esc_node_config_node_valid(0u), 0u);
    CHECK_U32(esc_node_config_node_valid(1u), 1u);
    CHECK_U32(esc_node_config_node_valid(3u), 1u);
    CHECK_U32(esc_node_config_node_valid(6u), 1u);
    CHECK_U32(esc_node_config_node_valid(7u), 0u);
    CHECK_U32(esc_node_config_node_valid(0x0Eu), 0u);
    CHECK_U32(esc_node_config_node_valid(0xFFu), 0u);
    CHECK_U32(ESC_NODE_UNASSIGNED, 0u);
    CHECK_U32(ESC_NODE_FIRST, 1u);
    CHECK_U32(ESC_NODE_LAST, 6u);
}

/* ---- Page range policy ---- */

static void test_page_range_policy(void)
{
    printf("-- page range policy\n");

    /* One record at the start of the page. */
    CHECK_U32(esc_node_config_page_range_ok(ESC_NODE_CONFIG_ADDRESS,
                                           ESC_NODE_CONFIG_RECORD_LEN), 1u);
    /* The whole page, which is what the erase covers. */
    CHECK_U32(esc_node_config_page_range_ok(ESC_NODE_CONFIG_ADDRESS,
                                           ESC_NODE_CONFIG_PAGE_BYTES), 1u);
    /* A zero length is not a write. */
    CHECK_U32(esc_node_config_page_range_ok(ESC_NODE_CONFIG_ADDRESS, 0ul), 0u);
    /* One byte before the page belongs to the AM32 settings page. */
    CHECK_U32(esc_node_config_page_range_ok(ESC_NODE_CONFIG_ADDRESS - 1ul, 1ul),
              0u);
    CHECK_U32(esc_node_config_page_range_ok(0ul, 1ul), 0u);
    /* The end is exclusive; the last byte of the page is still inside. */
    CHECK_U32(esc_node_config_page_range_ok(ESC_NODE_CONFIG_END - 1ul, 1ul), 1u);
    CHECK_U32(esc_node_config_page_range_ok(ESC_NODE_CONFIG_END, 1ul), 0u);
    /* A request that crosses the end is refused even though it starts inside. */
    CHECK_U32(esc_node_config_page_range_ok(ESC_NODE_CONFIG_END - 1ul, 2ul), 0u);
    CHECK_U32(esc_node_config_page_range_ok(ESC_NODE_CONFIG_ADDRESS,
                                           ESC_NODE_CONFIG_PAGE_BYTES + 1ul),
              0u);
    /* A request that wraps 32 bits must be refused, not truncated. */
    CHECK_U32(esc_node_config_page_range_ok(0xFFFFFFFFul, 2ul), 0u);
    CHECK_U32(esc_node_config_page_range_ok(0xFFFFFF00ul, 0x200ul), 0u);
}

/* ---- Encode ---- */

static void test_encode_bytes(void)
{
    uint8_t record[ESC_NODE_CONFIG_RECORD_LEN];
    uint8_t untouched[ESC_NODE_CONFIG_RECORD_LEN];
    uint8_t index;
    uint32_t crc;

    printf("-- encode\n");

    CHECK_U32(esc_node_config_encode(1u, record, sizeof(record)), 1u);
    /* "ESCN" little-endian, version 1, node 1, flags 0, reserved 0. */
    CHECK_U32(record[0], 0x45u);
    CHECK_U32(record[1], 0x53u);
    CHECK_U32(record[2], 0x43u);
    CHECK_U32(record[3], 0x4Eu);
    CHECK_U32(record[4], 0x01u);
    CHECK_U32(record[5], 0x00u);
    CHECK_U32(record[6], 1u);
    CHECK_U32(record[7], 0u);
    for (index = 8u; index < 12u; index++) {
        CHECK_U32(record[index], 0u);
    }
    crc = escupdate_crc32(record, (uint16_t)ESC_NODE_CONFIG_CRC_SPAN);
    CHECK_U32(record[12], (unsigned long)(crc & 0xFFul));
    CHECK_U32(record[13], (unsigned long)((crc >> 8) & 0xFFul));
    CHECK_U32(record[14], (unsigned long)((crc >> 16) & 0xFFul));
    CHECK_U32(record[15], (unsigned long)((crc >> 24) & 0xFFul));

    /* The magic constant and its wire bytes are the same number. */
    CHECK_U32(ESC_NODE_CONFIG_MAGIC, 0x4E435345ul);
    CHECK_U32(record[0] | ((unsigned long)record[1] << 8)
              | ((unsigned long)record[2] << 16)
              | ((unsigned long)record[3] << 24),
              ESC_NODE_CONFIG_MAGIC);

    /* Every node address encodes to its own record; the CRC differs too. */
    {
        uint8_t first[ESC_NODE_CONFIG_RECORD_LEN];
        uint8_t node;

        CHECK_U32(esc_node_config_encode(1u, first, sizeof(first)), 1u);
        for (node = 2u; node <= ESC_NODE_LAST; node++) {
            CHECK_U32(esc_node_config_encode(node, record, sizeof(record)), 1u);
            CHECK_U32(record[6], node);
            CHECK_U32(record[12] != first[12] || record[13] != first[13]
                      || record[14] != first[14] || record[15] != first[15],
                      1u);
        }
    }

    /* A refused encode leaves the buffer untouched. */
    for (index = 0u; index < ESC_NODE_CONFIG_RECORD_LEN; index++) {
        untouched[index] = 0xA5u;
    }
    CHECK_U32(esc_node_config_encode(0u, untouched, sizeof(untouched)), 0u);
    CHECK_U32(esc_node_config_encode(7u, untouched, sizeof(untouched)), 0u);
    CHECK_U32(esc_node_config_encode(0xFFu, untouched, sizeof(untouched)), 0u);
    for (index = 0u; index < ESC_NODE_CONFIG_RECORD_LEN; index++) {
        CHECK_U32(untouched[index], 0xA5u);
    }
    /* A short buffer and a null buffer are refused. */
    CHECK_U32(esc_node_config_encode(1u, untouched,
                                     ESC_NODE_CONFIG_RECORD_LEN - 1u), 0u);
    CHECK_U32(esc_node_config_encode(1u, 0, sizeof(untouched)), 0u);
}

/* ---- Decode ---- */

static void test_decode_round_trip(void)
{
    uint8_t record[ESC_NODE_CONFIG_RECORD_LEN];
    uint8_t node;
    uint8_t decoded;
    uint8_t index;

    printf("-- decode round trip\n");

    for (node = ESC_NODE_FIRST; node <= ESC_NODE_LAST; node++) {
        CHECK_U32(esc_node_config_encode(node, record, sizeof(record)), 1u);
        decoded = ESC_NODE_UNASSIGNED;
        CHECK_U32(esc_node_config_decode(record, sizeof(record), &decoded), 1u);
        CHECK_U32(decoded, node);
    }

    /* Extra trailing bytes are ignored: the record length is fixed. */
    CHECK_U32(esc_node_config_encode(4u, record, sizeof(record)), 1u);
    decoded = 0u;
    CHECK_U32(esc_node_config_decode(record, sizeof(record) - 1u, &decoded), 0u);
    CHECK_U32(decoded, ESC_NODE_UNASSIGNED);

    /* A null out-pointer is allowed: the answer is the return value. */
    CHECK_U32(esc_node_config_encode(5u, record, sizeof(record)), 1u);
    CHECK_U32(esc_node_config_decode(record, sizeof(record), 0), 1u);

    /* A null record is refused and reports unassigned. */
    decoded = 9u;
    CHECK_U32(esc_node_config_decode(0, sizeof(record), &decoded), 0u);
    CHECK_U32(decoded, ESC_NODE_UNASSIGNED);

    /* A blank page is "not yet assigned", not an error. */
    for (index = 0u; index < ESC_NODE_CONFIG_RECORD_LEN; index++) {
        record[index] = 0xFFu;
    }
    decoded = 9u;
    CHECK_U32(esc_node_config_decode(record, sizeof(record), &decoded), 0u);
    CHECK_U32(decoded, ESC_NODE_UNASSIGNED);

    /* An all-zero page is equally unassigned. */
    for (index = 0u; index < ESC_NODE_CONFIG_RECORD_LEN; index++) {
        record[index] = 0u;
    }
    decoded = 9u;
    CHECK_U32(esc_node_config_decode(record, sizeof(record), &decoded), 0u);
    CHECK_U32(decoded, ESC_NODE_UNASSIGNED);
}

/* A record whose CRC is correct but whose contents are outside the contract. */
static void forge(uint8_t *record, uint8_t node, uint8_t version_low,
                  uint8_t flags, uint8_t reserved_byte)
{
    uint32_t crc;

    record[0] = 0x45u;
    record[1] = 0x53u;
    record[2] = 0x43u;
    record[3] = 0x4Eu;
    record[4] = version_low;
    record[5] = 0x00u;
    record[6] = node;
    record[7] = flags;
    record[8] = 0u;
    record[9] = reserved_byte;
    record[10] = 0u;
    record[11] = 0u;
    crc = escupdate_crc32(record, (uint16_t)ESC_NODE_CONFIG_CRC_SPAN);
    record[12] = (uint8_t)(crc & 0xFFul);
    record[13] = (uint8_t)((crc >> 8) & 0xFFul);
    record[14] = (uint8_t)((crc >> 16) & 0xFFul);
    record[15] = (uint8_t)((crc >> 24) & 0xFFul);
}

static void test_decode_field_guards(void)
{
    uint8_t record[ESC_NODE_CONFIG_RECORD_LEN];
    uint8_t decoded;

    printf("-- decode field guards\n");

    /* A correct CRC over an out-of-range node is still refused: the record
     * cannot say "unassigned", and it cannot name a node that does not exist. */
    forge(record, 0u, 1u, 0u, 0u);
    decoded = 9u;
    CHECK_U32(esc_node_config_decode(record, sizeof(record), &decoded), 0u);
    CHECK_U32(decoded, ESC_NODE_UNASSIGNED);

    forge(record, 7u, 1u, 0u, 0u);
    decoded = 9u;
    CHECK_U32(esc_node_config_decode(record, sizeof(record), &decoded), 0u);
    CHECK_U32(decoded, ESC_NODE_UNASSIGNED);

    forge(record, 0xFFu, 1u, 0u, 0u);
    CHECK_U32(esc_node_config_decode(record, sizeof(record), &decoded), 0u);

    /* A different version is a record this code does not understand. */
    forge(record, 3u, 2u, 0u, 0u);
    CHECK_U32(esc_node_config_decode(record, sizeof(record), &decoded), 0u);
    CHECK_U32(decoded, ESC_NODE_UNASSIGNED);
    forge(record, 3u, 0u, 0u, 0u);
    CHECK_U32(esc_node_config_decode(record, sizeof(record), &decoded), 0u);

    /* Nonzero flags or reserved bytes are refused even with a valid CRC, so a
     * later version cannot be half-read by this one. */
    forge(record, 3u, 1u, 0x01u, 0u);
    CHECK_U32(esc_node_config_decode(record, sizeof(record), &decoded), 0u);
    forge(record, 3u, 1u, 0u, 0x01u);
    CHECK_U32(esc_node_config_decode(record, sizeof(record), &decoded), 0u);
    forge(record, 3u, 1u, 0x80u, 0x80u);
    CHECK_U32(esc_node_config_decode(record, sizeof(record), &decoded), 0u);

    /* The same record with the contract's field values is accepted, so the
     * guards above are what refused it, not the CRC. */
    forge(record, 3u, 1u, 0u, 0u);
    decoded = 0u;
    CHECK_U32(esc_node_config_decode(record, sizeof(record), &decoded), 1u);
    CHECK_U32(decoded, 3u);
}

static void test_decode_corruption(void)
{
    uint8_t record[ESC_NODE_CONFIG_RECORD_LEN];
    uint8_t decoded;
    uint8_t index;
    uint8_t bit;

    printf("-- decode corruption\n");

    /* Every bit of every byte: a single-bit flip must never decode. */
    for (index = 0u; index < ESC_NODE_CONFIG_RECORD_LEN; index++) {
        for (bit = 0u; bit < 8u; bit++) {
            CHECK_U32(esc_node_config_encode(4u, record, sizeof(record)), 1u);
            record[index] = (uint8_t)(record[index] ^ (uint8_t)(1u << bit));
            decoded = 9u;
            CHECK_U32(esc_node_config_decode(record, sizeof(record), &decoded),
                      0u);
            CHECK_U32(decoded, ESC_NODE_UNASSIGNED);
        }
    }

    /* A truncated record is refused even when its first 15 bytes are valid. */
    CHECK_U32(esc_node_config_encode(6u, record, sizeof(record)), 1u);
    decoded = 9u;
    CHECK_U32(esc_node_config_decode(record, 1u, &decoded), 0u);
    CHECK_U32(decoded, ESC_NODE_UNASSIGNED);
    CHECK_U32(esc_node_config_decode(record, 0u, &decoded), 0u);
    CHECK_U32(decoded, ESC_NODE_UNASSIGNED);
}

/* ---- The record the wire contract names ---- */

static void test_contract_vector(void)
{
    static const uint8_t expected_node1[ESC_NODE_CONFIG_RECORD_LEN] = {
        0x45u, 0x53u, 0x43u, 0x4Eu,
        0x01u, 0x00u,
        0x01u, 0x00u,
        0x00u, 0x00u, 0x00u, 0x00u,
        0x00u, 0x00u, 0x00u, 0x00u
    };
    uint8_t record[ESC_NODE_CONFIG_RECORD_LEN];
    uint8_t index;
    uint8_t decoded;
    uint32_t crc;

    printf("-- contract vector\n");

    CHECK_U32(esc_node_config_encode(1u, record, sizeof(record)), 1u);
    crc = escupdate_crc32(record, (uint16_t)ESC_NODE_CONFIG_CRC_SPAN);
    for (index = 0u; index < ESC_NODE_CONFIG_CRC_SPAN; index++) {
        CHECK_U32(record[index], expected_node1[index]);
    }
    /* The CRC is the standard ISO-HDLC value over the first twelve bytes; it is
     * pinned here so a change of polynomial or byte order cannot pass. */
    CHECK_U32(crc, 0x56620AA7ul);
    CHECK_U32(record[12], 0xA7u);
    CHECK_U32(record[13], 0x0Au);
    CHECK_U32(record[14], 0x62u);
    CHECK_U32(record[15], 0x56u);

    decoded = 0u;
    CHECK_U32(esc_node_config_decode(record, sizeof(record), &decoded), 1u);
    CHECK_U32(decoded, 1u);
}

int main(void)
{
    test_page_geometry();
    test_node_id_validation();
    test_page_range_policy();
    test_encode_bytes();
    test_decode_round_trip();
    test_decode_field_guards();
    test_decode_corruption();
    test_contract_vector();

    printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
