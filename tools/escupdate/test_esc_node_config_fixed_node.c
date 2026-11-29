/*
 * test_esc_node_config_fixed_node.c
 *
 * Proves the compile-time node pin: esc_node_config_load() reports exactly the
 * ESCBUS_FIXED_NODE value the compiler was given, for every legal node 1..6.
 *
 * How the "no identity page" half is proven: this binary links no page reader
 * at all.  The C251 half of firmware/Src/esc_node_config.c, including the
 * far-pointer record read, is compiled out by ESC_NODE_CONFIG_HOST_TEST, so a
 * load() that consulted the page could not link here.  The pinned definition
 * lives in the shared half of that file, which is the same code the two
 * microcontrollers get, not a copy of it.
 *
 * The runner builds this file once per node with -DESCBUS_FIXED_NODE=n and once
 * without the define:
 *
 *   with the define    load() must return n, and n must be a legal node id;
 *   without it         no host load() exists, so the assertions here are the
 *                      preprocessor contract: the pin is absent, and 0 (the
 *                      "unassigned" state) is what a universal build starts
 *                      from.  The range rejection itself is a build-level
 *                      assertion in run_host_tests.py, which requires
 *                      -DESCBUS_FIXED_NODE=0 and =7 to fail to compile.
 *
 * No hardware, no IAP register and no flash model is involved.
 */

#include <stdio.h>

#include "esc_node_config.h"

static int checks;
static int failures;

#ifdef ESCBUS_FIXED_NODE
static void check_impl(int condition, const char *text, int line)
{
    checks++;
    if (!condition) {
        failures++;
        printf("FAIL line %d: %s\n", line, text);
    }
}

#define CHECK(condition) check_impl((condition) != 0, #condition, __LINE__)
#endif /* ESCBUS_FIXED_NODE: the universal build asserts values only */

static void check_u32(unsigned long actual, unsigned long expected, int line)
{
    checks++;
    if (actual != expected) {
        failures++;
        printf("FAIL line %d: 0x%lX, expected 0x%lX\n",
               line, actual, expected);
    }
}

#define CHECK_U32(actual, expected) \
    check_u32((unsigned long)(actual), (unsigned long)(expected), __LINE__)

int main(void)
{
    printf("-- fixed node define\n");

#ifdef ESCBUS_FIXED_NODE
    /* The constant the image was built with, reported unchanged.  Two calls
     * because a pinned node is a property of the build, not a latch that a
     * first read could clear. */
    CHECK_U32(ESCBUS_FIXED_NODE, esc_node_config_load());
    CHECK_U32(esc_node_config_load(), ESCBUS_FIXED_NODE);

    /* A pin is a node address, not the "unassigned" state: out-of-range values
     * never reach this point (esc_node_config.h refuses them), and the value
     * that does is one the wire protocol accepts. */
    CHECK_U32(esc_node_config_node_valid(esc_node_config_load()), 1u);
    CHECK(esc_node_config_load() >= ESC_NODE_FIRST);
    CHECK(esc_node_config_load() <= ESC_NODE_LAST);
#else
    /* Universal build: no pinned load exists on the host, and the identity the
     * runtime starts from without a page is "unassigned".  A node id of 0 is
     * never a build pin, which is what makes this branch's absence mean
     * something. */
    CHECK_U32(ESC_NODE_UNASSIGNED, 0u);
    CHECK_U32(esc_node_config_node_valid(ESC_NODE_UNASSIGNED), 0u);
#endif

    if (failures != 0) {
        printf("%d of %d check(s) failed\n", failures, checks);
        return 1;
    }
    printf("%d check(s) passed\n", checks);
    return 0;
}
