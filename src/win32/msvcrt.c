/*
 * msvcrt: start-up and data exports, memory and strings, character
 * classes, conversions, sorting, random numbers, time and process exit.
 * stdio is in msvcrt_stdio.c, math and floating-point control in
 * msvcrt_math.c.
 *
 * Behaviour follows the 32-bit msvcrt.dll documentation: 32-bit time_t,
 * the C locale, rand()'s documented generator, and so on.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "win32.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <time.h>

#define FN(name) static void name(b32_process *p, void *u, const b32_val *a, b32_val *r)
#define USE b32_win32 *w = (b32_win32 *)u; (void)p; (void)a; (void)r; (void)w

uint64_t w32_ticks_us(b32_win32 *w);
void w32_civil(int64_t days, int *y, int *m, int *d);
int64_t w32_days(int y, int m, int d);
long w32_tz_offset(int64_t t);

/* msvcrt errno values */
enum { E_PERM = 1, E_NOENT = 2, E_BADF = 9, E_NOMEM = 12, E_ACCES = 13, E_EXIST = 17, E_INVAL = 22,
       E_MFILE = 24, E_NOSPC = 28, E_SPIPE = 29, E_DOM = 33, E_RANGE = 34 };

/* ---- character classes (the C locale) --------------------------------------------- */

enum { C_UPPER = 0x1, C_LOWER = 0x2, C_DIGIT = 0x4, C_SPACE = 0x8, C_PUNCT = 0x10,
       C_CONTROL = 0x20, C_BLANK = 0x40, C_HEX = 0x80, C_ALPHA = 0x100 };

static uint16_t cclass(int c)
{
    uint16_t t = 0;
    if (c < 0 || c > 127) return 0;
    if (c >= 'A' && c <= 'Z') t |= C_UPPER | C_ALPHA;
    if (c >= 'a' && c <= 'z') t |= C_LOWER | C_ALPHA;
    if (c >= '0' && c <= '9') t |= C_DIGIT;
    if (c == ' ' || (c >= 9 && c <= 13)) t |= C_SPACE;
    if (c >= 33 && c <= 126 && !(t & (C_ALPHA | C_DIGIT))) t |= C_PUNCT;
    if (c < 32 || c == 127) t |= C_CONTROL;
    if (c == ' ') t |= C_BLANK;
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f')) t |= C_HEX;
    return t;
}

uint16_t w32_cclass(int c);
uint16_t w32_cclass(int c) { return cclass(c); }

#define CTYPE_FN(name, mask) FN(c_##name) { USE; r->i = (a[0].i >= -1 && a[0].i <= 255) ? (cclass(a[0].i) & (mask)) : 0; }
CTYPE_FN(isalpha, C_ALPHA)
CTYPE_FN(isupper, C_UPPER)
CTYPE_FN(islower, C_LOWER)
CTYPE_FN(isdigit, C_DIGIT)
CTYPE_FN(isxdigit, C_HEX)
CTYPE_FN(isspace, C_SPACE)
CTYPE_FN(ispunct, C_PUNCT)
CTYPE_FN(isalnum, C_ALPHA | C_DIGIT)
CTYPE_FN(isprint, C_ALPHA | C_DIGIT | C_PUNCT | C_BLANK)
CTYPE_FN(isgraph, C_ALPHA | C_DIGIT | C_PUNCT)
CTYPE_FN(iscntrl, C_CONTROL)
FN(c_isctype) { USE; r->i = (a[0].i >= -1 && a[0].i <= 255) ? (cclass(a[0].i) & a[1].i) : 0; }
FN(c_isascii) { USE; r->i = (unsigned)a[0].i < 0x80; }
FN(c_toupper) { USE; r->i = (a[0].i >= 'a' && a[0].i <= 'z') ? a[0].i - 32 : a[0].i; }
FN(c_tolower) { USE; r->i = (a[0].i >= 'A' && a[0].i <= 'Z') ? a[0].i + 32 : a[0].i; }
FN(c_toupper_raw) { USE; r->i = a[0].i - 32; }
FN(c_tolower_raw) { USE; r->i = a[0].i + 32; }
FN(c_iswctype) { USE; r->i = a[0].u < 0x80 ? (cclass((int)a[0].u) & (a[1].u & 0xFFFF)) : 0; }
FN(c_p_pctype) { USE; r->u = w->pctype; }
FN(c_p_mb_cur_max) { USE; r->u = w->mb_cur_max; }

/* ---- memory and strings ------------------------------------------------------------- */

FN(c_memcpy)
{
    uint8_t *s, *d;
    USE;
    r->u = a[0].p;
    s = w32_rd(w, a[1].p, a[2].u);
    if (!s) return;
    d = w32_wr(w, a[0].p, a[2].u);
    if (d) memmove(d, s, a[2].u);    /* overlapping copies behave as old msvcrt's did */
}
FN(c_memset) { uint8_t *d; USE; r->u = a[0].p; d = w32_wr(w, a[0].p, a[2].u); if (d) memset(d, a[1].i, a[2].u); }
FN(c_memcmp)
{
    uint8_t *x, *y;
    USE;
    x = w32_rd(w, a[0].p, a[2].u);
    y = x ? w32_rd(w, a[1].p, a[2].u) : NULL;
    if (y) { int c = memcmp(x, y, a[2].u); r->i = c < 0 ? -1 : c > 0; }
}
FN(c_memicmp)
{
    uint8_t *x, *y;
    uint32_t i;
    USE;
    x = w32_rd(w, a[0].p, a[2].u);
    y = x ? w32_rd(w, a[1].p, a[2].u) : NULL;
    if (!y) return;
    for (i = 0; i < a[2].u; i++) {
        int c1 = tolower(x[i]), c2 = tolower(y[i]);
        if (c1 != c2) { r->i = c1 - c2; return; }
    }
}
FN(c_memchr)
{
    uint8_t *x, *f;
    USE;
    x = w32_rd(w, a[0].p, a[2].u);
    if (!x) return;
    f = (uint8_t *)memchr(x, a[1].i & 0xFF, a[2].u);
    r->u = f ? a[0].p + (uint32_t)(f - x) : 0;
}
FN(c_strlen) { long n; USE; n = w32_strlen(w, a[0].p, 0); r->u = n < 0 ? 0 : (uint32_t)n; }
FN(c_wcslen) { long n; USE; n = w32_strlen(w, a[0].p, 1); r->u = n < 0 ? 0 : (uint32_t)n; }

static int put_str(b32_win32 *w, uint32_t dst, const char *s, size_t n)
{
    uint8_t *d = w32_wr(w, dst, (uint32_t)n);
    if (!d) return 0;
    memmove(d, s, n);
    return 1;
}

FN(c_strcpy)
{
    long n;
    USE;
    r->u = a[0].p;
    n = w32_strlen(w, a[1].p, 0);
    if (n >= 0) put_str(w, a[0].p, (const char *)p->mem->base + a[1].p, (size_t)n + 1);
}
FN(c_strncpy)
{
    long n;
    uint8_t *d;
    USE;
    r->u = a[0].p;
    n = w32_strlen(w, a[1].p, 0);
    if (n < 0) return;
    if ((uint32_t)n > a[2].u) n = (long)a[2].u;
    d = w32_wr(w, a[0].p, a[2].u);
    if (!d) return;
    memmove(d, p->mem->base + a[1].p, (size_t)n);
    memset(d + n, 0, a[2].u - (uint32_t)n);
}
FN(c_strcat)
{
    long n1, n2;
    USE;
    r->u = a[0].p;
    n1 = w32_strlen(w, a[0].p, 0);
    n2 = n1 < 0 ? -1 : w32_strlen(w, a[1].p, 0);
    if (n2 >= 0) put_str(w, a[0].p + (uint32_t)n1, (const char *)p->mem->base + a[1].p, (size_t)n2 + 1);
}
FN(c_strncat)
{
    long n1, n2;
    uint8_t *d;
    USE;
    r->u = a[0].p;
    n1 = w32_strlen(w, a[0].p, 0);
    n2 = n1 < 0 ? -1 : w32_strlen(w, a[1].p, 0);
    if (n2 < 0) return;
    if ((uint32_t)n2 > a[2].u) n2 = (long)a[2].u;
    d = w32_wr(w, a[0].p + (uint32_t)n1, (uint32_t)n2 + 1);
    if (!d) return;
    memmove(d, p->mem->base + a[1].p, (size_t)n2);
    d[n2] = 0;
}

