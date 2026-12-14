/*
 * Guest memory tests.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "b32test.h"
#include "bridge32/bridge32.h"

#include <string.h>

static void map_basics(void)
{
    b32_mem *m = b32_mem_create();
    uint8_t buf[16];
    CHECK(m != NULL);
    if (!m) return;
    CHECK_EQ(b32_mem_map(m, 0, 0x1000, B32_PROT_RW), B32_ERR_INVAL);          /* page 0 */
    CHECK_EQ(b32_mem_map(m, 0x10001, 0x1000, B32_PROT_RW), B32_ERR_INVAL);    /* unaligned */
    CHECK_EQ(b32_mem_map(m, 0x10000, 0, B32_PROT_RW), B32_ERR_INVAL);
    CHECK_EQ(b32_mem_map(m, 0x10000, 0x3000, B32_PROT_RW), B32_OK);
    CHECK_EQ(b32_mem_map(m, 0x12000, 0x1000, B32_PROT_RW), B32_ERR_EXISTS);
    CHECK_EQ(b32_mem_query(m, 0x10000), B32_PROT_RW);
    CHECK_EQ(b32_mem_query(m, 0x13000), -1);

    /* fresh pages read as zero */
    memset(buf, 0xAA, sizeof buf);
    CHECK_EQ(b32_mem_read(m, 0x10FF8, buf, 16), B32_OK);
    CHECK(buf[0] == 0 && buf[15] == 0);

    /* a write that crosses a page boundary */
    memcpy(buf, "0123456789abcdef", 16);
    CHECK_EQ(b32_mem_write(m, 0x10FF8, buf, 16), B32_OK);
    memset(buf, 0, sizeof buf);
    CHECK_EQ(b32_mem_read(m, 0x10FF8, buf, 16), B32_OK);
    CHECK(memcmp(buf, "0123456789abcdef", 16) == 0);
    CHECK(b32_mem_host_ptr(m, 0x10FF8, 16) != NULL);
    CHECK(b32_mem_host_ptr(m, 0x12FF8, 16) == NULL);              /* runs off the end */
    CHECK_EQ(b32_mem_read(m, 0x12FF8, buf, 16), B32_ERR_FAULT);

    /* protection changes, and the host still writes read-only pages */
    CHECK_EQ(b32_mem_protect(m, 0x10000, 0x1000, B32_PROT_READ), B32_OK);
    CHECK_EQ(b32_mem_query(m, 0x10000), B32_PROT_READ);
    CHECK_EQ(b32_mem_write(m, 0x10000, buf, 4), B32_OK);
    CHECK_EQ(b32_mem_protect(m, 0x20000, 0x1000, B32_PROT_READ), B32_ERR_FAULT);

    /* unmap and remap gives zeroed memory */
    CHECK_EQ(b32_mem_unmap(m, 0x10000, 0x3000), B32_OK);
    CHECK_EQ(b32_mem_query(m, 0x10000), -1);
    CHECK_EQ(b32_mem_map(m, 0x10000, 0x1000, B32_PROT_RW), B32_OK);
    CHECK_EQ(b32_mem_read(m, 0x10000, buf, 4), B32_OK);
    CHECK(buf[0] == 0 && buf[3] == 0);
    b32_mem_destroy(m);
}

static void top_of_address_space(void)
{
    b32_mem *m = b32_mem_create();
    uint32_t v = 0x11223344, r = 0;
    CHECK_EQ(b32_mem_map(m, 0xFFFFF000u, 0x1000, B32_PROT_RW), B32_OK);
    CHECK_EQ(b32_mem_write(m, 0xFFFFFFFCu, &v, 4), B32_OK);
    CHECK_EQ(b32_mem_read(m, 0xFFFFFFFCu, &r, 4), B32_OK);
    CHECK_EQ(r, 0x11223344);
    CHECK_EQ(b32_mem_read(m, 0xFFFFFFFEu, &r, 4), B32_ERR_FAULT);  /* would wrap */
    b32_mem_destroy(m);
}

static void find_free(void)
{
    b32_mem *m = b32_mem_create();
    CHECK_EQ(b32_mem_find_free(m, 0, 0x2000), 0x1000);                /* never page 0 */
    CHECK_EQ(b32_mem_map(m, 0x400000, 0x10000, B32_PROT_RW), B32_OK);
    CHECK_EQ(b32_mem_find_free(m, 0x400000, 0x1000), 0x410000);
    CHECK_EQ(b32_mem_find_free(m, 0x3FF000, 0x2000), 0x410000);
    CHECK_EQ(b32_mem_find_free(m, 0x3FF000, 0x1000), 0x3FF000);
    b32_mem_destroy(m);
}

B32T_SUITE(b32t_mem) = {
    { "mem.map_basics", map_basics },
    { "mem.top_of_address_space", top_of_address_space },
    { "mem.find_free", find_free },
    B32T_END
};
