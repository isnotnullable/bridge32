/*
 * Guest memory: a 4 GiB host reservation with software page permissions.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * The host keeps every committed page readable and writable; guest
 * permissions live in one flag byte per 4 KiB page and are checked by the
 * access helpers in b32_internal.h. That keeps faults precise and portable
 * and lets the host write into read-only guest pages when it loads images.
 *
 * On Linux and Windows the same memory is also mapped a second time, the
 * "guest view" (b32_mem.gbase), whose host page protection follows the
 * guest's: no access where the guest may not read, read-only where it may
 * not write or where translated code was built from the page. Translated
 * code (cpu/jit.c) reaches guest memory through that view without any
 * check and takes the host's fault instead. Everything else, C code
 * included, keeps using the first view and the flag bytes. The environment
 * variable BRIDGE32_FASTMEM=0 leaves the second view out.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE   /* memfd_create, fallocate */
#endif
#include "b32_internal.h"

#include <stdlib.h>

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#else
#  include <sys/mman.h>
#  include <unistd.h>
#  if defined(__linux__)
#    include <fcntl.h>
#    include <sys/syscall.h>
#  endif
#endif

#define B32_RESERVE_SIZE ((uint64_t)1 << 32)

/* ---- host primitives ---------------------------------------------------- */

static void *host_reserve(uint64_t size)
{
#ifdef _WIN32
    return VirtualAlloc(NULL, (SIZE_T)size, MEM_RESERVE, PAGE_NOACCESS);
#else
    void *p = mmap(NULL, (size_t)size, PROT_NONE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return p == MAP_FAILED ? NULL : p;
#endif
}

static void host_release(void *p, uint64_t size)
{
#ifdef _WIN32
    (void)size;
    VirtualFree(p, 0, MEM_RELEASE);
#else
    munmap(p, (size_t)size);
#endif
}

static int host_commit(void *p, size_t size)
{
#ifdef _WIN32
    return VirtualAlloc(p, size, MEM_COMMIT, PAGE_READWRITE) != NULL;
#else
    return mprotect(p, size, PROT_READ | PROT_WRITE) == 0;
#endif
}

static void host_decommit(void *p, size_t size)
{
#ifdef _WIN32
    VirtualFree(p, size, MEM_DECOMMIT);
#else
    /* Replacing the mapping drops the pages and gives zeroes next time. */
    mmap(p, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
#endif
}

static size_t host_page_size(void)
{
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwPageSize;
#else
    long ps = sysconf(_SC_PAGESIZE);
    return ps > 0 ? (size_t)ps : 4096;
#endif
}

/* ---- the two views ------------------------------------------------------- */

/* Maps one shared memory object twice: m->base (always readable and
 * writable where committed) and m->gbase (the guest view). Returns 0, with
 * nothing mapped, when the host can't. */
static int dual_open(b32_mem *m)
{
    const uint64_t size = B32_RESERVE_SIZE + B32_GUARD_SIZE;
#if defined(_WIN32)
    HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE | SEC_RESERVE,
                                  (DWORD)(size >> 32), (DWORD)size, NULL);
    void *a, *b = NULL;
    int tries;
    if (!h) return 0;
    a = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, (SIZE_T)size);
    /* The guest view goes right above a reserved, inaccessible area. A view
     * can't be mapped into a reservation, so find room for both, give it
     * back and take the two parts; another thread can get in between, so
     * try a few times. */
    for (tries = 0; a && !b && tries < 16; tries++) {
        uint8_t *p = (uint8_t *)VirtualAlloc(NULL, (SIZE_T)(size + B32_GLOW_SIZE), MEM_RESERVE, PAGE_NOACCESS);
        void *g;
        if (!p) break;
        VirtualFree(p, 0, MEM_RELEASE);
        g = VirtualAlloc(p, B32_GLOW_SIZE, MEM_RESERVE, PAGE_NOACCESS);
        if (!g) continue;
        b = MapViewOfFileEx(h, FILE_MAP_ALL_ACCESS, 0, 0, (SIZE_T)size, p + B32_GLOW_SIZE);
        if (!b) VirtualFree(g, 0, MEM_RELEASE);
    }
    if (!a || !b) {
        if (a) UnmapViewOfFile(a);
        CloseHandle(h);
        return 0;
    }
    m->base = (uint8_t *)a;
    m->gbase = (uint8_t *)b;
    m->hmap = h;
    return 1;
#elif defined(__linux__) && defined(SYS_memfd_create)
    int fd = (int)syscall(SYS_memfd_create, "bridge32", 1u /* MFD_CLOEXEC */);
    void *a, *b;
    if (fd < 0) return 0;
    if (ftruncate(fd, (off_t)size) != 0) { close(fd); return 0; }
    a = mmap(NULL, (size_t)size, PROT_NONE, MAP_SHARED | MAP_NORESERVE, fd, 0);
    /* the guest view, right above a reserved, inaccessible area */
    b = a != MAP_FAILED ? mmap(NULL, (size_t)(size + B32_GLOW_SIZE), PROT_NONE,
                               MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0) : MAP_FAILED;
    if (b != MAP_FAILED) {
        void *g = b;
        b = mmap((uint8_t *)g + B32_GLOW_SIZE, (size_t)size, PROT_NONE, MAP_SHARED | MAP_NORESERVE | MAP_FIXED, fd, 0);
        if (b == MAP_FAILED) munmap(g, (size_t)(size + B32_GLOW_SIZE));
    }
    if (a == MAP_FAILED || b == MAP_FAILED) {
        if (a != MAP_FAILED) munmap(a, (size_t)size);
        close(fd);
        return 0;
    }
    m->base = (uint8_t *)a;
    m->gbase = (uint8_t *)b;
    m->fd = fd;
    return 1;
#else
    (void)m; (void)size;
    return 0;
#endif
}