static int cmp_n(b32_win32 *w, uint32_t x, uint32_t y, uint32_t n, int icase)
{
    uint32_t i = 0;
    const uint8_t *base = w->p->mem->base, *pf = w->p->mem->pflags;
    while (i < n) {
        /* the bytes up to the nearer page end of either string */
        uint32_t ax = x + i, ay = y + i, k = n - i, kx = 0x1000u - (ax & 0xFFFu), ky = 0x1000u - (ay & 0xFFFu);
        if (!((pf[ax >> 12] & pf[ay >> 12]) & B32_PF_R) && (!w32_rd(w, ax, 1) || !w32_rd(w, ay, 1))) return 0;
        if (k > kx) k = kx;
        if (k > ky) k = ky;
        for (; k; k--, i++) {
            int c1 = base[x + i], c2 = base[y + i];
            if (icase) { c1 = tolower(c1); c2 = tolower(c2); }
            if (c1 != c2) return c1 < c2 ? -1 : 1;
            if (!c1) return 0;
        }
    }
    return 0;
}
FN(c_strcmp) { USE; r->i = cmp_n(w, a[0].p, a[1].p, 0xFFFFFFFFu, 0); }
FN(c_strncmp) { USE; r->i = cmp_n(w, a[0].p, a[1].p, a[2].u, 0); }
FN(c_stricmp) { USE; r->i = cmp_n(w, a[0].p, a[1].p, 0xFFFFFFFFu, 1); }
FN(c_strnicmp) { USE; r->i = cmp_n(w, a[0].p, a[1].p, a[2].u, 1); }

FN(c_strchr)
{
    long n, i;
    const uint8_t *s;
    int ch;
    USE;
    n = w32_strlen(w, a[0].p, 0);
    if (n < 0) return;
    s = p->mem->base + a[0].p;
    ch = a[1].i & 0xFF;
    for (i = 0; i <= n; i++) if (s[i] == ch) { r->u = a[0].p + (uint32_t)i; return; }
}
FN(c_strrchr)
{
    long n, i;
    const uint8_t *s;
    int ch;
    USE;
    n = w32_strlen(w, a[0].p, 0);
    if (n < 0) return;
    s = p->mem->base + a[0].p;
    ch = a[1].i & 0xFF;
    for (i = n; i >= 0; i--) if (s[i] == ch) { r->u = a[0].p + (uint32_t)i; return; }
}
FN(c_strstr)
{
    const char *h, *n, *f;
    USE;
    h = w32_str(w, a[0].p);
    n = h ? w32_str(w, a[1].p) : NULL;
    if (!n) return;
    f = strstr(h, n);
    r->u = f ? a[0].p + (uint32_t)(f - h) : 0;
}
FN(c_strspn) { const char *s, *c; USE; s = w32_str(w, a[0].p); c = s ? w32_str(w, a[1].p) : NULL; if (c) r->u = (uint32_t)strspn(s, c); }
FN(c_strcspn) { const char *s, *c; USE; s = w32_str(w, a[0].p); c = s ? w32_str(w, a[1].p) : NULL; if (c) r->u = (uint32_t)strcspn(s, c); }
FN(c_strpbrk)
{
    const char *s, *c, *f;
    USE;
    s = w32_str(w, a[0].p);
    c = s ? w32_str(w, a[1].p) : NULL;
    if (!c) return;
    f = strpbrk(s, c);
    r->u = f ? a[0].p + (uint32_t)(f - s) : 0;
}
FN(c_strtok)
{
    uint32_t s;
    const char *str, *delim;
    size_t skip, len;
    USE;
    s = a[0].p ? a[0].p : p->cur->strtok_next;
    if (!s) return;
    str = w32_str(w, s);
    delim = str ? w32_str(w, a[1].p) : NULL;
    if (!delim) return;
    skip = strspn(str, delim);
    if (!str[skip]) { p->cur->strtok_next = 0; return; }
    len = strcspn(str + skip, delim);
    r->u = s + (uint32_t)skip;
    if (str[skip + len]) {
        uint8_t *q = w32_wr(w, s + (uint32_t)(skip + len), 1);
        if (q) *q = 0;
        p->cur->strtok_next = s + (uint32_t)(skip + len + 1);
    } else {
        p->cur->strtok_next = 0;
    }
}
FN(c_strdup)
{
    long n;
    USE;
    if (!a[0].p) return;
    n = w32_strlen(w, a[0].p, 0);
    if (n < 0) return;
    r->u = b32_heap_alloc(p, (uint32_t)n + 1, 0, 0);
    if (r->u) b32_mem_write(p->mem, r->u, p->mem->base + a[0].p, (size_t)n + 1);
}
static void map_case(b32_win32 *w, uint32_t at, int upper, b32_val *r)
{
    long n = w32_strlen(w, at, 0), i;
    uint8_t *q;
    r->u = at;
    if (n < 0) return;
    q = w32_wr(w, at, (uint32_t)n);
    if (!q) return;
    for (i = 0; i < n; i++) {
        if (upper && q[i] >= 'a' && q[i] <= 'z') q[i] = (uint8_t)(q[i] - 32);
        if (!upper && q[i] >= 'A' && q[i] <= 'Z') q[i] = (uint8_t)(q[i] + 32);
    }
}
FN(c_strlwr) { USE; map_case(w, a[0].p, 0, r); }
FN(c_strupr) { USE; map_case(w, a[0].p, 1, r); }
FN(c_strrev)
{
    long n, i;
    uint8_t *q;
    USE;
    r->u = a[0].p;
    n = w32_strlen(w, a[0].p, 0);
    q = n > 0 ? w32_wr(w, a[0].p, (uint32_t)n) : NULL;
    if (!q) return;
    for (i = 0; i < n / 2; i++) { uint8_t t = q[i]; q[i] = q[n - 1 - i]; q[n - 1 - i] = t; }
}
FN(c_strerror)
{
    static const char *const msgs[] = {
        "No error", "Operation not permitted", "No such file or directory", "No such process",
        "Interrupted function call", "Input/output error", "No such device or address",
        "Arg list too long", "Exec format error", "Bad file descriptor", "No child processes",
        "Resource temporarily unavailable", "Not enough space", "Permission denied", "Bad address",
        "Unknown error", "Resource device", "File exists", "Improper link", "No such device",
        "Not a directory", "Is a directory", "Invalid argument", "Too many open files in system",
        "Too many open files", "Inappropriate I/O control operation", "Unknown error", "File too large",
        "No space left on device", "Invalid seek", "Read-only file system", "Too many links",
        "Broken pipe", "Domain error", "Result too large"
    };
    const char *m;
    USE;
    m = (a[0].u < sizeof msgs / sizeof msgs[0]) ? msgs[a[0].u] : "Unknown error";
    snprintf((char *)p->mem->base + w->tmpbuf, 128, "%s", m);
    r->u = w->tmpbuf;
}
FN(c_wcscpy)
{
    long n;
    USE;
    r->u = a[0].p;
    n = w32_strlen(w, a[1].p, 1);
    if (n >= 0) put_str(w, a[0].p, (const char *)p->mem->base + a[1].p, 2 * ((size_t)n + 1));
}
FN(c_wcscmp)
{
    const uint8_t *x, *y;
    long n1, n2, i;
    USE;
    n1 = w32_strlen(w, a[0].p, 1);
    n2 = n1 < 0 ? -1 : w32_strlen(w, a[1].p, 1);
    if (n2 < 0) return;
    x = p->mem->base + a[0].p;
    y = p->mem->base + a[1].p;
    for (i = 0;; i++) {
        unsigned c1 = i < n1 ? (unsigned)(x[2 * i] | x[2 * i + 1] << 8) : 0;
        unsigned c2 = i < n2 ? (unsigned)(y[2 * i] | y[2 * i + 1] << 8) : 0;
        if (c1 != c2) { r->i = c1 < c2 ? -1 : 1; return; }
        if (!c1) return;
    }
}
/* wcstombs / mbstowcs in the C locale: Latin-1 */
FN(c_wcstombs)
{
    long n, i, k;
    const uint8_t *s;
    USE;
    n = w32_strlen(w, a[1].p, 1);
    if (n < 0) return;
    s = p->mem->base + a[1].p;
    for (i = 0; i < n; i++) if (s[2 * i + 1]) { w32_set_errno(w, 42); r->u = 0xFFFFFFFFu; return; }
    if (!a[0].p) { r->u = (uint32_t)n; return; }
    k = n < (long)a[2].u ? n : (long)a[2].u;
    {
        uint8_t *d = w32_wr(w, a[0].p, (uint32_t)(k < (long)a[2].u ? k + 1 : k));
        if (!d) return;
        for (i = 0; i < k; i++) d[i] = s[2 * i];
        if (k < (long)a[2].u) d[k] = 0;
    }
    r->u = (uint32_t)k;
}
FN(c_mbstowcs)
{
    long n, i, k;
    const uint8_t *s;
    USE;
    n = w32_strlen(w, a[1].p, 0);
    if (n < 0) return;
    s = p->mem->base + a[1].p;
    if (!a[0].p) { r->u = (uint32_t)n; return; }
    k = n < (long)a[2].u ? n : (long)a[2].u;
    {
        uint8_t *d = w32_wr(w, a[0].p, 2u * (uint32_t)(k < (long)a[2].u ? k + 1 : k));
        if (!d) return;
        for (i = 0; i < k; i++) { d[2 * i] = s[i]; d[2 * i + 1] = 0; }
        if (k < (long)a[2].u) { d[2 * k] = 0; d[2 * k + 1] = 0; }
    }
    r->u = (uint32_t)k;
}

