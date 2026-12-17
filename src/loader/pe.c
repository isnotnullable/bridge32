/*
 * PE32 (x86) loader.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * Written from Microsoft's PE/COFF specification. The image is assembled in
 * a host buffer (headers, sections, relocations, import tables), copied into
 * guest memory in one write, and only then given its section protections.
 */
#include "process.h"

#include <stdio.h>
#include <stdlib.h>

/* ---- PE constants -------------------------------------------------------- */

#define IMAGE_FILE_MACHINE_I386   0x014C
#define IMAGE_FILE_DLL            0x2000
#define IMAGE_NT_OPTIONAL_HDR32   0x010B
#define DIR_EXPORT      0
#define DIR_IMPORT      1
#define DIR_BASERELOC   5
#define DIR_TLS         9
#define DIR_DELAYIMPORT 13
#define SCN_CNT_CODE    0x00000020u
#define SCN_CNT_UNINIT  0x00000080u
#define SCN_MEM_EXECUTE 0x20000000u
#define SCN_MEM_READ    0x40000000u
#define SCN_MEM_WRITE   0x80000000u
#define REL_ABSOLUTE 0
#define REL_HIGH     1
#define REL_LOW      2
#define REL_HIGHLOW  3
#define REL_HIGHADJ  4
#define DLL_PROCESS_ATTACH 1

static uint16_t ld16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t ld32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void st16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void st32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

typedef struct {
    b32_process *p;
    uint8_t *img;            /* host copy, size bytes */
    uint32_t size;
    uint32_t base;           /* where it goes in the guest */
    uint32_t pref_base;
    uint32_t dirs_rva[16], dirs_size[16];
    uint32_t ndirs;
} image_t;

static int rva_ok(const image_t *im, uint32_t rva, uint32_t len)
{
    return rva <= im->size && len <= im->size - rva;
}

/* NUL-terminated string at rva, or NULL if it runs off the image. */
static const char *rva_str(const image_t *im, uint32_t rva)
{
    uint32_t i;
    if (rva >= im->size) return NULL;
    for (i = rva; i < im->size; i++) if (im->img[i] == 0) return (const char *)im->img + rva;
    return NULL;
}

/* ---- relocations --------------------------------------------------------- */

static b32_status relocate(image_t *im)
{
    uint32_t delta = im->base - im->pref_base, rva, end;
    if (delta == 0) return B32_OK;
    if (im->ndirs <= DIR_BASERELOC || im->dirs_size[DIR_BASERELOC] == 0) {
        b32_proc_error(im->p, "image must move to %08x but has no relocations", (unsigned)im->base);
        return B32_ERR_BADIMAGE;
    }
    rva = im->dirs_rva[DIR_BASERELOC];
    end = rva + im->dirs_size[DIR_BASERELOC];
    if (!rva_ok(im, rva, im->dirs_size[DIR_BASERELOC])) return B32_ERR_BADIMAGE;
    while (rva + 8 <= end) {
        uint32_t page = ld32(im->img + rva), bsize = ld32(im->img + rva + 4), i, n;
        if (bsize < 8 || bsize > end - rva) break;
        n = (bsize - 8) / 2;
        for (i = 0; i < n; i++) {
            uint16_t e = ld16(im->img + rva + 8 + 2 * i);
            uint32_t type = e >> 12, at = page + (e & 0xFFF);
            switch (type) {
            case REL_ABSOLUTE:
                break;
            case REL_HIGHLOW:
                if (!rva_ok(im, at, 4)) return B32_ERR_BADIMAGE;
                st32(im->img + at, ld32(im->img + at) + delta);
                break;
            case REL_HIGH:
                if (!rva_ok(im, at, 2)) return B32_ERR_BADIMAGE;
                st16(im->img + at, ld16(im->img + at) + (delta >> 16));
                break;
            case REL_LOW:
                if (!rva_ok(im, at, 2)) return B32_ERR_BADIMAGE;
                st16(im->img + at, ld16(im->img + at) + (delta & 0xFFFF));
                break;
            case REL_HIGHADJ: {
                uint32_t v;
                if (i + 1 >= n || !rva_ok(im, at, 2)) return B32_ERR_BADIMAGE;
                v = ((uint32_t)ld16(im->img + at) << 16) +
                    (uint32_t)(int32_t)(int16_t)ld16(im->img + rva + 8 + 2 * (i + 1));
                v += delta + 0x8000u;
                st16(im->img + at, v >> 16);
                i++;
                break;
            }
            default:
                b32_proc_error(im->p, "unsupported relocation type %u", (unsigned)type);
                return B32_ERR_BADIMAGE;
            }
        }
        rva += bsize;
    }
    return B32_OK;
}

