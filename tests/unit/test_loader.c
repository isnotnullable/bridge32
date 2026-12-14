/*
 * PE loader tests on small images built here byte by byte: relocation
 * types, delay-load imports (old VA-based and RVA-based descriptors),
 * imports by ordinal, missing imports, protections and corrupt images.
 * The test DLLs in tests/dll cover what a real linker produces.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "b32test.h"
#include "bridge32/bridge32.h"

#include <string.h>

#define PREF   0x12340000u
#define ISIZE  0x3000u

static void w16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void w32(uint8_t *p, uint32_t v) { w16(p, v); w16(p + 2, v >> 16); }
static uint32_t rd32(b32_process *p, uint32_t a) { uint32_t v = 0; b32_mem_read(b32_process_mem(p), a, &v, 4); return v; }
static uint16_t rd16(b32_process *p, uint32_t a) { uint16_t v = 0; b32_mem_read(b32_process_mem(p), a, &v, 2); return v; }

/* File layout equals image layout: headers at 0, .text (RWX) at 0x1000,
 * .reloc at 0x2000.
 *
 * 0x1000 f_v2:  call [iat_v2]; add eax,1; ret
 * 0x1010 f_v1:  mov eax,[iat_v1]; call eax; shl eax,4; push eax;
 *               call [iat_v1+4]; pop edx; add eax,edx; ret
 * 0x1800 iat_v2 (hostdl.dll!dfun), 0x1810 iat_v1 (hostdl1.dll!dfun2, #3)
 * 0x1820/0x1824 module handle slots, 0x1840/0x1850 name tables
 * 0x1900 HIGH, 0x1902 LOW, 0x1904 HIGHADJ, 0x1908 HIGHLOW data
 * 0x1A00 delay-load descriptors, 0x1C00 strings */
static void build(uint8_t *img)
{
    static const uint8_t f_v2[] = { 0xFF, 0x15, 0, 0, 0, 0, 0x83, 0xC0, 0x01, 0xC3 };
    static const uint8_t f_v1[] = { 0xA1, 0, 0, 0, 0, 0xFF, 0xD0, 0xC1, 0xE0, 0x04, 0x50,
                                    0xFF, 0x15, 0, 0, 0, 0, 0x5A, 0x01, 0xD0, 0xC3 };
    static const uint16_t rel[] = {
        0x3002, 0x3011, 0x301D,                 /* code operands */
        0x1900, 0x2902, 0x4904, 0x8000, 0x3908, /* HIGH, LOW, HIGHADJ (+low half), HIGHLOW */
        0x3A24, 0x3A28, 0x3A2C, 0x3A30,         /* v1 descriptor: name, hmod, iat, int */
        0x3850,                                 /* v1 name table entry (by name) */
        0x0000                                  /* padding */
    };
    uint8_t *opt = img + 0x98, *s;
    unsigned i;
    memset(img, 0, ISIZE);
    img[0] = 'M'; img[1] = 'Z';
    w32(img + 0x3C, 0x80);
    memcpy(img + 0x80, "PE\0\0", 4);
    w16(img + 0x84, 0x14C);
    w16(img + 0x86, 2);
    w16(img + 0x94, 0xE0);
    w16(img + 0x96, 0x2102);
    w16(opt, 0x10B);
    w32(opt + 28, PREF);
    w32(opt + 32, 0x1000);
    w32(opt + 36, 0x1000);
    w32(opt + 56, ISIZE);
    w32(opt + 60, 0x1000);
    w32(opt + 92, 16);
    w32(opt + 96 + 8 * 5, 0x2000);              /* base relocations */
    w32(opt + 100 + 8 * 5, 8 + sizeof rel);
    w32(opt + 96 + 8 * 13, 0x1A00);             /* delay-load imports */
    w32(opt + 100 + 8 * 13, 0x60);
    s = opt + 0xE0;
    memcpy(s, ".text", 5);
    w32(s + 8, 0x1000); w32(s + 12, 0x1000); w32(s + 16, 0x1000); w32(s + 20, 0x1000);
    w32(s + 36, 0xE0000020u);
    s += 40;
    memcpy(s, ".reloc", 6);
    w32(s + 8, 0x1000); w32(s + 12, 0x2000); w32(s + 16, 0x1000); w32(s + 20, 0x2000);
    w32(s + 36, 0x42000040u);

    memcpy(img + 0x1000, f_v2, sizeof f_v2);
    w32(img + 0x1002, PREF + 0x1800);
    memcpy(img + 0x1010, f_v1, sizeof f_v1);
    w32(img + 0x1011, PREF + 0x1810);
    w32(img + 0x101D, PREF + 0x1814);

    /* relocation data: target VA PREF+0x18000 */
    w16(img + 0x1900, (PREF + 0x18000) >> 16);
    w16(img + 0x1902, 0x5678);
    w16(img + 0x1904, (PREF + 0x18000 + 0x8000) >> 16);
    w32(img + 0x1908, PREF + 0x1C00);

    /* version 2 descriptor (RVAs) */
    w32(img + 0x1A00, 1);
    w32(img + 0x1A04, 0x1C00);
    w32(img + 0x1A08, 0x1820);
    w32(img + 0x1A0C, 0x1800);
    w32(img + 0x1A10, 0x1840);
    w32(img + 0x1840, 0x1C20);
    /* version 1 descriptor (VAs) */
    w32(img + 0x1A20, 0);
    w32(img + 0x1A24, PREF + 0x1C10);
    w32(img + 0x1A28, PREF + 0x1824);
    w32(img + 0x1A2C, PREF + 0x1810);
    w32(img + 0x1A30, PREF + 0x1850);
    w32(img + 0x1850, PREF + 0x1C30);
    w32(img + 0x1854, 0x80000003u);
    strcpy((char *)img + 0x1C00, "hostdl.dll");
    strcpy((char *)img + 0x1C10, "HOSTDL1.DLL");
    strcpy((char *)img + 0x1C22, "dfun");
    strcpy((char *)img + 0x1C32, "dfun2");

    w32(img + 0x2000, 0x1000);
    w32(img + 0x2004, 8 + sizeof rel);
    for (i = 0; i < sizeof rel / 2; i++) w16(img + 0x2008 + 2 * i, rel[i]);
}