/* ---- heap ------------------------------------------------------------------------------- */

FN(c_malloc) { USE; r->u = b32_heap_alloc(p, a[0].u ? a[0].u : 1, 0, 0); if (!r->u) w32_set_errno(w, E_NOMEM); }
FN(c_calloc)
{
    uint64_t n;
    USE;
    n = (uint64_t)a[0].u * a[1].u;
    if (n > 0xF0000000u) { w32_set_errno(w, E_NOMEM); return; }
    r->u = b32_heap_alloc(p, n ? (uint32_t)n : 1, 0, 1);
    if (!r->u) w32_set_errno(w, E_NOMEM);
}
FN(c_realloc)
{
    USE;
    if (a[0].p && !a[1].u) { b32_heap_free(p, a[0].p); return; }
    r->u = b32_heap_realloc(p, a[0].p, a[1].u, 0, 0);
    if (!r->u) w32_set_errno(w, E_NOMEM);
}
FN(c_free) { USE; b32_heap_free(p, a[0].p); }
FN(c_msize) { long long n; USE; n = b32_heap_size(p, a[0].p); r->u = n < 0 ? 0xFFFFFFFFu : (uint32_t)n; }
/* _aligned_malloc(size, alignment): a block from the heap with the
 * address it came from kept in the four bytes in front of the aligned one */
FN(c_aligned_malloc)
{
    uint32_t align = a[1].u, raw, at;
    USE;
    if (!align || (align & (align - 1))) { w32_set_errno(w, 22); return; }   /* EINVAL */
    if (align < 4) align = 4;
    if (a[0].u > 0xF0000000u - align) { w32_set_errno(w, E_NOMEM); return; }
    raw = b32_heap_alloc(p, a[0].u + align + 4, 0, 0);
    if (!raw) { w32_set_errno(w, E_NOMEM); return; }
    at = (raw + 4 + align - 1) & ~(align - 1);
    w32_wr32(w, at - 4, raw);
    r->u = at;
}
FN(c_aligned_free) { USE; if (a[0].p) b32_heap_free(p, w32_rd32(w, a[0].p - 4)); }
FN(c_expand) { long long n; USE; n = b32_heap_size(p, a[0].p); r->u = n >= 0 && (uint64_t)n >= a[1].u ? a[0].p : 0; }

/* ---- number conversions ----------------------------------------------------------------- */