/* ---- imports ------------------------------------------------------------- */

/* Fills one import address table. lookup is the name table (INT) RVA; iat
 * the address table RVA. va_based: entries and names are VAs (old-style
 * delay-load descriptors), already relocated to im->base. */
static b32_status bind_table(image_t *im, const char *dll, uint32_t lookup, uint32_t iat, int va_based)
{
    uint32_t k;
    for (k = 0;; k++) {
        uint32_t ent, addr;
        if (!rva_ok(im, lookup + 4 * k, 4) || !rva_ok(im, iat + 4 * k, 4)) return B32_ERR_BADIMAGE;
        ent = ld32(im->img + lookup + 4 * k);
        if (ent == 0) break;
        if (ent & 0x80000000u) {
            addr = b32_proc_resolve(im->p, dll, NULL, (uint16_t)(ent & 0xFFFF), 0);
        } else {
            uint32_t hn = va_based ? ent - im->base : ent;
            const char *fname = rva_str(im, hn + 2);
            if (!fname) return B32_ERR_BADIMAGE;
            addr = b32_proc_resolve(im->p, dll, fname, 0, 0);
        }
        if (!addr) return B32_ERR_NOMEM;
        st32(im->img + iat + 4 * k, addr);
    }
    return B32_OK;
}

static b32_status bind_imports(image_t *im)
{
    uint32_t d, dsz;
    b32_status st;
    if (im->ndirs > DIR_IMPORT && im->dirs_size[DIR_IMPORT]) {
        for (d = im->dirs_rva[DIR_IMPORT];; d += 20) {
            uint32_t oft, name, ft;
            const char *dll;
            if (!rva_ok(im, d, 20)) return B32_ERR_BADIMAGE;
            oft = ld32(im->img + d);
            name = ld32(im->img + d + 12);
            ft = ld32(im->img + d + 16);
            if (name == 0 && ft == 0) break;
            dll = rva_str(im, name);
            if (!dll) return B32_ERR_BADIMAGE;
            st = bind_table(im, dll, oft ? oft : ft, ft, 0);
            if (st != B32_OK) return st;
        }
    }
    /* Delay-load imports are bound now, like normal imports, so the
     * linker's delay helper never runs. */
    if (im->ndirs > DIR_DELAYIMPORT && (dsz = im->dirs_size[DIR_DELAYIMPORT]) != 0) {
        for (d = im->dirs_rva[DIR_DELAYIMPORT];; d += 32) {
            uint32_t attrs, name, hmod, iat, intt, sub;
            const char *dll;
            if (!rva_ok(im, d, 32)) return B32_ERR_BADIMAGE;
            attrs = ld32(im->img + d);
            name = ld32(im->img + d + 4);
            hmod = ld32(im->img + d + 8);
            iat = ld32(im->img + d + 12);
            intt = ld32(im->img + d + 16);
            if (name == 0) break;
            sub = (attrs & 1) ? 0 : im->base;      /* version 1 descriptors hold VAs */
            dll = rva_str(im, name - sub);
            if (!dll) return B32_ERR_BADIMAGE;
            st = bind_table(im, dll, intt - sub, iat - sub, !(attrs & 1));
            if (st != B32_OK) return st;
            if (hmod && rva_ok(im, hmod - sub, 4)) {
                b32_module *m = b32_process_find_module(im->p, dll);
                st32(im->img + hmod - sub, m ? m->base : 0x00010000u);
            }
        }
    }
    return B32_OK;
}

/* ---- exports ------------------------------------------------------------- */

static const uint8_t *mod_img(const b32_module *m)
{
    return (const uint8_t *)b32_mem_host_ptr(m->proc->mem, m->base, m->size);
}