static void ret_const(b32_cpu *c, void *user) { b32_cpu_set_reg(c, B32_EAX, (uint32_t)(uintptr_t)user); }

static b32_process *new_proc(int with_imports)
{
    b32_process *p = b32_process_create(NULL);
    if (p && with_imports) {
        b32_process_add_import(p, "hostdl", "dfun", ret_const, (void *)(uintptr_t)41, 0);
        b32_process_add_import(p, "hostdl1.dll", "dfun2", ret_const, (void *)(uintptr_t)3, 0);
        b32_process_add_import_ordinal(p, "Hostdl1", 3, ret_const, (void *)(uintptr_t)7, 0);
    }
    return p;
}

static void check_image(b32_process *p, b32_module *m)
{
    uint32_t base = b32_module_base(m), ret = 0, delta = base - PREF;
    CHECK_EQ(b32_module_size(m), ISIZE);
    CHECK_EQ(b32_module_entry(m), 0);
    CHECK_EQ(rd16(p, base + 0x1900), (PREF + 0x18000 + delta) >> 16);
    CHECK_EQ(rd16(p, base + 0x1902), 0x5678);   /* delta is a multiple of 64 KiB */
    CHECK_EQ(rd16(p, base + 0x1904), (PREF + 0x18000 + delta + 0x8000) >> 16);
    CHECK_EQ(rd32(p, base + 0x1908), base + 0x1C00);
    CHECK_EQ(rd32(p, base + 0x1A24), base + 0x1C10);
    CHECK(rd32(p, base + 0x1800) != 0);
    CHECK(rd32(p, base + 0x1810) != 0);
    CHECK_EQ(b32_process_call(p, base + 0x1000, B32_CDECL, NULL, 0, &ret, NULL), B32_EXIT_NONE);
    CHECK_EQ(ret, 42);
    CHECK_EQ(b32_process_call(p, base + 0x1010, B32_CDECL, NULL, 0, &ret, NULL), B32_EXIT_NONE);
    CHECK_EQ(ret, 3 * 16 + 7);
}

static uint8_t image[ISIZE];

static void t_preferred_base(void)
{
    b32_process *p = new_proc(1);
    b32_module *m = NULL;
    build(image);
    CHECK_EQ(b32_process_load(p, "synth.dll", image, ISIZE, 0, &m), B32_OK);
    CHECK(m != NULL);
    if (m) {
        CHECK_EQ(b32_module_base(m), PREF);
        check_image(p, m);
        CHECK(b32_process_find_module(p, "SYNTH") == m);
        CHECK(!strcmp(b32_module_name(m), "synth.dll"));
    }
    b32_process_destroy(p);
}