static void dual_close(b32_mem *m)
{
#if defined(_WIN32)
    UnmapViewOfFile(m->gbase);
    VirtualFree(m->gbase - B32_GLOW_SIZE, 0, MEM_RELEASE);
    UnmapViewOfFile(m->base);
    CloseHandle((HANDLE)m->hmap);
#elif defined(__linux__)
    munmap(m->gbase - B32_GLOW_SIZE, (size_t)(B32_RESERVE_SIZE + B32_GUARD_SIZE + B32_GLOW_SIZE));
    munmap(m->base, (size_t)(B32_RESERVE_SIZE + B32_GUARD_SIZE));
    close(m->fd);
#else
    (void)m;
#endif
}

/* Host protection of n bytes of a view: 0 none, 1 read, 2 read and write.
 * The pages are committed. */
static void view_protect(uint8_t *p, size_t n, int acc)
{
#if defined(_WIN32)
    DWORD old, pr = acc == 2 ? PAGE_READWRITE : acc == 1 ? PAGE_READONLY : PAGE_NOACCESS;
    /* a view's pages are committed in the section; this view may not have
     * touched them yet */
    if (acc) VirtualAlloc(p, n, MEM_COMMIT, pr);
    VirtualProtect(p, n, pr, &old);
#else
    mprotect(p, n, acc == 2 ? PROT_READ | PROT_WRITE : acc == 1 ? PROT_READ : PROT_NONE);
#endif
}

static int guest_access(uint8_t f)
{
    if (!(f & B32_PF_R)) return 0;
    return (f & (B32_PF_W | B32_PF_CODE)) == B32_PF_W ? 2 : 1;
}

/* Makes the guest view's protection of pages [p0, p0+n) follow their flags. */
static void gview_sync(b32_mem *m, uint32_t p0, uint32_t n)
{
    uint32_t i = 0;
    if (!m->gbase) return;
    while (i < n) {
        int acc = guest_access(m->pflags[p0 + i]);
        uint32_t k = i + 1;
        while (k < n && guest_access(m->pflags[p0 + k]) == acc) k++;
        view_protect(m->gbase + ((uint64_t)(p0 + i) << 12), (size_t)(k - i) << 12, acc);
        i = k;
    }
}

