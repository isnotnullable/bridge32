/*
 * printf-style formatting of a guest format string with guest arguments,
 * for varargs bridges (a host callback declared "v(p.)") and the CRT's
 * printf family. The rules are those of the 32-bit msvcrt.dll that old
 * Windows DLLs were built against:
 *
 *  - Size prefixes: h, hh, l (32-bit), ll and I64 (64-bit), I32, I, j, z,
 *    t (32-bit on x86), L (no effect: long double is double), w (wide).
 *  - %e and %g print at least three exponent digits ("1.5e+003").
 *  - Infinities and NaNs print as 1.#INF, 1.#QNAN, 1.#SNAN and -1.#IND,
 *    rounded to the precision like digits ("%.2f" of infinity is "1.#J").
 *  - %p prints eight upper-case hex digits; a null %s prints "(null)";
 *    %S and %ls take UTF-16 strings, %C and %lc a UTF-16 character.
 *  - %n stores the count so far.
 *
 * Every guest read is checked, so a bad pointer in the arguments prints
 * "(null)" or stops the output instead of touching host memory.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "process.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct {
    char  *out;
    size_t size, len;
} writer;

static void put(writer *w, const char *s, size_t n)
{
    if (w->len < w->size) {
        size_t room = w->size - w->len;
        memcpy(w->out + w->len, s, n < room ? n : room);
    }
    w->len += n;
}

static void put_rep(writer *w, char ch, long n)
{
    char buf[64];
    memset(buf, ch, sizeof buf);
    while (n > 0) {
        long k = n < (long)sizeof buf ? n : (long)sizeof buf;
        put(w, buf, (size_t)k);
        n -= k;
    }
}

/* ---- guest reads ----------------------------------------------------------- */

static int rd8(b32_process *p, uint32_t a, uint8_t *v) { return b32_mem_read(p->mem, a, v, 1) == B32_OK; }

static uint32_t va32(b32_process *p, uint32_t *va)
{
    uint32_t v = 0;
    b32_mem_read(p->mem, *va, &v, 4);
    *va += 4;
    return v;
}

static uint64_t va64(b32_process *p, uint32_t *va)
{
    uint64_t v = 0;
    b32_mem_read(p->mem, *va, &v, 8);
    *va += 8;
    return v;
}

/* ---- padding --------------------------------------------------------------- */

enum { F_MINUS = 1, F_PLUS = 2, F_SPACE = 4, F_HASH = 8, F_ZERO = 16 };

/* Writes body, padded to width. With F_ZERO (and no F_MINUS) the zeros go
 * after the sign and any 0x prefix, which is `prefix` bytes long. */
static void emit(writer *w, const char *body, size_t n, int flags, long width, size_t prefix, int zero_ok)
{
    long pad = width > (long)n ? width - (long)n : 0;
    if (flags & F_MINUS) { put(w, body, n); put_rep(w, ' ', pad); return; }
    if ((flags & F_ZERO) && zero_ok) {
        put(w, body, prefix);
        put_rep(w, '0', pad);
        put(w, body + prefix, n - prefix);
        return;
    }
    put_rep(w, ' ', pad);
    put(w, body, n);
}

/* ---- floating point -------------------------------------------------------- */