static const char *mod_str(const b32_module *m, uint32_t rva)
{
    const uint8_t *img = mod_img(m);
    uint32_t i;
    if (!img || rva >= m->size) return NULL;
    for (i = rva; i < m->size; i++) if (img[i] == 0) return (const char *)img + rva;
    return NULL;
}

/* Turns a function RVA into an address, following a forwarder string. */
static uint32_t export_target(b32_module *m, uint32_t frva, int depth)
{
    const char *fwd, *dot;
    char dll[256];
    size_t n;
    if (frva == 0) return 0;
    if (frva < m->export_rva || frva >= m->export_rva + m->export_size) return m->base + frva;
    fwd = mod_str(m, frva);
    if (!fwd || !(dot = strrchr(fwd, '.'))) return 0;
    n = (size_t)(dot - fwd);
    if (n >= sizeof dll) return 0;
    memcpy(dll, fwd, n);
    dll[n] = 0;
    if (dot[1] == '#') return b32_proc_resolve(m->proc, dll, NULL, (uint16_t)strtoul(dot + 2, NULL, 10), depth);
    return b32_proc_resolve(m->proc, dll, dot + 1, 0, depth);
}

uint32_t b32_module_export_ordinal_depth(b32_module *m, uint16_t ordinal, int depth)
{
    const uint8_t *img = mod_img(m);
    uint32_t e = m->export_rva, obase, nfunc, afunc, idx;
    if (!img || !e || e + 40 > m->size) return 0;
    obase = ld32(img + e + 16);
    nfunc = ld32(img + e + 20);
    afunc = ld32(img + e + 28);
    if (ordinal < obase) return 0;
    idx = ordinal - obase;
    if (idx >= nfunc || afunc + 4 * (idx + 1) > m->size) return 0;
    return export_target(m, ld32(img + afunc + 4 * idx), depth);
}

uint32_t b32_module_export_depth(b32_module *m, const char *name, int depth)
{
    const uint8_t *img = mod_img(m);
    uint32_t e = m->export_rva, nfunc, nnames, afunc, anames, aords, lo, hi, i;
    if (!img || !e || !name || e + 40 > m->size) return 0;
    nfunc = ld32(img + e + 20);
    nnames = ld32(img + e + 24);
    afunc = ld32(img + e + 28);
    anames = ld32(img + e + 32);
    aords = ld32(img + e + 36);
    if ((uint64_t)anames + 4ull * nnames > m->size || (uint64_t)aords + 2ull * nnames > m->size ||
        (uint64_t)afunc + 4ull * nfunc > m->size)
        return 0;
    /* names are sorted: binary search, then a linear pass for odd linkers */
    lo = 0; hi = nnames;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        const char *s = mod_str(m, ld32(img + anames + 4 * mid));
        int c;
        if (!s) break;
        c = strcmp(name, s);
        if (c == 0) { i = mid; goto found; }
        if (c < 0) hi = mid; else lo = mid + 1;
    }
    for (i = 0; i < nnames; i++) {
        const char *s = mod_str(m, ld32(img + anames + 4 * i));
        if (s && !strcmp(name, s)) goto found;
    }
    return 0;
found:
    {
        uint32_t idx = ld16(img + aords + 2 * i);
        if (idx >= nfunc) return 0;
        return export_target(m, ld32(img + afunc + 4 * idx), depth);
    }
}

uint32_t b32_module_export(b32_module *m, const char *name) { return m ? b32_module_export_depth(m, name, 0) : 0; }
uint32_t b32_module_export_ordinal(b32_module *m, uint16_t o) { return m ? b32_module_export_ordinal_depth(m, o, 0) : 0; }
const char *b32_module_name(const b32_module *m) { return m->name; }
uint32_t b32_module_base(const b32_module *m) { return m->base; }
uint32_t b32_module_size(const b32_module *m) { return m->size; }
uint32_t b32_module_entry(const b32_module *m) { return m->entry; }

/* ---- TLS and initialisation ---------------------------------------------- */

static uint32_t grd32(b32_process *p, uint32_t a)
{
    uint32_t v = 0;
    b32_mem_read(p->mem, a, &v, 4);
    return v;
}