/* ---- public API --------------------------------------------------------- */

b32_mem *b32_mem_create(void)
{
    b32_mem *m = (b32_mem *)calloc(1, sizeof *m);
    const char *env = getenv("BRIDGE32_FASTMEM");
    if (!m) return NULL;
    m->pflags = (uint8_t *)calloc(B32_NUM_PAGES, 1);
    m->host_page = host_page_size();
    if (m->pflags && m->host_page == B32_PAGE_SIZE && !(env && env[0] == '0')) dual_open(m);
    if (!m->gbase) m->base = (uint8_t *)host_reserve(B32_RESERVE_SIZE + B32_GUARD_SIZE);
    if (!m->pflags || !m->base) {
        if (m->base) host_release(m->base, B32_RESERVE_SIZE + B32_GUARD_SIZE);
        free(m->pflags);
        free(m);
        return NULL;
    }
    return m;
}

void b32_mem_destroy(b32_mem *m)
{
    if (!m) return;
    if (m->gbase) dual_close(m);
    else host_release(m->base, B32_RESERVE_SIZE + B32_GUARD_SIZE);
    free(m->pflags);
    free(m);
}

static int range_ok(uint32_t addr, uint32_t size)
{
    if (size == 0 || (addr & 0xFFFu) || (size & 0xFFFu)) return 0;
    if ((uint64_t)addr + size > B32_RESERVE_SIZE) return 0;
    return 1;
}

static uint8_t prot_to_pf(int prot)
{
    uint8_t f = B32_PF_MAPPED;
    if (prot & B32_PROT_READ)  f |= B32_PF_R;
    if (prot & B32_PROT_WRITE) f |= B32_PF_W | B32_PF_R;
    if (prot & B32_PROT_EXEC)  f |= B32_PF_X | B32_PF_R;
    return f;
}

b32_status b32_mem_map(b32_mem *m, uint32_t addr, uint32_t size, int prot)
{
    uint32_t p0, n, i;
    uint64_t hs, he;
    if (!m || !range_ok(addr, size) || addr == 0) return B32_ERR_INVAL;
    p0 = addr >> 12;
    n = size >> 12;
    for (i = 0; i < n; i++)
        if (m->pflags[p0 + i] & B32_PF_MAPPED) return B32_ERR_EXISTS;
    /* Commit whole host pages; with larger host pages a neighbour may
     * already be committed, which is harmless. */
    hs = addr & ~((uint64_t)m->host_page - 1);
    he = ((uint64_t)addr + size + m->host_page - 1) & ~((uint64_t)m->host_page - 1);
    if (!host_commit(m->base + hs, (size_t)(he - hs))) return B32_ERR_NOMEM;
#if defined(_WIN32)
    if (m->gbase) {
        /* a section's pages cannot be decommitted (see b32_mem_unmap), so
         * these may have been used before: they were zeroed then, and only
         * their protection needs to come back */
        DWORD old;
        VirtualProtect(m->base + hs, (size_t)(he - hs), PAGE_READWRITE, &old);
    }
#endif
    /* Fresh pages must read as zero even when the host page was shared with
     * an earlier mapping. */
    if (m->host_page != B32_PAGE_SIZE) memset(m->base + addr, 0, size);
    for (i = 0; i < n; i++) m->pflags[p0 + i] = prot_to_pf(prot);
    gview_sync(m, p0, n);
    return B32_OK;
}

static int host_page_in_use(const b32_mem *m, uint64_t hp)
{
    uint64_t a;
    for (a = hp; a < hp + m->host_page; a += B32_PAGE_SIZE)
        if (m->pflags[a >> 12] & B32_PF_MAPPED) return 1;
    return 0;
}