/* msvcrt's spelling of infinities and NaNs. */
static size_t special(char *buf, size_t cap, double d, char conv, long prec, int flags)
{
    uint64_t bits;
    const char *kind;
    char tmp[600];
    size_t n = 0, i;
    int neg, upper = conv == 'E' || conv == 'G';
    memcpy(&bits, &d, 8);
    neg = (int)(bits >> 63);
    if (isinf(d)) kind = "#INF";
    else if (bits == 0xFFF8000000000000ull) kind = "#IND";
    else if (bits & 0x0008000000000000ull) kind = "#QNAN";
    else kind = "#SNAN";
    if (prec < 0) prec = 6;
    if (prec > 500) prec = 500;
    if ((conv == 'g' || conv == 'G') && prec > 0) prec--;     /* significant digits after the "1" */

    if (neg) tmp[n++] = '-';
    else if (flags & F_PLUS) tmp[n++] = '+';
    else if (flags & F_SPACE) tmp[n++] = ' ';
    tmp[n++] = '1';
    {
        /* the digits after the point are kind then zeros, rounded at prec */
        char digits[512];
        size_t kl = strlen(kind);
        for (i = 0; i < (size_t)prec + 1 && i < sizeof digits; i++) digits[i] = i < kl ? kind[i] : '0';
        if (prec > 0 || (flags & F_HASH)) tmp[n++] = '.';
        for (i = 0; i < (size_t)prec; i++) tmp[n++] = digits[i];
        /* with no digits the next one is '#', which never rounds the 1 up */
        if (prec > 0 && digits[prec] >= '5') tmp[n - 1]++;
    }
    if (conv == 'g' || conv == 'G') {
        /* %g drops trailing zeros (and the point) unless # is given */
        if (!(flags & F_HASH) && memchr(tmp, '.', n)) {
            while (n && tmp[n - 1] == '0') n--;
            if (n && tmp[n - 1] == '.') n--;
        }
    } else if (conv == 'e' || conv == 'E') {
        memcpy(tmp + n, upper ? "E+000" : "e+000", 5);
        n += 5;
    }
    if (n > cap) n = cap;
    memcpy(buf, tmp, n);
    return n;
}

/* Widens a host-formatted exponent to at least three digits. */
static size_t widen_exponent(char *s, size_t n, size_t cap)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if ((s[i] == 'e' || s[i] == 'E') && i + 1 < n && (s[i + 1] == '+' || s[i + 1] == '-')) {
            size_t d = i + 2, nd = 0;
            while (d + nd < n && s[d + nd] >= '0' && s[d + nd] <= '9') nd++;
            if (nd < 3 && n + (3 - nd) <= cap) {
                size_t add = 3 - nd;
                memmove(s + d + add, s + d, n - d);
                memset(s + d, '0', add);
                n += add;
            }
            break;
        }
    }
    return n;
}

static void fmt_float(writer *w, double d, char conv, int flags, long width, long prec)
{
    char spec[32], buf[1100];
    size_t n = 0, prefix;
    int k;
    if (!isfinite(d)) {
        n = special(buf, sizeof buf, d, conv, prec, flags);
        emit(w, buf, n, flags, width, 0, 0);
        return;
    }
    if (prec > 500) prec = 500;
    spec[n++] = '%';
    if (flags & F_PLUS) spec[n++] = '+';
    if (flags & F_SPACE) spec[n++] = ' ';
    if (flags & F_HASH) spec[n++] = '#';
    spec[n++] = '.';
    spec[n++] = '*';
    spec[n++] = conv;
    spec[n] = 0;
    if (conv == 'f' && fabs(d) >= 1e300) prec = prec < 0 ? 6 : prec;   /* bounded by buf */
    k = snprintf(buf, sizeof buf - 8, spec, (int)(prec < 0 ? 6 : prec), d);
    if (k < 0) return;
    n = (size_t)k < sizeof buf - 8 ? (size_t)k : sizeof buf - 9;
    if (conv != 'f' && conv != 'F') n = widen_exponent(buf, n, sizeof buf);
    prefix = (buf[0] == '-' || buf[0] == '+' || buf[0] == ' ') ? 1 : 0;
    emit(w, buf, n, flags, width, prefix, 1);
}

/* ---- strings ----------------------------------------------------------------- */