static void t_relocated(void)
{
    b32_process *p = new_proc(1);
    b32_module *m = NULL, *m2 = NULL;
    build(image);
    /* occupy the preferred base */
    CHECK_EQ(b32_mem_map(b32_process_mem(p), PREF, 0x10000, B32_PROT_RW), B32_OK);
    CHECK_EQ(b32_process_load(p, "synth.dll", image, ISIZE, 0, &m), B32_OK);
    if (m) {
        CHECK(b32_module_base(m) != PREF);
        CHECK_EQ(b32_module_base(m) & 0xFFFF, 0);
        check_image(p, m);
    }
    /* a second copy under another name goes somewhere else again */
    CHECK_EQ(b32_process_load(p, "synth2.dll", image, ISIZE, 0, &m2), B32_OK);
    if (m && m2) {
        CHECK(b32_module_base(m2) != b32_module_base(m));
        check_image(p, m2);
    }
    b32_process_destroy(p);
}

static void t_protections(void)
{
    b32_process *p = new_proc(1);
    b32_module *m = NULL;
    build(image);
    CHECK_EQ(b32_process_load(p, NULL, image, ISIZE, 0, &m), B32_OK);
    if (m) {
        CHECK(!strcmp(b32_module_name(m), "unnamed.dll"));   /* no export table */
        b32_mem *mem = b32_process_mem(p);
        CHECK_EQ(b32_mem_query(mem, PREF), B32_PROT_READ);             /* headers */
        CHECK_EQ(b32_mem_query(mem, PREF + 0x1000), B32_PROT_RWX);     /* .text */
        CHECK_EQ(b32_mem_query(mem, PREF + 0x2000), B32_PROT_READ);    /* .reloc */
        CHECK_EQ(b32_mem_query(mem, PREF + 0x3000), -1);
    }
    b32_process_destroy(p);
}

static void t_missing_import(void)
{
    b32_process *p = new_proc(0);
    b32_module *m = NULL;
    b32_exit_info info;
    uint32_t ret = 0;
    build(image);
    CHECK_EQ(b32_process_load(p, "synth.dll", image, ISIZE, 0, &m), B32_OK);
    if (m) {
        CHECK_EQ(b32_process_call(p, PREF + 0x1000, B32_CDECL, NULL, 0, &ret, &info), B32_EXIT_UNIMPLEMENTED);
        CHECK(strstr(b32_process_last_error(p), "dfun") != NULL);
        CHECK(strstr(b32_process_last_error(p), "hostdl") != NULL);
        /* registers and esp are back where they were */
        CHECK_EQ(b32_process_call(p, PREF + 0x1010, B32_CDECL, NULL, 0, &ret, &info), B32_EXIT_UNIMPLEMENTED);
        CHECK(strstr(b32_process_last_error(p), "dfun2") != NULL);
    }
    b32_process_destroy(p);
}

static void t_bad_images(void)
{
    b32_process *p = new_proc(1);
    b32_module *m = (b32_module *)&m;
    build(image);
    CHECK_EQ(b32_process_load(p, "x", image, 32, 0, &m), B32_ERR_BADIMAGE);
    CHECK(m == NULL);
    CHECK_EQ(b32_process_load(p, "x", image, 0x200, 0, &m), B32_ERR_BADIMAGE);   /* sections cut off */
    image[0x84] = 0x64; image[0x85] = 0x86;                                       /* x64 machine */
    CHECK_EQ(b32_process_load(p, "x", image, ISIZE, 0, &m), B32_ERR_BADIMAGE);
    build(image);
    image[0x2008] = 0x00; image[0x2009] = 0xA0; /* type 10 at page offset 0 */
    w32(image + 0x2004, 16);
    CHECK_EQ(b32_mem_map(b32_process_mem(p), PREF, 0x10000, B32_PROT_RW), B32_OK);
    CHECK_EQ(b32_process_load(p, "x", image, ISIZE, 0, &m), B32_ERR_BADIMAGE);   /* unknown reloc type */
    build(image);
    w32(image + 0x1A04, 0x7FFFFFF0u);           /* delay-load DLL name out of range */
    CHECK_EQ(b32_process_load(p, "x", image, ISIZE, 0, &m), B32_ERR_BADIMAGE);
    CHECK(b32_process_find_module(p, "x") == NULL);
    /* nothing was left mapped: a good load still fits at the same place */
    build(image);
    CHECK_EQ(b32_process_load(p, "x", image, ISIZE, 0, &m), B32_OK);
    b32_process_destroy(p);
}

B32T_SUITE(b32t_loader) = {
    { "loader.preferred_base", t_preferred_base },
    { "loader.relocated", t_relocated },
    { "loader.protections", t_protections },
    { "loader.missing_import", t_missing_import },
    { "loader.bad_images", t_bad_images },
    B32T_END
};