static b32_status call_init(b32_module *m, uint32_t fn, const char *what, uint32_t reason)
{
    uint32_t args[3], ret = 0;
    b32_exit_info info;
    b32_exit r;
    args[0] = m->base; args[1] = reason; args[2] = 0;
    r = b32_process_call(m->proc, fn, B32_CC_STDCALL, args, 3, &ret, &info);
    if (r != B32_EXIT_NONE) {
        if (m->proc->cur->exiting || m->proc->dying) return B32_ERR_INIT;   /* the thread is ending */
        if (r != B32_EXIT_UNIMPLEMENTED)
            b32_proc_error(m->proc, "%s of %s stopped with exit %d at eip %08x",
                           what, m->name, (int)r, (unsigned)info.eip);
        return B32_ERR_INIT;
    }
    if (reason == DLL_PROCESS_ATTACH && !strcmp(what, "DllMain") && ret == 0) {
        b32_proc_error(m->proc, "DllMain of %s returned FALSE", m->name);
        return B32_ERR_INIT;
    }
    return B32_OK;
}

static b32_status setup_tls(b32_module *m)
{
    b32_process *p = m->proc;
    uint32_t dir = m->base + m->tls_rva, start, end, idx_addr, zero, len, block;
    if (!m->tls_rva) return B32_OK;
    start = grd32(p, dir);
    end = grd32(p, dir + 4);
    idx_addr = grd32(p, dir + 8);
    zero = grd32(p, dir + 16);
    if (end < start || end - start > (16u << 20) || zero > (16u << 20)) {
        b32_proc_error(p, "bad TLS directory in %s", m->name);
        return B32_ERR_BADIMAGE;
    }
    if (p->tls_count >= B32_MAX_TLS_MODULES) {
        b32_proc_error(p, "too many modules with TLS");
        return B32_ERR_NOMEM;
    }
    len = end - start;
    block = b32_proc_alloc(p, len + zero + 4, 16);
    if (!block) return B32_ERR_NOMEM;
    if (len) {
        const void *src = b32_mem_host_ptr(p->mem, start, len);
        if (!src) { b32_proc_error(p, "TLS template of %s outside the image", m->name); return B32_ERR_BADIMAGE; }
        b32_mem_write(p->mem, block, src, len);
    }
    m->tls_index = p->tls_count++;
    {
        uint32_t ix = (uint32_t)m->tls_index;
        b32_thread *t;
        b32_mem_write(p->mem, p->main_thread.tls_array + 4 * ix, &block, 4);
        if (idx_addr && b32_mem_write(p->mem, idx_addr, &ix, 4) != B32_OK) {
            b32_proc_error(p, "TLS index slot of %s not writable", m->name);
            return B32_ERR_BADIMAGE;
        }
        /* the threads that exist already get their blocks now */
        for (t = p->threads; t; t = t->next)
            if (t->tls_array && b32_pe_thread_tls(p, t, m) != B32_OK) return B32_ERR_NOMEM;
    }
    return B32_OK;
}

/* A copy of m's TLS template for thread t, from the guest heap. The
 * template is read from the image again: its initial values. */
static b32_status thread_tls_one(b32_process *p, b32_thread *t, b32_module *m)
{
    uint32_t dir = m->base + m->tls_rva, start, len, zero, block;
    if (m->tls_index < 0) return B32_OK;
    start = grd32(p, dir);
    len = grd32(p, dir + 4) - start;
    zero = grd32(p, dir + 16);
    block = b32_heap_alloc(p, len + zero + 4, 0, 1);
    if (!block) return B32_ERR_NOMEM;
    if (len) {
        const void *src = b32_mem_host_ptr(p->mem, start, len);
        if (src) b32_mem_write(p->mem, block, src, len);
    }
    b32_mem_write(p->mem, t->tls_array + 4 * (uint32_t)m->tls_index, &block, 4);
    return B32_OK;
}

b32_status b32_pe_thread_tls(b32_process *p, b32_thread *t, b32_module *m)
{
    if (m) return thread_tls_one(p, t, m);
    for (m = p->modules; m; m = m->next) {
        b32_status st = thread_tls_one(p, t, m);
        if (st != B32_OK) return st;
    }
    return B32_OK;
}