static void fmt_str(writer *w, b32_process *p, uint32_t s, int wide, int flags, long width, long prec)
{
    char buf[256];
    size_t n = 0, total = 0;
    long pad;
    uint32_t a;
    if (!s || b32_mem_query(p->mem, s) < 0) {
        static const char nul[] = "(null)";
        size_t len = 6;
        if (prec >= 0 && (size_t)prec < len) len = (size_t)prec;
        emit(w, nul, len, flags & ~F_ZERO, width, 0, 0);
        return;
    }
    /* measure first, for the padding */
    for (a = s;; a += wide ? 2 : 1) {
        uint8_t b0 = 0, b1 = 0;
        if (prec >= 0 && total >= (size_t)prec) break;
        if (!rd8(p, a, &b0)) break;
        if (wide && !rd8(p, a + 1, &b1)) break;
        if (!b0 && !b1) break;
        total++;
    }
    pad = width > (long)total ? width - (long)total : 0;
    if (!(flags & F_MINUS)) put_rep(w, ' ', pad);
    for (a = s; total; total--, a += wide ? 2 : 1) {
        uint8_t b0 = 0, b1 = 0;
        rd8(p, a, &b0);
        if (wide) rd8(p, a + 1, &b1);
        buf[n++] = (char)(b1 ? '?' : b0);
        if (n == sizeof buf) { put(w, buf, n); n = 0; }
    }
    put(w, buf, n);
    if (flags & F_MINUS) put_rep(w, ' ', pad);
}

/* ---- the formatter ------------------------------------------------------------ */

enum { SZ_DEF, SZ_H, SZ_HH, SZ_L, SZ_LL, SZ_W };

static char next_byte(b32_process *p, const char *fmt, size_t fmt_len, uint32_t fmt_guest, size_t *i)
{
    uint8_t b = 0;
    size_t k = (*i)++;
    if (fmt) return k < fmt_len ? fmt[k] : 0;
    return rd8(p, fmt_guest + (uint32_t)k, &b) ? (char)b : 0;
}