b32_status b32_mem_unmap(b32_mem *m, uint32_t addr, uint32_t size)
{
    uint32_t p0, n, i;
    int had_code = 0;
    if (!m || !range_ok(addr, size)) return B32_ERR_INVAL;
    p0 = addr >> 12;
    n = size >> 12;
    for (i = 0; i < n; i++) {
        if (m->pflags[p0 + i] & B32_PF_CODE) had_code = 1;
        m->pflags[p0 + i] = 0;
    }
    if (m->gbase) {
        /* two views of one object: give the pages back to the object, and
         * take the access away in both views */
#if defined(_WIN32)
        memset(m->base + addr, 0, size);     /* a section's pages stay committed */
#else
        if (fallocate(m->fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, (off_t)addr, (off_t)size) != 0)
            memset(m->base + addr, 0, size);
#endif
        view_protect(m->base + addr, size, 0);
        view_protect(m->gbase + addr, size, 0);
    } else if (m->host_page == B32_PAGE_SIZE) {
        host_decommit(m->base + addr, size);
    } else {
        uint64_t hp = addr & ~((uint64_t)m->host_page - 1);
        uint64_t end = (uint64_t)addr + size;
        memset(m->base + addr, 0, size);
        for (; hp < end; hp += m->host_page)
            if (!host_page_in_use(m, hp)) host_decommit(m->base + hp, m->host_page);
    }
    if (had_code) m->code_gen++;
    return B32_OK;
}

b32_status b32_mem_protect(b32_mem *m, uint32_t addr, uint32_t size, int prot)
{
    uint32_t p0, n, i;
    int had_code = 0;
    if (!m || !range_ok(addr, size)) return B32_ERR_INVAL;
    p0 = addr >> 12;
    n = size >> 12;
    for (i = 0; i < n; i++)
        if (!(m->pflags[p0 + i] & B32_PF_MAPPED)) return B32_ERR_FAULT;
    for (i = 0; i < n; i++) {
        if (m->pflags[p0 + i] & B32_PF_CODE) had_code = 1;
        m->pflags[p0 + i] = prot_to_pf(prot);
    }
    gview_sync(m, p0, n);
    if (had_code) m->code_gen++;
    return B32_OK;
}

int b32_mem_query(const b32_mem *m, uint32_t addr)
{
    uint8_t f = m->pflags[addr >> 12];
    int prot = 0;
    if (!(f & B32_PF_MAPPED)) return -1;
    if (f & B32_PF_R) prot |= B32_PROT_READ;
    if (f & B32_PF_W) prot |= B32_PROT_WRITE;
    if (f & B32_PF_X) prot |= B32_PROT_EXEC;
    return prot;
}

uint32_t b32_mem_find_free(const b32_mem *m, uint32_t hint, uint32_t size)
{
    uint64_t p, start, need;
    if (!m || size == 0) return 0;
    need = ((uint64_t)size + 0xFFF) >> 12;
    start = hint >> 12;
    if (start == 0) start = 1;
    for (p = start; p + need <= B32_NUM_PAGES; ) {
        uint64_t k;
        for (k = 0; k < need; k++)
            if (m->pflags[p + k] & B32_PF_MAPPED) break;
        if (k == need) return (uint32_t)(p << 12);
        p += k + 1;
    }
    return 0;
}

static int range_mapped(const b32_mem *m, uint32_t addr, size_t size)
{
    uint64_t a, end = (uint64_t)addr + size;
    if (size == 0) return 1;
    if (end > B32_RESERVE_SIZE) return 0;
    for (a = addr & ~0xFFFull; a < end; a += B32_PAGE_SIZE)
        if (!(m->pflags[a >> 12] & B32_PF_MAPPED)) return 0;
    return 1;
}

b32_status b32_mem_read(const b32_mem *m, uint32_t addr, void *dst, size_t size)
{
    if (!m || !range_mapped(m, addr, size)) return B32_ERR_FAULT;
    memcpy(dst, m->base + addr, size);
    return B32_OK;
}

b32_status b32_mem_write(b32_mem *m, uint32_t addr, const void *src, size_t size)
{
    uint64_t a, end = (uint64_t)addr + size;
    if (!m || !range_mapped(m, addr, size)) return B32_ERR_FAULT;
    memcpy(m->base + addr, src, size);
    for (a = addr & ~0xFFFull; a < end; a += B32_PAGE_SIZE)
        if (m->pflags[a >> 12] & B32_PF_CODE) b32_mem_code_written(m, (uint32_t)(a >> 12));
    return B32_OK;
}