static void tls_callbacks(b32_module *m, uint32_t reason)
{
    uint32_t cbs, k;
    if (!m->tls_rva) return;
    cbs = grd32(m->proc, m->base + m->tls_rva + 12);
    for (k = 0; cbs && k < 64; k++) {
        uint32_t fn = grd32(m->proc, cbs + 4 * k);
        if (!fn) break;
        if (call_init(m, fn, "TLS callback", reason) != B32_OK) break;
    }
}

void b32_pe_thread_notify(b32_process *p, uint32_t reason)
{
    /* p->modules has the latest first: a thread's start goes to the
     * modules in load order, its end in the reverse */
    b32_module *list[256], *m;
    int n = 0, i;
    for (m = p->modules; m && n < 256; m = m->next)
        if (m->attached) list[n++] = m;
    for (i = 0; i < n; i++) {
        m = list[reason == 2 ? n - 1 - i : i];
        tls_callbacks(m, reason);
        if (m->entry && !m->no_thread_calls) call_init(m, m->entry, "DllMain", reason);
        if (p->cur->exiting == 2 || p->dying) break;
    }
}

static b32_status module_init(b32_module *m);

b32_status b32_module_init(b32_module *m)
{
    b32_status st;
    if (!m) return B32_ERR_INVAL;
    b32_proc_enter(m->proc);
    st = module_init(m);
    b32_proc_leave(m->proc);
    return st;
}

static b32_status module_init(b32_module *m)
{
    b32_status st;
    uint32_t cbs, k;
    if (m->initialised) return B32_OK;
    m->initialised = 1;
    st = setup_tls(m);
    if (st != B32_OK) return st;
    if (m->tls_rva) {
        cbs = grd32(m->proc, m->base + m->tls_rva + 12);
        for (k = 0; cbs && k < 64; k++) {
            uint32_t fn = grd32(m->proc, cbs + 4 * k);
            if (!fn) break;
            st = call_init(m, fn, "TLS callback", DLL_PROCESS_ATTACH);
            if (st != B32_OK) return st;
        }
    }
    if (m->entry) st = call_init(m, m->entry, "DllMain", DLL_PROCESS_ATTACH);
    /* from here on the module hears of threads that start and end */
    if (st == B32_OK) m->attached = 1;
    return st;
}

/* ---- the loader ---------------------------------------------------------- */

static uint32_t choose_base(b32_process *p, uint32_t pref, uint32_t size)
{
    uint32_t a, hint = 0x10000000u;
    uint64_t end = (uint64_t)pref + size;
    if (pref >= 0x10000 && (pref & 0xFFFF) == 0 && end <= 0x7FFE0000u &&
        b32_mem_find_free(p->mem, pref, size) == pref)
        return pref;
    /* 64 KiB granularity like Windows */
    for (;;) {
        a = b32_mem_find_free(p->mem, hint, size + 0x10000);
        if (!a) return 0;
        a = (a + 0xFFFF) & ~0xFFFFu;
        if (b32_mem_find_free(p->mem, a, size) == a) return a;
        hint = a + 0x10000;
    }
}

static int section_prot(uint32_t ch)
{
    int prot = 0;
    if (ch & (SCN_MEM_READ | SCN_MEM_EXECUTE | SCN_CNT_CODE)) prot |= B32_PROT_READ;
    if (ch & SCN_MEM_WRITE) prot |= B32_PROT_WRITE;
    if (ch & (SCN_MEM_EXECUTE | SCN_CNT_CODE)) prot |= B32_PROT_EXEC;
    if (!prot) prot = B32_PROT_READ;
    return prot;
}