static uint64_t parse_int(const char *s, const char **end, int base, int *neg, int *overflow, int *any)
{
    uint64_t v = 0;
    *neg = 0; *overflow = 0; *any = 0;
    while (*s == ' ' || (*s >= 9 && *s <= 13)) s++;
    if (*s == '-' || *s == '+') *neg = *s++ == '-';
    if ((base == 0 || base == 16) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X') && isxdigit((unsigned char)s[2])) { s += 2; base = 16; }
    else if (base == 0) base = s[0] == '0' ? 8 : 10;
    if (base < 2 || base > 36) { *end = NULL; return 0; }
    for (;; s++) {
        int d = isdigit((unsigned char)*s) ? *s - '0' : isalpha((unsigned char)*s) ? tolower((unsigned char)*s) - 'a' + 10 : 99;
        if (d >= base) break;
        if (v > (UINT64_MAX - (uint64_t)d) / (uint64_t)base) *overflow = 1;
        else v = v * (uint64_t)base + (uint64_t)d;
        *any = 1;
    }
    *end = s;
    return v;
}

/* strtol and friends; bits is 32 or 64, sgn says signed */
static void strto(b32_win32 *w, const b32_val *a, b32_val *r, int bits, int sgn)
{
    const char *s = w32_str(w, a[0].p), *end;
    int neg, of, any;
    uint64_t v, lim;
    if (!s) return;
    v = parse_int(s, &end, a[2].i, &neg, &of, &any);
    if (!end || !any) { if (a[1].p) w32_wr32(w, a[1].p, a[0].p); r->ul = 0; return; }
    if (a[1].p) w32_wr32(w, a[1].p, a[0].p + (uint32_t)(end - s));
    if (sgn) {
        lim = bits == 32 ? (neg ? 0x80000000ull : 0x7FFFFFFFull) : (neg ? 0x8000000000000000ull : 0x7FFFFFFFFFFFFFFFull);
        if (of || v > lim) { w32_set_errno(w, E_RANGE); v = lim; }
        r->ul = neg ? (uint64_t)(-(int64_t)(v - 1) - 1) : v;
        if (bits == 32) r->ul &= 0xFFFFFFFFu;
    } else {
        lim = bits == 32 ? 0xFFFFFFFFull : UINT64_MAX;
        if (of || v > lim) { w32_set_errno(w, E_RANGE); r->ul = lim; return; }
        r->ul = (neg ? (uint64_t)0 - v : v) & lim;
    }
}
FN(c_strtol) { USE; strto(w, a, r, 32, 1); }
FN(c_strtoul) { USE; strto(w, a, r, 32, 0); }
FN(c_strtoi64) { USE; strto(w, a, r, 64, 1); }
FN(c_strtoui64) { USE; strto(w, a, r, 64, 0); }

/* atoi: no overflow checks, wraps like msvcrt's */
static int64_t atoi_(b32_win32 *w, uint32_t at)
{
    const char *s = w32_str(w, at), *end;
    int neg, of, any;
    uint64_t v;
    if (!s) return 0;
    v = parse_int(s, &end, 10, &neg, &of, &any);
    return neg ? -(int64_t)v : (int64_t)v;
}
FN(c_atoi) { USE; r->i = (int32_t)(uint32_t)atoi_(w, a[0].p); }
FN(c_atoi64) { USE; r->l = atoi_(w, a[0].p); }

double w32_strtod(const char *s, const char **end);
double w32_strtod(const char *s, const char **end)
{
    /* the host's strtod, limited to what msvcrt accepts: no hex floats,
     * no "inf"/"nan" words */
    const char *t = s;
    char *e;
    double d;
    while (*t == ' ' || (*t >= 9 && *t <= 13)) t++;
    if (*t == '+' || *t == '-') t++;
    if (!isdigit((unsigned char)*t) && !(*t == '.' && isdigit((unsigned char)t[1]))) { *end = s; return 0; }
    if (t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) {
        *end = t + 1;
        return 0;
    }
    d = strtod(s, &e);
    *end = e;
    return d;
}
FN(c_strtod)
{
    const char *s, *end;
    USE;
    s = w32_str(w, a[0].p);
    if (!s) return;
    errno = 0;
    r->d = w32_strtod(s, &end);
    if (errno == ERANGE) w32_set_errno(w, E_RANGE);
    if (a[1].p) w32_wr32(w, a[1].p, a[0].p + (uint32_t)(end - s));
}
FN(c_atof) { const char *s, *end; USE; s = w32_str(w, a[0].p); if (s) r->d = w32_strtod(s, &end); }

static void itoa_(b32_win32 *w, uint64_t v, int neg, uint32_t dst, int radix, b32_val *r)
{
    char buf[72];
    int n = 0, i;
    r->u = dst;
    if (radix < 2 || radix > 36) return;
    do { int d = (int)(v % (unsigned)radix); buf[n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10); v /= (unsigned)radix; } while (v);
    if (neg) buf[n++] = '-';
    {
        uint8_t *q = w32_wr(w, dst, (uint32_t)n + 1);
        if (!q) return;
        for (i = 0; i < n; i++) q[i] = (uint8_t)buf[n - 1 - i];
        q[n] = 0;
    }
}
FN(c_itoa) { USE; itoa_(w, a[2].i == 10 && a[0].i < 0 ? (uint64_t)(-(int64_t)a[0].i) : a[0].u, a[2].i == 10 && a[0].i < 0, a[1].p, a[2].i, r); }
FN(c_ultoa) { USE; itoa_(w, a[0].u, 0, a[1].p, a[2].i, r); }
FN(c_i64toa) { USE; itoa_(w, a[2].i == 10 && a[0].l < 0 ? (uint64_t)0 - a[0].ul : a[0].ul, a[2].i == 10 && a[0].l < 0, a[1].p, a[2].i, r); }
FN(c_ui64toa) { USE; itoa_(w, a[0].ul, 0, a[1].p, a[2].i, r); }

FN(c_abs) { USE; r->i = a[0].i < 0 ? (int32_t)(0u - a[0].u) : a[0].i; }
/* div and ldiv return an 8-byte struct in edx:eax */
FN(c_div)
{
    int32_t q[2];
    USE;
    if (!a[1].i) { b32_cpu_request_exit(p->cpu, B32_EXIT_DE); return; }
    if (a[0].i == INT32_MIN && a[1].i == -1) { q[0] = INT32_MIN; q[1] = 0; }
    else { q[0] = a[0].i / a[1].i; q[1] = a[0].i % a[1].i; }
    memcpy(r->h, q, 8);
}

/* ---- rand: msvcrt's documented generator ---------------------------------------------------- */

FN(c_srand) { USE; w->holdrand = a[0].u; }
FN(c_rand) { USE; w->holdrand = w->holdrand * 214013u + 2531011u; r->i = (int32_t)((w->holdrand >> 16) & 0x7FFF); }

/* ---- sorting and searching (comparators are guest functions) -------------------------------- */

typedef struct { b32_win32 *w; uint32_t base, size, cmp; int failed; uint8_t *tmp; } sorter;

static int sort_cmp(sorter *s, uint32_t x, uint32_t y)
{
    b32_val args[2], res;
    if (s->failed) return 0;
    args[0].u = x; args[1].u = y;
    res.i = 0;
    if (b32_process_call_sig(s->w->p, s->cmp, B32_CDECL, "i(pp)", args, &res, NULL) != B32_EXIT_NONE) {
        s->failed = 1;
        return 0;
    }
    return res.i;
}

static void sort_swap(sorter *s, uint32_t i, uint32_t j)
{
    uint8_t *m = s->w->p->mem->base;
    if (i == j) return;
    memcpy(s->tmp, m + s->base + i * s->size, s->size);
    memcpy(m + s->base + i * s->size, m + s->base + j * s->size, s->size);
    memcpy(m + s->base + j * s->size, s->tmp, s->size);
}

#define EL(i) (s->base + (i) * s->size)

/* A plain quicksort with insertion sort for short runs. Like any qsort,
 * the order of equal elements is unspecified. */
static void sort_range(sorter *s, uint32_t lo, uint32_t hi)
{
    while (hi - lo > 8 && !s->failed) {
        uint32_t mid = lo + (hi - lo) / 2, i, j;
        /* median of three into lo */
        if (sort_cmp(s, EL(mid), EL(lo)) < 0) sort_swap(s, mid, lo);
        if (sort_cmp(s, EL(hi - 1), EL(lo)) < 0) sort_swap(s, hi - 1, lo);
        if (sort_cmp(s, EL(hi - 1), EL(mid)) < 0) sort_swap(s, hi - 1, mid);
        sort_swap(s, lo, mid);
        i = lo + 1;
        j = hi - 1;
        for (;;) {
            while (i <= j && sort_cmp(s, EL(i), EL(lo)) < 0) i++;
            while (j >= i && sort_cmp(s, EL(j), EL(lo)) > 0) j--;
            if (i >= j || s->failed) break;
            sort_swap(s, i, j);
            i++;
            j--;
        }
        sort_swap(s, lo, j);
        if (j - lo < hi - j) { sort_range(s, lo, j); lo = j + 1; }
        else { sort_range(s, j + 1, hi); hi = j; }
    }
    {
        uint32_t i, j;
        for (i = lo + 1; i < hi && !s->failed; i++)
            for (j = i; j > lo && sort_cmp(s, EL(j - 1), EL(j)) > 0; j--) sort_swap(s, j - 1, j);
    }
}

FN(c_qsort)
{
    sorter s;
    USE;
    if (a[1].u < 2 || !a[2].u) return;
    if ((uint64_t)a[1].u * a[2].u > 0xFFFFFFFFu || !w32_wr(w, a[0].p, a[1].u * a[2].u)) return;
    s.w = w; s.base = a[0].p; s.size = a[2].u; s.cmp = a[3].p; s.failed = 0;
    s.tmp = (uint8_t *)malloc(a[2].u);
    if (!s.tmp) return;
    sort_range(&s, 0, a[1].u);
    free(s.tmp);
}

FN(c_bsearch)
{
    sorter ss, *s = &ss;
    uint32_t lo = 0, hi;
    USE;
    s->w = w; s->base = a[1].p; s->size = a[3].u; s->cmp = a[4].p; s->failed = 0; s->tmp = NULL;
    hi = a[2].u;
    while (lo < hi && !s->failed) {
        uint32_t mid = lo + (hi - lo) / 2;
        int c = sort_cmp(s, a[0].p, EL(mid));
        if (!c) { r->u = EL(mid); return; }
        if (c < 0) hi = mid; else lo = mid + 1;
    }
}
#undef EL

/* ---- time (32-bit time_t, as msvcrt.dll) ------------------------------------------------------- */

FN(c_time)
{
    uint32_t t;
    USE;
    t = (uint32_t)(w32_now_us(w) / 1000000u);
    if (a[0].p) w32_wr32(w, a[0].p, t);
    r->u = t;
}
FN(c_time64)
{
    uint64_t t;
    USE;
    t = w32_now_us(w) / 1000000u;
    if (a[0].p) { uint8_t *q = w32_wr(w, a[0].p, 8); if (q) memcpy(q, &t, 8); }
    r->ul = t;
}
FN(c_clock) { USE; r->i = (int32_t)((w32_ticks_us(w) - w->perf_base_us) / 1000u); }
FN(c_difftime) { USE; r->d = (double)a[0].i - (double)a[1].i; }

/* struct tm: nine ints */
static int fill_tm(b32_win32 *w, uint32_t at, int64_t t, int dst)
{
    int64_t days = t >= 0 ? t / 86400 : -((-t + 86399) / 86400), rem = t - days * 86400;
    int y, m, d;
    int32_t tm[9];
    uint8_t *q;
    w32_civil(days, &y, &m, &d);
    tm[0] = (int32_t)(rem % 60); tm[1] = (int32_t)(rem / 60 % 60); tm[2] = (int32_t)(rem / 3600);
    tm[3] = d; tm[4] = m - 1; tm[5] = y - 1900;
    tm[6] = (int32_t)(((days + 4) % 7 + 7) % 7);
    tm[7] = (int32_t)(days - w32_days(y, 1, 1));
    tm[8] = dst;
    q = w32_wr(w, at, 36);
    if (!q) return 0;
    memcpy(q, tm, 36);
    return 1;
}
FN(c_gmtime)
{
    int64_t t;
    USE;
    t = (int32_t)w32_rd32(w, a[0].p);
    if (t < 0) return;
    if (fill_tm(w, w->tm_buf, t, 0)) r->u = w->tm_buf;
}
FN(c_localtime)
{
    int64_t t;
    USE;
    t = (int32_t)w32_rd32(w, a[0].p);
    if (t < 0) return;
    if (fill_tm(w, w->tm_buf, t + w32_tz_offset(t), 0)) r->u = w->tm_buf;
}
FN(c_mktime)
{
    int32_t tm[9];
    uint8_t *q;
    int64_t mon, y, t;
    USE;
    q = w32_rd(w, a[0].p, 36);
    if (!q) return;
    memcpy(tm, q, 36);
    mon = tm[4];
    y = (int64_t)tm[5] + 1900 + (mon >= 0 ? mon / 12 : (mon - 11) / 12);
    mon = ((mon % 12) + 12) % 12;
    t = w32_days((int)y, (int)mon + 1, 1) * 86400 + ((int64_t)tm[3] - 1) * 86400 + (int64_t)tm[2] * 3600 + (int64_t)tm[1] * 60 + tm[0];
    t -= w32_tz_offset(t);
    if (t < 0 || t > 0x7FFFFFFF) { r->i = -1; return; }
    fill_tm(w, a[0].p, t + w32_tz_offset(t), 0);    /* normalise, as mktime does */
    r->i = (int32_t)t;
}

static const char *const wday_name[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
static const char *const mon_name[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
static const char *const wday_full[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
static const char *const mon_full[] = { "January", "February", "March", "April", "May", "June", "July", "August",
                                        "September", "October", "November", "December" };

static int read_tm(b32_win32 *w, uint32_t at, int32_t tm[9])
{
    uint8_t *q = w32_rd(w, at, 36);
    if (!q) return 0;
    memcpy(tm, q, 36);
    return 1;
}

FN(c_asctime)
{
    int32_t tm[9];
    USE;
    if (!read_tm(w, a[0].p, tm)) return;
    {
        char buf[96];
        snprintf(buf, sizeof buf, "%s %s %02d %02d:%02d:%02d %d\n",
                 wday_name[((tm[6] % 7) + 7) % 7], mon_name[((tm[4] % 12) + 12) % 12],
                 (int)tm[3], (int)tm[2], (int)tm[1], (int)tm[0], (int)tm[5] + 1900);
        buf[25] = 0;
        b32_mem_write(p->mem, w->asctime_buf, buf, 26);
    }
    r->u = w->asctime_buf;
}
FN(c_ctime)
{
    b32_val a1[1];
    USE;
    c_localtime(p, u, a, r);
    if (!r->u) return;
    a1[0].u = r->u;
    c_asctime(p, u, a1, r);
}

FN(c_strftime)
{
    int32_t tm[9];
    const char *f;
    char out[1024];
    size_t n = 0;
    USE;
    f = w32_str(w, a[2].p);
    if (!f || !read_tm(w, a[3].p, tm)) return;
    for (; *f && n < sizeof out - 64; f++) {
        if (*f != '%') { out[n++] = *f; continue; }
        f++;
        if (*f == '#') f++;
        switch (*f) {
        case 'a': n += (size_t)snprintf(out + n, 64, "%s", wday_name[((tm[6] % 7) + 7) % 7]); break;
        case 'A': n += (size_t)snprintf(out + n, 64, "%s", wday_full[((tm[6] % 7) + 7) % 7]); break;
        case 'b': n += (size_t)snprintf(out + n, 64, "%s", mon_name[((tm[4] % 12) + 12) % 12]); break;
        case 'B': n += (size_t)snprintf(out + n, 64, "%s", mon_full[((tm[4] % 12) + 12) % 12]); break;
        case 'c': n += (size_t)snprintf(out + n, 64, "%02d/%02d/%02d %02d:%02d:%02d", tm[4] + 1, tm[3], (tm[5] + 1900) % 100, tm[2], tm[1], tm[0]); break;
        case 'd': n += (size_t)snprintf(out + n, 64, "%02d", tm[3]); break;
        case 'H': n += (size_t)snprintf(out + n, 64, "%02d", tm[2]); break;
        case 'I': n += (size_t)snprintf(out + n, 64, "%02d", tm[2] % 12 ? tm[2] % 12 : 12); break;
        case 'j': n += (size_t)snprintf(out + n, 64, "%03d", tm[7] + 1); break;
        case 'm': n += (size_t)snprintf(out + n, 64, "%02d", tm[4] + 1); break;
        case 'M': n += (size_t)snprintf(out + n, 64, "%02d", tm[1]); break;
        case 'p': n += (size_t)snprintf(out + n, 64, "%s", tm[2] < 12 ? "AM" : "PM"); break;
        case 'S': n += (size_t)snprintf(out + n, 64, "%02d", tm[0]); break;
        case 'U': n += (size_t)snprintf(out + n, 64, "%02d", (tm[7] + 7 - tm[6]) / 7); break;
        case 'w': n += (size_t)snprintf(out + n, 64, "%d", tm[6]); break;
        case 'W': n += (size_t)snprintf(out + n, 64, "%02d", (tm[7] + 7 - (tm[6] + 6) % 7) / 7); break;
        case 'x': n += (size_t)snprintf(out + n, 64, "%02d/%02d/%02d", tm[4] + 1, tm[3], (tm[5] + 1900) % 100); break;
        case 'X': n += (size_t)snprintf(out + n, 64, "%02d:%02d:%02d", tm[2], tm[1], tm[0]); break;
        case 'y': n += (size_t)snprintf(out + n, 64, "%02d", (tm[5] + 1900) % 100); break;
        case 'Y': n += (size_t)snprintf(out + n, 64, "%d", tm[5] + 1900); break;
        case 'z': case 'Z': break;
        case '%': out[n++] = '%'; break;
        default: if (!*f) f--; break;
        }
    }
    out[n] = 0;
    if (n + 1 > a[1].u) { r->u = 0; return; }
    if (put_str(w, a[0].p, out, n + 1)) r->u = (uint32_t)n;
}

/* _ftime(struct _timeb *) */
FN(c_ftime)
{
    uint64_t us;
    uint8_t *q;
    uint32_t t;
    uint16_t ms, dst = 0;
    int16_t tz;
    USE;
    us = w32_now_us(w);
    t = (uint32_t)(us / 1000000u);
    ms = (uint16_t)(us / 1000u % 1000u);
    tz = (int16_t)(-w32_tz_offset((int64_t)t) / 60);
    q = w32_wr(w, a[0].p, 12);
    if (!q) return;
    memcpy(q, &t, 4); memcpy(q + 4, &ms, 2); memcpy(q + 6, &tz, 2); memcpy(q + 8, &dst, 2);
    q[10] = q[11] = 0;
}
FN(c_strdate)
{
    int64_t t;
    int y, m, d;
    char buf[16];
    USE;
    t = (int64_t)(w32_now_us(w) / 1000000u);
    t += w32_tz_offset(t);
    w32_civil(t / 86400, &y, &m, &d);
    snprintf(buf, sizeof buf, "%02d/%02d/%02d", m, d, y % 100);
    put_str(w, a[0].p, buf, 9);
    r->u = a[0].p;
}
FN(c_strtime)
{
    int64_t t;
    char buf[16];
    USE;
    t = (int64_t)(w32_now_us(w) / 1000000u);
    t += w32_tz_offset(t);
    t %= 86400;
    snprintf(buf, sizeof buf, "%02d:%02d:%02d", (int)(t / 3600), (int)(t / 60 % 60), (int)(t % 60));
    put_str(w, a[0].p, buf, 9);
    r->u = a[0].p;
}

/* ---- start-up, exit and the rest ----------------------------------------------------------------- */

/* __getmainargs(int *argc, char ***argv, char ***env, int glob, void *startinfo) */
FN(c_getmainargs)
{
    USE;
    w32_wr32(w, a[0].p, w32_rd32(w, w->argc_addr));
    w32_wr32(w, a[1].p, w->argv);
    w32_wr32(w, a[2].p, w32_rd32(w, w->environ_addr));
    r->i = 0;
}
FN(c_p_argc) { USE; r->u = w->argc_addr; }
FN(c_p_argv) { USE; r->u = w->argv_addr; }
FN(c_p_environ) { USE; r->u = w->environ_addr; }
FN(c_p_acmdln) { USE; r->u = w->acmdln; }
FN(c_p_fmode) { USE; r->u = w->fmode; }
FN(c_p_commode) { USE; r->u = w->commode; }
FN(c_errno) { USE; r->u = w32_errno_addr(w); }
FN(c_doserrno) { USE; r->u = w32_errno_addr(w) + 4; }
FN(c_set_errno) { USE; w32_set_errno(w, a[0].i); r->i = 0; }
FN(c_get_errno) { USE; w32_wr32(w, a[0].p, w32_rd32(w, w32_errno_addr(w))); r->i = 0; }
FN(c_nothing) { USE; }
FN(c_zero) { USE; r->u = 0; }

static void run_guest(b32_win32 *w, uint32_t fn, const char *what)
{
    b32_exit_info info;
    if (b32_process_call_sig(w->p, fn, B32_CDECL, "i()", NULL, NULL, &info) != B32_EXIT_NONE)
        b32_proc_log(w->p, B32_LOG_ERROR, "%s at %08x stopped", what, (unsigned)fn);
}

/* _initterm(begin, end): calls each non-null function pointer */
FN(c_initterm)
{
    uint32_t at;
    USE;
    for (at = a[0].p; at < a[1].p; at += 4) {
        uint32_t fn = w32_rd32(w, at);
        if (p->cpu->exit.reason != B32_EXIT_NONE) return;
        if (fn) run_guest(w, fn, "_initterm entry");
    }
}
/* _initterm_e: stops at the first that returns non-zero */
FN(c_initterm_e)
{
    uint32_t at;
    USE;
    for (at = a[0].p; at < a[1].p; at += 4) {
        uint32_t fn = w32_rd32(w, at);
        b32_val res;
        if (p->cpu->exit.reason != B32_EXIT_NONE) return;
        if (!fn) continue;
        res.i = 0;
        if (b32_process_call_sig(p, fn, B32_CDECL, "i()", NULL, &res, NULL) != B32_EXIT_NONE) return;
        if (res.i) { r->i = res.i; return; }
    }
}

/* atexit/_onexit: kept for the process's end (never called by bridge32,
 * since a DLL host does not exit through the CRT). */
FN(c_onexit)
{
    USE;
    if (w->nonexit < (int)(sizeof w->onexit_table / sizeof w->onexit_table[0])) w->onexit_table[w->nonexit++] = a[0].p;
    r->u = a[0].p;
}
FN(c_atexit) { USE; c_onexit(p, u, a, r); r->i = 0; }
/* __dllonexit(func, &begin, &end): the DLL keeps its own table */
FN(c_dllonexit)
{
    uint32_t begin, end, n, nb;
    USE;
    begin = w32_rd32(w, a[1].p);
    end = w32_rd32(w, a[2].p);
    n = begin && end >= begin ? (end - begin) / 4 : 0;
    nb = b32_heap_realloc(p, begin, (n + 1) * 4, 0, 0);
    if (!nb) return;
    w32_wr32(w, nb + n * 4, a[0].p);
    w32_wr32(w, a[1].p, nb);
    w32_wr32(w, a[2].p, nb + (n + 1) * 4);
    r->u = a[0].p;
}

static void fatal(b32_win32 *w, const char *what)
{
    b32_proc_error(w->p, "the guest called %s", what);
    b32_cpu_request_exit(w->p->cpu, B32_EXIT_HOST);
}
FN(c_exit) { char b[64]; USE; snprintf(b, sizeof b, "exit(%d)", a[0].i); fatal(w, b); }
FN(c_abort) { USE; fatal(w, "abort()"); }
FN(c_amsg_exit) { char b[64]; USE; snprintf(b, sizeof b, "_amsg_exit(%d) (a C runtime error)", a[0].i); fatal(w, b); }
FN(c_purecall) { USE; fatal(w, "_purecall (a pure virtual function)"); }
FN(c_handler) { USE; r->i = 1; }    /* ExceptionContinueSearch */
FN(c_signal) { USE; r->u = 0; }     /* SIG_DFL */
FN(c_raise) { char b[64]; USE; snprintf(b, sizeof b, "raise(%d)", a[0].i); fatal(w, b); }
FN(c_getenv) { USE; r->u = 0; }
FN(c_putenv) { USE; r->i = 0; }
FN(c_system) { USE; w32_set_errno(w, E_NOENT); r->i = -1; }
FN(c_getpid) { USE; r->u = 0x1000; }

FN(c_setlocale)
{
    const char *s;
    USE;
    if (a[1].p) {
        s = w32_str(w, a[1].p);
        if (!s) return;
        if (*s && strcmp(s, "C")) return;     /* only the C locale */
    }
    r->u = w->tmpbuf + 256;
}
FN(c_localeconv) { USE; r->u = w->tmpbuf + 384; }

/* ---- the table ------------------------------------------------------------------------------------ */

void w32_stdio_register(b32_win32 *w, const char *dll);
void w32_math_register(b32_win32 *w, const char *dll);

#define C B32_CDECL
static const w32_export crt[] = {
    { "isalpha", "i(i)", C, c_isalpha }, { "isupper", "i(i)", C, c_isupper }, { "islower", "i(i)", C, c_islower },
    { "isdigit", "i(i)", C, c_isdigit }, { "isxdigit", "i(i)", C, c_isxdigit }, { "isspace", "i(i)", C, c_isspace },
    { "ispunct", "i(i)", C, c_ispunct }, { "isalnum", "i(i)", C, c_isalnum }, { "isprint", "i(i)", C, c_isprint },
    { "isgraph", "i(i)", C, c_isgraph }, { "iscntrl", "i(i)", C, c_iscntrl }, { "_isctype", "i(ii)", C, c_isctype },
    { "__isascii", "i(i)", C, c_isascii }, { "isascii", "i(i)", C, c_isascii },
    { "toupper", "i(i)", C, c_toupper }, { "tolower", "i(i)", C, c_tolower },
    { "_toupper", "i(i)", C, c_toupper_raw }, { "_tolower", "i(i)", C, c_tolower_raw },
    { "towupper", "u(u)", C, c_toupper }, { "towlower", "u(u)", C, c_tolower },
    { "iswctype", "i(uu)", C, c_iswctype }, { "is_wctype", "i(uu)", C, c_iswctype },
    { "iswalpha", "i(u)", C, c_isalpha }, { "iswdigit", "i(u)", C, c_isdigit }, { "iswspace", "i(u)", C, c_isspace },
    { "__p__pctype", "p()", C, c_p_pctype }, { "__p___mb_cur_max", "p()", C, c_p_mb_cur_max },
    { "memcpy", "p(ppu)", C, c_memcpy }, { "memmove", "p(ppu)", C, c_memcpy }, { "memset", "p(piu)", C, c_memset },
    { "memcmp", "i(ppu)", C, c_memcmp }, { "memchr", "p(piu)", C, c_memchr },
    { "_memicmp", "i(ppu)", C, c_memicmp }, { "memicmp", "i(ppu)", C, c_memicmp },
    { "strlen", "u(p)", C, c_strlen }, { "wcslen", "u(p)", C, c_wcslen },
    { "strcpy", "p(pp)", C, c_strcpy }, { "strncpy", "p(ppu)", C, c_strncpy },
    { "strcat", "p(pp)", C, c_strcat }, { "strncat", "p(ppu)", C, c_strncat },
    { "strcmp", "i(pp)", C, c_strcmp }, { "strncmp", "i(ppu)", C, c_strncmp }, { "strcoll", "i(pp)", C, c_strcmp },
    { "_stricmp", "i(pp)", C, c_stricmp }, { "_strcmpi", "i(pp)", C, c_stricmp }, { "stricmp", "i(pp)", C, c_stricmp },
    { "strcmpi", "i(pp)", C, c_stricmp }, { "_stricoll", "i(pp)", C, c_stricmp },
    { "_strnicmp", "i(ppu)", C, c_strnicmp }, { "strnicmp", "i(ppu)", C, c_strnicmp },
    { "strchr", "p(pi)", C, c_strchr }, { "strrchr", "p(pi)", C, c_strrchr }, { "strstr", "p(pp)", C, c_strstr },
    { "strspn", "u(pp)", C, c_strspn }, { "strcspn", "u(pp)", C, c_strcspn }, { "strpbrk", "p(pp)", C, c_strpbrk },
    { "strtok", "p(pp)", C, c_strtok }, { "_strdup", "p(p)", C, c_strdup }, { "strdup", "p(p)", C, c_strdup },
    { "_strlwr", "p(p)", C, c_strlwr }, { "strlwr", "p(p)", C, c_strlwr },
    { "_strupr", "p(p)", C, c_strupr }, { "strupr", "p(p)", C, c_strupr },
    { "_strrev", "p(p)", C, c_strrev }, { "strerror", "p(i)", C, c_strerror },
    { "wcscpy", "p(pp)", C, c_wcscpy }, { "wcscmp", "i(pp)", C, c_wcscmp },
    { "wcstombs", "u(ppu)", C, c_wcstombs }, { "mbstowcs", "u(ppu)", C, c_mbstowcs },
    { "malloc", "p(u)", C, c_malloc }, { "calloc", "p(uu)", C, c_calloc }, { "realloc", "p(pu)", C, c_realloc },
    { "free", "v(p)", C, c_free }, { "_msize", "u(p)", C, c_msize }, { "_expand", "p(pu)", C, c_expand },
    { "_aligned_malloc", "p(uu)", C, c_aligned_malloc }, { "_aligned_free", "v(p)", C, c_aligned_free },
    { "strtol", "i(ppi)", C, c_strtol }, { "strtoul", "u(ppi)", C, c_strtoul },
    { "_strtoi64", "l(ppi)", C, c_strtoi64 }, { "_strtoui64", "l(ppi)", C, c_strtoui64 },
    { "atoi", "i(p)", C, c_atoi }, { "atol", "i(p)", C, c_atoi }, { "_atoi64", "l(p)", C, c_atoi64 },
    { "strtod", "d(pp)", C, c_strtod }, { "atof", "d(p)", C, c_atof },
    { "_itoa", "p(ipi)", C, c_itoa }, { "itoa", "p(ipi)", C, c_itoa }, { "_ltoa", "p(ipi)", C, c_itoa },
    { "ltoa", "p(ipi)", C, c_itoa }, { "_ultoa", "p(upi)", C, c_ultoa },
    { "_i64toa", "p(lpi)", C, c_i64toa }, { "_ui64toa", "p(lpi)", C, c_ui64toa },
    { "abs", "i(i)", C, c_abs }, { "labs", "i(i)", C, c_abs },
    { "div", "{8}(ii)", C, c_div }, { "ldiv", "{8}(ii)", C, c_div },
    { "srand", "v(u)", C, c_srand }, { "rand", "i()", C, c_rand },
    { "qsort", "v(puup)", C, c_qsort }, { "bsearch", "p(ppuup)", C, c_bsearch },
    { "time", "u(p)", C, c_time }, { "_time32", "u(p)", C, c_time }, { "_time64", "l(p)", C, c_time64 },
    { "clock", "i()", C, c_clock }, { "difftime", "d(ii)", C, c_difftime },
    { "gmtime", "p(p)", C, c_gmtime }, { "localtime", "p(p)", C, c_localtime }, { "mktime", "i(p)", C, c_mktime },
    { "asctime", "p(p)", C, c_asctime }, { "ctime", "p(p)", C, c_ctime }, { "strftime", "u(pupp)", C, c_strftime },
    { "_ftime", "v(p)", C, c_ftime }, { "_strdate", "p(p)", C, c_strdate }, { "_strtime", "p(p)", C, c_strtime },
    { "__getmainargs", "i(pppip)", C, c_getmainargs },
    { "__p___argc", "p()", C, c_p_argc }, { "__p___argv", "p()", C, c_p_argv }, { "__p__environ", "p()", C, c_p_environ },
    { "__p__acmdln", "p()", C, c_p_acmdln }, { "__p__fmode", "p()", C, c_p_fmode }, { "__p__commode", "p()", C, c_p_commode },
    { "__set_app_type", "v(i)", C, c_nothing }, { "__setusermatherr", "v(p)", C, c_nothing },
    { "_errno", "p()", C, c_errno }, { "__doserrno", "p()", C, c_doserrno },
    { "_set_errno", "i(i)", C, c_set_errno }, { "_get_errno", "i(p)", C, c_get_errno },
    { "_initterm", "v(pp)", C, c_initterm }, { "_initterm_e", "i(pp)", C, c_initterm_e },
    { "_onexit", "p(p)", C, c_onexit }, { "atexit", "i(p)", C, c_atexit }, { "__dllonexit", "p(ppp)", C, c_dllonexit },
    { "_lock", "v(i)", C, c_nothing }, { "_unlock", "v(i)", C, c_nothing },
    { "_cexit", "v()", C, c_nothing }, { "_c_exit", "v()", C, c_nothing },
    { "exit", "v(i)", C, c_exit }, { "_exit", "v(i)", C, c_exit }, { "abort", "v()", C, c_abort },
    { "_amsg_exit", "v(i)", C, c_amsg_exit }, { "_purecall", "i()", C, c_purecall },
    { "_except_handler3", "i(pppp)", C, c_handler }, { "_except_handler4_common", "i(pppppp)", C, c_handler },
    { "__CxxFrameHandler", "i(pppp)", C, c_handler }, { "__CxxFrameHandler3", "i(pppp)", C, c_handler },
    { "_XcptFilter", "i(up)", C, c_zero }, { "__CppXcptFilter", "i(up)", C, c_zero },
    { "signal", "p(ip)", C, c_signal }, { "raise", "i(i)", C, c_raise },
    { "getenv", "p(p)", C, c_getenv }, { "_putenv", "i(p)", C, c_putenv }, { "system", "i(p)", C, c_system },
    { "_getpid", "i()", C, c_getpid },
    { "setlocale", "p(ip)", C, c_setlocale }, { "localeconv", "p()", C, c_localeconv },
};
#undef C

/* ---- set-up ------------------------------------------------------------------------------------------ */

static uint32_t galloc(b32_win32 *w, uint32_t n)
{
    uint32_t a = b32_heap_alloc(w->p, n, 0, 1);
    if (!a) b32_proc_log(w->p, B32_LOG_ERROR, "out of guest memory setting up the CRT");
    return a;
}

static uint32_t gstr(b32_win32 *w, const char *s)
{
    uint32_t a = galloc(w, (uint32_t)strlen(s) + 1);
    if (a) b32_mem_write(w->p->mem, a, s, strlen(s) + 1);
    return a;
}

static uint32_t gwstr(b32_win32 *w, const char *s)
{
    uint32_t n = (uint32_t)strlen(s) + 1, a = galloc(w, 2 * n), i;
    for (i = 0; a && i < n; i++) {
        uint16_t ch = (uint8_t)s[i];
        b32_mem_write(w->p->mem, a + 2 * i, &ch, 2);
    }
    return a;
}

static void wr32(b32_win32 *w, uint32_t at, uint32_t v) { b32_mem_write(w->p->mem, at, &v, 4); }

static const char *const crt_names[] = { "msvcrt", "msvcrtd", "msvcr70", "msvcr71", "crtdll" };

void w32_msvcrt_init(b32_win32 *w)
{
    const char *cmd = w->cfg.command_line ? w->cfg.command_line : "bridge32.exe";
    uint32_t i, data;
    int argc = 0;
    char word[512];
    const char *s;
    uint32_t argv_tmp[64];

    /* data the CRT exports or hands out: one zeroed block */
    data = galloc(w, 4096);
    w->data = data;
    w->ctype_tab = data;                    /* 257 shorts: EOF, then 0..255 */
    for (i = 0; i < 257; i++) {
        uint16_t t = cclass((int)i - 1);
        b32_mem_write(w->p->mem, data + 2 * i, &t, 2);
    }
    w->pctype = data + 0x220;               /* the _pctype variable */
    wr32(w, w->pctype, data + 2);
    w->mb_cur_max = data + 0x224;
    wr32(w, w->mb_cur_max, 1);
    w->errno_addr = data + 0x228;
    w->doserrno_addr = data + 0x22C;
    w->argc_addr = data + 0x230;
    w->argv_addr = data + 0x234;
    w->environ_addr = data + 0x238;
    w->acmdln = data + 0x23C;
    w->wcmdln = data + 0x240;
    w->pgmptr = data + 0x244;
    w->fmode = data + 0x248;
    w->commode = data + 0x24C;
    w->osver_addr = data + 0x250;  wr32(w, w->osver_addr, 2600);
    w->winver_addr = data + 0x254; wr32(w, w->winver_addr, 0x0501);
    w->winmajor_addr = data + 0x258; wr32(w, w->winmajor_addr, 5);
    w->winminor_addr = data + 0x25C; wr32(w, w->winminor_addr, 1);
    w->huge_addr = data + 0x260;
    {
        double inf = HUGE_VAL;
        b32_mem_write(w->p->mem, w->huge_addr, &inf, 8);
    }
    w->adjust_fdiv = data + 0x268;
    w->tm_buf = data + 0x280;               /* 36 bytes */
    w->asctime_buf = data + 0x2C0;          /* 26 bytes */
    w->tmpbuf = data + 0x300;               /* 256: strerror; +256: "C"; +384: lconv */
    b32_mem_write(w->p->mem, w->tmpbuf + 256, "C", 2);
    b32_mem_write(w->p->mem, w->tmpbuf + 260, ".", 2);
    for (i = 0; i < 10; i++) wr32(w, w->tmpbuf + 384 + 4 * i, i == 0 ? w->tmpbuf + 260 : w->tmpbuf + 262);
    for (i = 0; i < 8; i++) { uint8_t m = 127; b32_mem_write(w->p->mem, w->tmpbuf + 424 + i, &m, 1); }

    /* command line, argv and an empty environment */
    w->cmdline_a = gstr(w, cmd);
    w->cmdline_w = gwstr(w, cmd);
    wr32(w, w->acmdln, w->cmdline_a);
    wr32(w, w->wcmdln, w->cmdline_w);
    for (s = cmd; *s && argc < 63;) {
        size_t n = 0;
        int quoted = 0;
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) break;
        while (*s && (quoted || (*s != ' ' && *s != '\t'))) {
            if (*s == '"') { quoted = !quoted; s++; continue; }
            if (n < sizeof word - 1) word[n++] = *s;
            s++;
        }
        word[n] = 0;
        argv_tmp[argc++] = gstr(w, word);
    }
    w->argv = galloc(w, 4 * ((uint32_t)argc + 1));
    for (i = 0; i < (uint32_t)argc; i++) wr32(w, w->argv + 4 * i, argv_tmp[i]);
    wr32(w, w->argc_addr, (uint32_t)argc);
    wr32(w, w->argv_addr, w->argv);
    {
        uint32_t env_arr = galloc(w, 4);
        wr32(w, w->environ_addr, env_arr);
    }
    w->env_a = galloc(w, 2);
    w->env_w = galloc(w, 4);
    {
        char path[300];
        snprintf(path, sizeof path, "%s\\bridge32.exe", w->guest_dir);
        wr32(w, w->pgmptr, gstr(w, path));
    }
    w->perf_base_us = w32_ticks_us(w);

    for (i = 0; i < sizeof crt_names / sizeof crt_names[0]; i++) {
        const char *dll = crt_names[i];
        w32_register(w, dll, crt, sizeof crt / sizeof crt[0]);
        w32_register_data(w, dll, "_ctype", w->ctype_tab);
        w32_register_data(w, dll, "_pctype", w->pctype);
        w32_register_data(w, dll, "_pwctype", w->pctype);
        w32_register_data(w, dll, "__mb_cur_max", w->mb_cur_max);
        w32_register_data(w, dll, "__argc", w->argc_addr);
        w32_register_data(w, dll, "__argv", w->argv_addr);
        w32_register_data(w, dll, "_environ", w->environ_addr);
        w32_register_data(w, dll, "_acmdln", w->acmdln);
        w32_register_data(w, dll, "_wcmdln", w->wcmdln);
        w32_register_data(w, dll, "_pgmptr", w->pgmptr);
        w32_register_data(w, dll, "_fmode", w->fmode);
        w32_register_data(w, dll, "_commode", w->commode);
        w32_register_data(w, dll, "_osver", w->osver_addr);
        w32_register_data(w, dll, "_winver", w->winver_addr);
        w32_register_data(w, dll, "_winmajor", w->winmajor_addr);
        w32_register_data(w, dll, "_winminor", w->winminor_addr);
        w32_register_data(w, dll, "_HUGE", w->huge_addr);
        w32_register_data(w, dll, "_adjust_fdiv", w->adjust_fdiv);
        w32_stdio_register(w, dll);
        w32_math_register(w, dll);
    }
}