void *b32_mem_host_ptr(const b32_mem *m, uint32_t addr, size_t size)
{
    if (!m || !range_mapped(m, addr, size)) return NULL;
    return m->base + addr;
}

void b32_mem_code_written(b32_mem *m, uint32_t page)
{
    m->pflags[page] &= (uint8_t)~B32_PF_CODE;
    gview_sync(m, page, 1);
    m->code_gen++;
}

void b32_mem_code_built(b32_mem *m, uint32_t page)
{
    if (m->pflags[page] & B32_PF_CODE) return;
    m->pflags[page] |= B32_PF_CODE;
    gview_sync(m, page, 1);     /* the guest view: read-only from now on */
}

/* ---- slow paths for instruction accesses -------------------------------- */

uint32_t b32_rd_slow(b32_cpu *c, uint32_t a, unsigned size)
{
    uint32_t v = 0;
    unsigned i;
    /* Check every byte's page first so a fault leaves nothing half done. */
    for (i = 0; i < size; i++) {
        uint32_t x = a + i;
        if (!(c->pflags[x >> 12] & B32_PF_R)) b32_raise_page_fault(c, x, 0, 0);
    }
    for (i = 0; i < size; i++) v |= (uint32_t)c->mbase[(uint32_t)(a + i)] << (8 * i);
    return v;
}

void b32_probe_read(b32_cpu *c, uint32_t a, uint32_t size)
{
    uint64_t x, end = (uint64_t)a + size;
    if (size == 0) return;
    for (x = a; x < end; x = (x | 0xFFF) + 1) {
        uint32_t g = (uint32_t)x;
        if (!(c->pflags[g >> 12] & B32_PF_R)) b32_raise_page_fault(c, g, 0, 0);
    }
    {
        uint32_t last = (uint32_t)(end - 1);
        if (!(c->pflags[last >> 12] & B32_PF_R)) b32_raise_page_fault(c, last, 0, 0);
    }
}

void b32_probe_write(b32_cpu *c, uint32_t a, uint32_t size)
{
    uint64_t x, end = (uint64_t)a + size;
    if (size == 0) return;
    for (x = a; x < end; x = (x | 0xFFF) + 1) {
        uint32_t g = (uint32_t)x;
        if (!(c->pflags[g >> 12] & B32_PF_W)) b32_raise_page_fault(c, g, 1, 0);
    }
    {
        uint32_t last = (uint32_t)(end - 1);
        if (!(c->pflags[last >> 12] & B32_PF_W)) b32_raise_page_fault(c, last, 1, 0);
    }
}

void b32_wr_slow(b32_cpu *c, uint32_t a, uint32_t v, unsigned size)
{
    unsigned i;
    for (i = 0; i < size; i++) {
        uint32_t x = a + i;
        if (!(c->pflags[x >> 12] & B32_PF_W)) b32_raise_page_fault(c, x, 1, 0);
    }
    for (i = 0; i < size; i++) {
        uint32_t x = a + i;
        c->mbase[x] = (uint8_t)(v >> (8 * i));
        if (c->pflags[x >> 12] & B32_PF_CODE) {
            b32_mem_code_written(c->mem, x >> 12);
            c->jit_limit = 0;   /* translated code stops after this instruction */
        }
    }
}

uint64_t b32_rd64_slow(b32_cpu *c, uint32_t a)
{
    uint32_t lo, hi;
    b32_probe_read(c, a, 8);
    lo = b32_rd_slow(c, a, 4);
    hi = b32_rd_slow(c, a + 4, 4);
    return (uint64_t)hi << 32 | lo;
}

void b32_wr64_slow(b32_cpu *c, uint32_t a, uint64_t v)
{
    b32_probe_write(c, a, 8);
    b32_wr_slow(c, a, (uint32_t)v, 4);
    b32_wr_slow(c, a + 4, (uint32_t)(v >> 32), 4);
}