b32_status b32_pe_load(b32_process *p, const char *name, const void *data, size_t dsize,
                       unsigned flags, b32_module **out)
{
    const uint8_t *f = (const uint8_t *)data;
    uint32_t pe, nsec, opt_size, opt, sec, sect_align, file_align, hdr_size, i;
    image_t im;
    b32_module *m = NULL;
    b32_status st;
    char key[256];

    if (out) *out = NULL;
    if (!p || !data) return B32_ERR_INVAL;
    memset(&im, 0, sizeof im);
    im.p = p;

    /* headers */
    if (dsize < 64 || f[0] != 'M' || f[1] != 'Z') { b32_proc_error(p, "not an MZ image"); return B32_ERR_BADIMAGE; }
    pe = ld32(f + 60);
    if ((uint64_t)pe + 24 > dsize || memcmp(f + pe, "PE\0\0", 4) != 0) { b32_proc_error(p, "no PE signature"); return B32_ERR_BADIMAGE; }
    if (ld16(f + pe + 4) != IMAGE_FILE_MACHINE_I386) { b32_proc_error(p, "not an x86 image"); return B32_ERR_BADIMAGE; }
    nsec = ld16(f + pe + 6);
    opt_size = ld16(f + pe + 20);
    opt = pe + 24;
    if (opt_size < 96 || (uint64_t)opt + opt_size > dsize || ld16(f + opt) != IMAGE_NT_OPTIONAL_HDR32) {
        b32_proc_error(p, "not a PE32 optional header");
        return B32_ERR_BADIMAGE;
    }
    im.pref_base = ld32(f + opt + 28);
    sect_align = ld32(f + opt + 32);
    file_align = ld32(f + opt + 36);
    im.size = ld32(f + opt + 56);
    hdr_size = ld32(f + opt + 60);
    im.ndirs = ld32(f + opt + 92);
    if (im.ndirs > 16) im.ndirs = 16;
    if (96 + 8 * im.ndirs > opt_size) im.ndirs = (opt_size - 96) / 8;
    for (i = 0; i < im.ndirs; i++) {
        im.dirs_rva[i] = ld32(f + opt + 96 + 8 * i);
        im.dirs_size[i] = ld32(f + opt + 100 + 8 * i);
    }
    (void)file_align;
    if (im.size == 0 || im.size > (512u << 20) || hdr_size > im.size || hdr_size > dsize) {
        b32_proc_error(p, "bad image size");
        return B32_ERR_BADIMAGE;
    }
    im.size = (im.size + 0xFFF) & ~0xFFFu;
    sec = opt + opt_size;
    if ((uint64_t)sec + 40ull * nsec > dsize) { b32_proc_error(p, "section table truncated"); return B32_ERR_BADIMAGE; }

    /* assemble the image in host memory */
    im.img = (uint8_t *)calloc(1, im.size);
    if (!im.img) return B32_ERR_NOMEM;
    memcpy(im.img, f, hdr_size);
    for (i = 0; i < nsec; i++) {
        const uint8_t *s = f + sec + 40 * i;
        uint32_t vsize = ld32(s + 8), va = ld32(s + 12), rsize = ld32(s + 16), rptr = ld32(s + 20);
        uint32_t n = rsize;
        if (vsize && n > vsize) n = vsize;
        if (n == 0) continue;
        if ((uint64_t)rptr + n > dsize || !rva_ok(&im, va, n)) {
            b32_proc_error(p, "section %u outside the file or image", (unsigned)i);
            st = B32_ERR_BADIMAGE;
            goto fail;
        }
        memcpy(im.img + va, f + rptr, n);
    }

    im.base = choose_base(p, im.pref_base, im.size);
    if (!im.base) { b32_proc_error(p, "no room for a %u-byte image", (unsigned)im.size); st = B32_ERR_NOMEM; goto fail; }
    if (im.base != im.pref_base)
        b32_proc_log(p, B32_LOG_INFO, "relocating %s from %08x to %08x", name ? name : "image",
                     (unsigned)im.pref_base, (unsigned)im.base);
    st = relocate(&im);
    if (st != B32_OK) goto fail;

    /* Map the range now so dependencies loaded while binding imports can't
     * take it; the contents are written once binding is done. */
    if (b32_mem_map(p->mem, im.base, im.size, B32_PROT_RW) != B32_OK) { st = B32_ERR_NOMEM; goto fail; }

    m = (b32_module *)calloc(1, sizeof *m);
    if (!m) { st = B32_ERR_NOMEM; goto fail_unmap; }
    m->proc = p;
    m->base = im.base;
    m->size = im.size;
    m->pref_base = im.pref_base;
    m->entry = ld32(f + opt + 16) ? im.base + ld32(f + opt + 16) : 0;
    m->tls_index = -1;
    if (im.ndirs > DIR_EXPORT) { m->export_rva = im.dirs_rva[DIR_EXPORT]; m->export_size = im.dirs_size[DIR_EXPORT]; }
    if (im.ndirs > DIR_TLS && im.dirs_size[DIR_TLS]) m->tls_rva = im.dirs_rva[DIR_TLS];
    if (!name && m->export_rva && rva_ok(&im, m->export_rva, 40)) name = rva_str(&im, ld32(im.img + m->export_rva + 12));
    if (!name) name = "unnamed.dll";
    b32_norm_dll(name, key);
    m->name = (char *)malloc(strlen(name) + 1);
    m->key = (char *)malloc(strlen(key) + 1);
    if (!m->name || !m->key) { st = B32_ERR_NOMEM; goto fail_unmap; }
    strcpy(m->name, name);
    strcpy(m->key, key);
    if (!(ld16(f + pe + 22) & IMAGE_FILE_DLL))
        b32_proc_log(p, B32_LOG_WARN, "%s is not marked as a DLL; loading it anyway", m->name);

    /* Register before binding so imports between DLLs that refer to each
     * other resolve to this module instead of loading it twice. Exports are
     * read from guest memory, so write the image once first. */
    m->next = p->modules;
    p->modules = m;
    b32_mem_write(p->mem, im.base, im.img, im.size);

    st = bind_imports(&im);
    if (st != B32_OK) {
        if (st == B32_ERR_BADIMAGE) b32_proc_error(p, "corrupt import table in %s", m->name);
        goto fail_unlink;
    }
    b32_mem_write(p->mem, im.base, im.img, im.size);

    /* protections: headers read-only, then each section */
    if (sect_align >= B32_PAGE_SIZE) {
        uint32_t hl = (hdr_size + 0xFFF) & ~0xFFFu;
        b32_mem_protect(p->mem, im.base, hl ? hl : 0x1000, B32_PROT_READ);
        for (i = 0; i < nsec; i++) {
            const uint8_t *s = f + sec + 40 * i;
            uint32_t vsize = ld32(s + 8), va = ld32(s + 12), rsize = ld32(s + 16), ch = ld32(s + 36);
            uint32_t len = vsize ? vsize : rsize;
            len = (len + sect_align - 1) & ~(sect_align - 1);
            len = (len + 0xFFF) & ~0xFFFu;
            if (!len || (va & 0xFFF) || !rva_ok(&im, va, len)) continue;
            b32_mem_protect(p->mem, im.base + va, len, section_prot(ch));
        }
    } else {
        /* sections share pages: leave the whole image readable, writable
         * and executable */
        b32_mem_protect(p->mem, im.base, im.size, B32_PROT_RWX);
    }
    free(im.img);
    im.img = NULL;

    b32_proc_log(p, B32_LOG_INFO, "loaded %s at %08x (%u bytes)", m->name, (unsigned)m->base, (unsigned)m->size);
    {
        /* The first module stands in for the main image in the PEB. */
        uint32_t peb_base = 0;
        b32_mem_read(p->mem, B32_PEB_ADDR + PEB_IMAGE_BASE, &peb_base, 4);
        if (!peb_base) b32_mem_write(p->mem, B32_PEB_ADDR + PEB_IMAGE_BASE, &m->base, 4);
    }
    if (out) *out = m;
    if (!(flags & B32_LOAD_NO_INIT)) return module_init(m);
    return B32_OK;

fail_unlink:
    {
        b32_module **pp = &p->modules;
        while (*pp && *pp != m) pp = &(*pp)->next;
        if (*pp) *pp = m->next;
    }
fail_unmap:
    b32_mem_unmap(p->mem, im.base, im.size);
fail:
    if (m) { free(m->name); free(m->key); free(m); }
    free(im.img);
    return st;
}

b32_status b32_process_load(b32_process *p, const char *name, const void *data, size_t size,
                            unsigned flags, b32_module **out)
{
    b32_status st;
    if (!p) return B32_ERR_INVAL;
    b32_proc_enter(p);
    st = b32_pe_load(p, name, data, size, flags, out);
    b32_proc_leave(p);
    return st;
}