size_t b32_vformat(b32_process *p, char *out, size_t size, const char *fmt, size_t fmt_len,
                   uint32_t fmt_guest, uint32_t *va)
{
    writer w;
    size_t i = 0;
    w.out = out;
    w.size = size;
    w.len = 0;
    for (;;) {
        char ch;
        int flags = 0, sz = SZ_DEF;
        long width = -1, prec = -1;
        /* the next byte, from host text or guest memory */
#define NEXT(dst) ((dst) = next_byte(p, fmt, fmt_len, fmt_guest, &i))
        NEXT(ch);
        if (!ch) break;
        if (ch != '%') { put(&w, &ch, 1); continue; }
        NEXT(ch);
        for (;; NEXT(ch)) {
            if (ch == '-') flags |= F_MINUS;
            else if (ch == '+') flags |= F_PLUS;
            else if (ch == ' ') flags |= F_SPACE;
            else if (ch == '#') flags |= F_HASH;
            else if (ch == '0') flags |= F_ZERO;
            else break;
        }
        if (ch == '*') {
            int32_t v = (int32_t)va32(p, va);
            if (v < 0) { flags |= F_MINUS; v = v == INT32_MIN ? INT32_MAX : -v; }
            width = v;
            NEXT(ch);
        } else {
            while (ch >= '0' && ch <= '9') {
                width = (width < 0 ? 0 : width) * 10 + (ch - '0');
                if (width > 100000) width = 100000;
                NEXT(ch);
            }
        }
        if (ch == '.') {
            prec = 0;
            NEXT(ch);
            if (ch == '*') {
                int32_t v = (int32_t)va32(p, va);
                prec = v < 0 ? -1 : v;
                NEXT(ch);
            } else {
                while (ch >= '0' && ch <= '9') {
                    prec = prec * 10 + (ch - '0');
                    if (prec > 100000) prec = 100000;
                    NEXT(ch);
                }
            }
        }
        for (;;) {
            if (ch == 'h') { sz = sz == SZ_H ? SZ_HH : SZ_H; NEXT(ch); }
            else if (ch == 'l') { sz = sz == SZ_L ? SZ_LL : SZ_L; NEXT(ch); }
            else if (ch == 'L' || ch == 'j' || ch == 'z' || ch == 't') { NEXT(ch); }
            else if (ch == 'w') { sz = SZ_W; NEXT(ch); }
            else if (ch == 'I') {
                char c2, c3;
                NEXT(c2);
                if (c2 == '6') { NEXT(c3); if (c3 == '4') sz = SZ_LL; NEXT(ch); }
                else if (c2 == '3') { NEXT(c3); NEXT(ch); }
                else ch = c2;
            } else break;
        }
        if (!ch) break;
        switch (ch) {
        case 'd': case 'i': case 'u': case 'o': case 'x': case 'X': {
            char spec[32], buf[600];
            size_t n = 0, prefix = 0;
            uint64_t v;
            int k, sgn = ch == 'd' || ch == 'i';
            if (sz == SZ_LL) v = va64(p, va);
            else {
                uint32_t v32 = va32(p, va);
                if (sz == SZ_H) v32 = sgn ? (uint32_t)(int32_t)(int16_t)v32 : (uint16_t)v32;
                if (sz == SZ_HH) v32 = sgn ? (uint32_t)(int32_t)(int8_t)v32 : (uint8_t)v32;
                v = sgn ? (uint64_t)(int64_t)(int32_t)v32 : v32;
            }
            spec[n++] = '%';
            if (flags & F_PLUS) spec[n++] = '+';
            if (flags & F_SPACE) spec[n++] = ' ';
            if (flags & F_HASH) spec[n++] = '#';
            if (prec >= 0) { spec[n++] = '.'; spec[n++] = '*'; }
            spec[n++] = 'l'; spec[n++] = 'l'; spec[n++] = ch; spec[n] = 0;
            if (prec > 500) prec = 500;
            if (prec >= 0) k = sgn ? snprintf(buf, sizeof buf, spec, (int)prec, (long long)v)
                                   : snprintf(buf, sizeof buf, spec, (int)prec, (unsigned long long)v);
            else k = sgn ? snprintf(buf, sizeof buf, spec, (long long)v)
                         : snprintf(buf, sizeof buf, spec, (unsigned long long)v);
            if (k < 0) break;
            if (buf[0] == '-' || buf[0] == '+' || buf[0] == ' ') prefix = 1;
            if ((flags & F_HASH) && (ch == 'x' || ch == 'X') && v) prefix = 2;
            emit(&w, buf, (size_t)k, flags, width, prefix, prec < 0);
            break;
        }
        case 'p': {
            char buf[16];
            int k = snprintf(buf, sizeof buf, "%08X", (unsigned)va32(p, va));
            emit(&w, buf, (size_t)k, flags & ~F_ZERO, width, 0, 0);
            break;
        }
        case 'c': case 'C': {
            uint32_t v = va32(p, va);
            char c1 = (char)((ch == 'C' || sz == SZ_L || sz == SZ_W) && (v & 0xFF00u) ? '?' : (char)v);
            emit(&w, &c1, 1, flags, width, 0, 0);
            break;
        }
        case 's': case 'S': {
            uint32_t s = va32(p, va);
            int wide = (ch == 'S') ? sz != SZ_H : (sz == SZ_L || sz == SZ_W);
            fmt_str(&w, p, s, wide, flags, width, prec);
            break;
        }
        case 'e': case 'E': case 'f': case 'F': case 'g': case 'G': case 'a': case 'A': {
            uint64_t bits = va64(p, va);
            double d;
            memcpy(&d, &bits, 8);
            fmt_float(&w, d, ch, flags, width, prec);
            break;
        }
        case 'n': {
            uint32_t a = va32(p, va);
            uint32_t cnt = (uint32_t)w.len;
            if (sz == SZ_H) { uint16_t c16 = (uint16_t)cnt; b32_mem_write(p->mem, a, &c16, 2); }
            else b32_mem_write(p->mem, a, &cnt, 4);
            break;
        }
        default:
            put(&w, &ch, 1);   /* "%%" and unknown conversions print the character */
            break;
        }
#undef NEXT
    }
    if (size) out[w.len < size ? w.len : size - 1] = 0;
    return w.len;
}

int b32_process_format(b32_process *p, char *out, size_t size, uint32_t fmt, uint32_t va)
{
    size_t n;
    if (!p || !fmt || b32_mem_query(p->mem, fmt) < 0) {
        if (size) out[0] = 0;
        return -1;
    }
    n = b32_vformat(p, out, size, NULL, 0, fmt, &va);
    return n > 0x7FFFFFFF ? 0x7FFFFFFF : (int)n;
}
