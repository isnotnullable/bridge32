/*
 * Real-world DLL check: an unmodified 32-bit zlib DLL, built from zlib's
 * own sources by MinGW or MSVC, run through bridge32 with its built-in
 * kernel32 and C runtime. The same scenario runs against a native build
 * of the same zlib sources when one is linked in (BRIDGE32_ZLIB_SOURCE),
 * and the two transcripts must match line for line. Without a native
 * build the emulated run still checks its own round trips.
 *
 * Usage: b32_zlibtest ZLIB-DLL [-v]
 * Exits 77 (skipped) when no DLL is given.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "bridge32/bridge32.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef B32_HAVE_NATIVE_ZLIB
#include <zlib.h>
#endif

static int verbose;

/* ---- transcripts ------------------------------------------------------------- */

typedef struct { char *text; size_t len, cap; } transcript;

static void say(transcript *t, const char *fmt, ...)
{
    char line[512];
    va_list ap;
    size_t n;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    n = strlen(line);
    if (t->len + n + 2 > t->cap) {
        t->cap = (t->len + n + 2) * 2;
        t->text = (char *)realloc(t->text, t->cap);
        if (!t->text) { fprintf(stderr, "out of memory\n"); exit(1); }
    }
    memcpy(t->text + t->len, line, n);
    t->len += n;
    t->text[t->len++] = '\n';
    t->text[t->len] = 0;
    if (verbose) printf("%s\n", line);
}

/* a CRC of our own, so results do not depend on the zlib under test */
static uint32_t crc(const uint8_t *p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    size_t i;
    int k;
    for (i = 0; i < n; i++) {
        c ^= p[i];
        for (k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}

/* ---- the operations, natively or through bridge32 ----------------------------- */

typedef struct zops {
    void *ctx;
    const char *(*version)(struct zops *);
    uint32_t (*crc32)(struct zops *, uint32_t, const uint8_t *, uint32_t);
    uint32_t (*adler32)(struct zops *, uint32_t, const uint8_t *, uint32_t);
    uint32_t (*bound)(struct zops *, uint32_t);
    int (*compress2)(struct zops *, uint8_t *, uint32_t *, const uint8_t *, uint32_t, int);
    int (*uncompress)(struct zops *, uint8_t *, uint32_t *, const uint8_t *, uint32_t);
    /* streams the whole input through deflate or inflate in chunks */
    int (*deflate_all)(struct zops *, const uint8_t *, uint32_t, uint8_t *, uint32_t *,
                       int level, int wbits, int memlevel, int strategy, uint32_t in_chunk, uint32_t out_chunk);
    int (*inflate_all)(struct zops *, const uint8_t *, uint32_t, uint8_t *, uint32_t *, int wbits,
                       uint32_t in_chunk, uint32_t out_chunk);
    /* writes a .gz file (gzwrite, then gzprintf), reads it back with gzread */
    int (*gz_roundtrip)(struct zops *, const uint8_t *, uint32_t, int level, uint8_t *, uint32_t *);
} zops;

/* ---- inputs -------------------------------------------------------------------- */

static uint32_t lcg;
static uint32_t rnd(void) { lcg = lcg * 1103515245u + 12345u; return lcg >> 8; }

static uint8_t *make_input(int kind, uint32_t n)
{
    static const char *const words[] = { "the", "quick", "brown", "fox", "jumps", "over", "lazy", "dog",
                                         "bridge32", "emulates", "x86", "code", "and", "calls", "zlib", "\n" };
    uint8_t *b = (uint8_t *)malloc(n ? n : 1);
    uint32_t i = 0;
    lcg = 12345u + (uint32_t)kind * 7u + n;
    switch (kind) {
    case 0:   /* text */
        while (i < n) {
            const char *w = words[rnd() % 16];
            while (*w && i < n) b[i++] = (uint8_t)*w++;
            if (i < n) b[i++] = ' ';
        }
        break;
    case 1:   /* noise */
        for (; i < n; i++) b[i] = (uint8_t)rnd();
        break;
    case 2:   /* zeros */
        memset(b, 0, n ? n : 1);
        break;
    default:  /* runs and structure */
        for (; i < n; i++) b[i] = (uint8_t)((i / 37) % 7 == 0 ? rnd() : (i * 31) >> 5);
        break;
    }
    return b;
}

static void scenario(zops *z, transcript *t)
{
    static const uint32_t sizes[] = { 0, 1, 100, 4096, 65536 + 123, 300000 };
    static const int levels[] = { -1, 0, 1, 6, 9 };
    unsigned si, kind, li;
    const char *v = z->version(z);
    say(t, "version %s", v ? v : "(null)");
    for (kind = 0; kind < 4; kind++) {
        for (si = 0; si < sizeof sizes / sizeof sizes[0]; si++) {
            uint32_t n = sizes[si], bound = z->bound(z, n), dlen, ulen;
            uint8_t *in = make_input((int)kind, n), *dst = (uint8_t *)malloc(n + n / 4 + 1024), *back = (uint8_t *)malloc(n + 64);
            say(t, "input kind %u size %u: crc32 %08x adler32 %08x bound %u", kind, n,
                z->crc32(z, 0, in, n), z->adler32(z, 1, in, n), bound);
            for (li = 0; li < sizeof levels / sizeof levels[0]; li++) {
                int rc;
                dlen = bound;
                rc = z->compress2(z, dst, &dlen, in, n, levels[li]);
                say(t, "  compress2 level %d: rc %d len %u crc %08x", levels[li], rc, dlen, crc(dst, dlen));
                ulen = n + 64;
                rc = z->uncompress(z, back, &ulen, dst, dlen);
                say(t, "  uncompress: rc %d len %u %s", rc, ulen, ulen == n && !memcmp(back, in, n) ? "same" : "DIFFERENT");
            }
            if (n >= 100) {
                static const int wb[] = { 15, -15, 31, 9 };
                unsigned k, strat;
                for (k = 0; k < 4; k++) {
                    for (strat = 0; strat < 5; strat++) {
                        int rc;
                        uint32_t chunk_in = 1000 + 777 * k, chunk_out = 500 + 313 * strat;
                        /* small memLevels on noise can need more than compressBound */
                        dlen = n + n / 4 + 1024;
                        rc = z->deflate_all(z, in, n, dst, &dlen, (int)(strat * 2 + k) % 10, wb[k], 8 - (int)k, (int)strat,
                                            chunk_in, chunk_out);
                        /* the gzip header names the OS that built zlib (byte 9) */
                        if (wb[k] == 31 && dlen > 9) dst[9] = 0xFF;
                        ulen = n + 64;
                        say(t, "  deflate wbits %d strategy %u: rc %d len %u crc %08x", wb[k], strat, rc, dlen, crc(dst, dlen));
                        rc = z->inflate_all(z, dst, dlen, back, &ulen, wb[k] == 9 ? 9 : wb[k] == 31 ? 47 : wb[k], 333, 4000);
                        say(t, "  inflate: rc %d len %u %s", rc, ulen, ulen == n && !memcmp(back, in, n) ? "same" : "DIFFERENT");
                    }
                }
            }
            if (si == 3 || si == 5) {
                int rc;
                ulen = n + 4096;
                back = (uint8_t *)realloc(back, ulen);
                rc = z->gz_roundtrip(z, in, n, (int)kind * 3, back, &ulen);
                say(t, "  gz round trip: rc %d len %u crc %08x", rc, ulen, crc(back, ulen));
            }
            free(in);
            free(dst);
            free(back);
        }
    }
}

/* ---- through bridge32 ------------------------------------------------------------- */

typedef struct {
    b32_process *p;
    b32_module *m;
    uint32_t f_version, f_crc32, f_adler32, f_bound, f_compress2, f_uncompress,
             f_deflateInit2, f_deflate, f_deflateEnd, f_inflateInit2, f_inflate, f_inflateEnd,
             f_gzopen, f_gzwrite, f_gzread, f_gzclose, f_gzprintf;
    int failed;
    char vbuf[64];
} emu;

static b32_val V(uint32_t u) { b32_val v; memset(&v, 0, sizeof v); v.u = u; return v; }

static uint32_t call(emu *e, uint32_t fn, const char *sig, const b32_val *args)
{
    b32_val r;
    b32_exit_info info;
    r.u = 0;
    if (e->failed) return 0;
    if (b32_process_call_sig(e->p, fn, B32_CDECL, sig, args, &r, &info) != B32_EXIT_NONE) {
        printf("guest call stopped: exit %d at %08x: %s\n", (int)info.reason, (unsigned)info.eip, b32_process_last_error(e->p));
        e->failed = 1;
        return 0;
    }
    return r.u;
}

static uint32_t gput(emu *e, const void *src, uint32_t n)
{
    uint32_t a = b32_process_malloc(e->p, n ? n : 1);
    if (a && n) b32_mem_write(b32_process_mem(e->p), a, src, n);
    return a;
}

static uint32_t g32(emu *e, uint32_t a) { uint32_t v = 0; b32_mem_read(b32_process_mem(e->p), a, &v, 4); return v; }
static void s32(emu *e, uint32_t a, uint32_t v) { b32_mem_write(b32_process_mem(e->p), a, &v, 4); }

static const char *e_version(zops *z)
{
    emu *e = (emu *)z->ctx;
    const char *s;
    uint32_t a = call(e, e->f_version, "p()", NULL);
    s = a ? b32_process_str(e->p, a) : NULL;
    snprintf(e->vbuf, sizeof e->vbuf, "%s", s ? s : "?");
    return e->vbuf;
}

static uint32_t e_sum(zops *z, uint32_t fn, uint32_t init, const uint8_t *b, uint32_t n)
{
    emu *e = (emu *)z->ctx;
    b32_val a[3];
    uint32_t g = gput(e, b, n), r;
    a[0] = V(init); a[1] = V(g); a[2] = V(n);
    r = call(e, fn, "u(upu)", a);
    b32_process_free(e->p, g);
    return r;
}
static uint32_t e_crc32(zops *z, uint32_t i, const uint8_t *b, uint32_t n) { return e_sum(z, ((emu *)z->ctx)->f_crc32, i, b, n); }
static uint32_t e_adler32(zops *z, uint32_t i, const uint8_t *b, uint32_t n) { return e_sum(z, ((emu *)z->ctx)->f_adler32, i, b, n); }
static uint32_t e_bound(zops *z, uint32_t n) { b32_val a[1]; a[0] = V(n); return call((emu *)z->ctx, ((emu *)z->ctx)->f_bound, "u(u)", a); }

static int e_compress2(zops *z, uint8_t *dst, uint32_t *dlen, const uint8_t *src, uint32_t n, int level)
{
    emu *e = (emu *)z->ctx;
    b32_val a[5];
    uint32_t gs = gput(e, src, n), gd = b32_process_malloc(e->p, *dlen + 1), gl = gput(e, dlen, 4);
    int rc;
    a[0] = V(gd); a[1] = V(gl); a[2] = V(gs); a[3] = V(n); a[4] = V((uint32_t)level);
    rc = (int)call(e, e->f_compress2, "i(pppui)", a);
    *dlen = g32(e, gl);
    b32_mem_read(b32_process_mem(e->p), gd, dst, *dlen);
    b32_process_free(e->p, gs); b32_process_free(e->p, gd); b32_process_free(e->p, gl);
    return rc;
}

static int e_uncompress(zops *z, uint8_t *dst, uint32_t *dlen, const uint8_t *src, uint32_t n)
{
    emu *e = (emu *)z->ctx;
    b32_val a[4];
    uint32_t gs = gput(e, src, n), gd = b32_process_malloc(e->p, *dlen + 1), gl = gput(e, dlen, 4);
    int rc;
    a[0] = V(gd); a[1] = V(gl); a[2] = V(gs); a[3] = V(n);
    rc = (int)call(e, e->f_uncompress, "i(pppu)", a);
    *dlen = g32(e, gl);
    b32_mem_read(b32_process_mem(e->p), gd, dst, *dlen);
    b32_process_free(e->p, gs); b32_process_free(e->p, gd); b32_process_free(e->p, gl);
    return rc;
}

/* z_stream in the 32-bit layout */
enum { ZS_NEXT_IN = 0, ZS_AVAIL_IN = 4, ZS_NEXT_OUT = 12, ZS_AVAIL_OUT = 16, ZS_SIZE = 56 };

static int e_stream(zops *z, int deflating, const uint8_t *src, uint32_t n, uint8_t *dst, uint32_t *dlen,
                    int level, int wbits, int memlevel, int strategy, uint32_t in_chunk, uint32_t out_chunk)
{
    emu *e = (emu *)z->ctx;
    uint32_t strm = b32_process_calloc(e->p, ZS_SIZE), gs = gput(e, src, n), gd = b32_process_malloc(e->p, *dlen + 1);
    uint32_t ver = b32_process_strdup(e->p, "1.3.1"), fed = 0, out = 0;
    b32_val a[8];
    int rc;
    a[0] = V(strm);
    if (deflating) {
        a[1] = V((uint32_t)level); a[2] = V(8); a[3] = V((uint32_t)wbits); a[4] = V((uint32_t)memlevel);
        a[5] = V((uint32_t)strategy); a[6] = V(ver); a[7] = V(ZS_SIZE);
        rc = (int)call(e, e->f_deflateInit2, "i(piiiiipi)", a);
    } else {
        a[1] = V((uint32_t)wbits); a[2] = V(ver); a[3] = V(ZS_SIZE);
        rc = (int)call(e, e->f_inflateInit2, "i(pipi)", a);
    }
    if (rc != 0) goto done;
    for (;;) {
        uint32_t give = n - fed < in_chunk ? n - fed : in_chunk, room = *dlen - out < out_chunk ? *dlen - out : out_chunk;
        int flush = deflating && fed + give == n ? 4 : 0;
        s32(e, strm + ZS_NEXT_IN, gs + fed); s32(e, strm + ZS_AVAIL_IN, give);
        s32(e, strm + ZS_NEXT_OUT, gd + out); s32(e, strm + ZS_AVAIL_OUT, room);
        a[0] = V(strm); a[1] = V((uint32_t)flush);
        rc = (int)call(e, deflating ? e->f_deflate : e->f_inflate, "i(pi)", a);
        fed += give - g32(e, strm + ZS_AVAIL_IN);
        out += room - g32(e, strm + ZS_AVAIL_OUT);
        if (rc == 1 || e->failed) break;              /* Z_STREAM_END */
        if (rc != 0 && rc != -5) break;               /* an error (Z_BUF_ERROR means go on) */
        if (rc == -5 && fed == n && !room) break;
        if (!deflating && fed == n && rc == -5) break;
    }
    a[0] = V(strm);
    call(e, deflating ? e->f_deflateEnd : e->f_inflateEnd, "i(p)", a);
    *dlen = out;
    b32_mem_read(b32_process_mem(e->p), gd, dst, out);
done:
    b32_process_free(e->p, strm); b32_process_free(e->p, gs); b32_process_free(e->p, gd); b32_process_free(e->p, ver);
    return rc;
}

static int e_deflate_all(zops *z, const uint8_t *s, uint32_t n, uint8_t *d, uint32_t *dl, int level, int wbits,
                         int memlevel, int strategy, uint32_t ic, uint32_t oc)
{
    return e_stream(z, 1, s, n, d, dl, level, wbits, memlevel, strategy, ic, oc);
}
static int e_inflate_all(zops *z, const uint8_t *s, uint32_t n, uint8_t *d, uint32_t *dl, int wbits, uint32_t ic, uint32_t oc)
{
    return e_stream(z, 0, s, n, d, dl, 0, wbits, 0, 0, ic, oc);
}

static int e_gz_roundtrip(zops *z, const uint8_t *src, uint32_t n, int level, uint8_t *out, uint32_t *outn)
{
    emu *e = (emu *)z->ctx;
    char mode[8];
    uint32_t name = b32_process_strdup(e->p, "sub\\test.gz"), gs = gput(e, src, n), gm, gf, gb;
    uint32_t fmt = b32_process_strdup(e->p, "|%s|%5d|%.3f|%x|\n"), str = b32_process_strdup(e->p, "printf through zlib");
    b32_val a[6];
    int rc, got;
    snprintf(mode, sizeof mode, "wb%d", level);
    gm = b32_process_strdup(e->p, mode);
    a[0] = V(name); a[1] = V(gm);
    gf = call(e, e->f_gzopen, "p(pp)", a);
    if (!gf) return -100;
    a[0] = V(gf); a[1] = V(gs); a[2] = V(n);
    rc = (int)call(e, e->f_gzwrite, "i(ppu)", a);
    memset(a, 0, sizeof a);
    a[0].u = gf; a[1].u = fmt; a[2].u = str; a[3].i = -42; a[4].d = 3.14159; a[5].u = 0xBEEF;
    rc += (int)call(e, e->f_gzprintf, "i(pppidu)", a);
    a[0] = V(gf);
    call(e, e->f_gzclose, "i(p)", a);
    b32_process_free(e->p, gm);
    gm = b32_process_strdup(e->p, "rb");
    a[0] = V(name); a[1] = V(gm);
    gf = call(e, e->f_gzopen, "p(pp)", a);
    if (!gf) return -101;
    gb = b32_process_malloc(e->p, *outn);
    a[0] = V(gf); a[1] = V(gb); a[2] = V(*outn);
    got = (int)call(e, e->f_gzread, "i(ppu)", a);
    a[0] = V(gf);
    call(e, e->f_gzclose, "i(p)", a);
    *outn = got > 0 ? (uint32_t)got : 0;
    b32_mem_read(b32_process_mem(e->p), gb, out, *outn);
    b32_process_free(e->p, gb); b32_process_free(e->p, gm); b32_process_free(e->p, name);
    b32_process_free(e->p, gs); b32_process_free(e->p, fmt); b32_process_free(e->p, str);
    return rc;
}

/* ---- natively ----------------------------------------------------------------------- */

#ifdef B32_HAVE_NATIVE_ZLIB
static const char *n_version(zops *z) { (void)z; return zlibVersion(); }
static uint32_t n_crc32(zops *z, uint32_t i, const uint8_t *b, uint32_t n) { (void)z; return (uint32_t)crc32(i, b, n); }
static uint32_t n_adler32(zops *z, uint32_t i, const uint8_t *b, uint32_t n) { (void)z; return (uint32_t)adler32(i, b, n); }
static uint32_t n_bound(zops *z, uint32_t n) { (void)z; return (uint32_t)compressBound(n); }
static int n_compress2(zops *z, uint8_t *d, uint32_t *dl, const uint8_t *s, uint32_t n, int level)
{
    uLongf l = *dl;
    int rc = compress2(d, &l, s, n, level);
    (void)z;
    *dl = (uint32_t)l;
    return rc;
}
static int n_uncompress(zops *z, uint8_t *d, uint32_t *dl, const uint8_t *s, uint32_t n)
{
    uLongf l = *dl;
    int rc = uncompress(d, &l, s, n);
    (void)z;
    *dl = (uint32_t)l;
    return rc;
}
static int n_stream(int deflating, const uint8_t *src, uint32_t n, uint8_t *dst, uint32_t *dlen,
                    int level, int wbits, int memlevel, int strategy, uint32_t in_chunk, uint32_t out_chunk)
{
    z_stream s;
    uint32_t fed = 0, out = 0;
    int rc;
    memset(&s, 0, sizeof s);
    rc = deflating ? deflateInit2(&s, level, 8, wbits, memlevel, strategy) : inflateInit2(&s, wbits);
    if (rc != Z_OK) return rc;
    for (;;) {
        uint32_t give = n - fed < in_chunk ? n - fed : in_chunk, room = *dlen - out < out_chunk ? *dlen - out : out_chunk;
        int flush = deflating && fed + give == n ? Z_FINISH : Z_NO_FLUSH;
        s.next_in = (Bytef *)(uintptr_t)(src + fed); s.avail_in = give;
        s.next_out = dst + out; s.avail_out = room;
        rc = deflating ? deflate(&s, flush) : inflate(&s, flush);
        fed += give - s.avail_in;
        out += room - s.avail_out;
        if (rc == Z_STREAM_END) break;
        if (rc != Z_OK && rc != Z_BUF_ERROR) break;
        if (rc == Z_BUF_ERROR && fed == n && !room) break;
        if (!deflating && fed == n && rc == Z_BUF_ERROR) break;
    }
    if (deflating) deflateEnd(&s); else inflateEnd(&s);
    *dlen = out;
    return rc;
}
static int n_deflate_all(zops *z, const uint8_t *s, uint32_t n, uint8_t *d, uint32_t *dl, int level, int wbits,
                         int memlevel, int strategy, uint32_t ic, uint32_t oc)
{
    (void)z;
    return n_stream(1, s, n, d, dl, level, wbits, memlevel, strategy, ic, oc);
}
static int n_inflate_all(zops *z, const uint8_t *s, uint32_t n, uint8_t *d, uint32_t *dl, int wbits, uint32_t ic, uint32_t oc)
{
    (void)z;
    return n_stream(0, s, n, d, dl, 0, wbits, 0, 0, ic, oc);
}
static int n_gz_roundtrip(zops *z, const uint8_t *src, uint32_t n, int level, uint8_t *out, uint32_t *outn)
{
    char mode[8], path[1100];
    gzFile f;
    int rc, got;
    snprintf(mode, sizeof mode, "wb%d", level);
    snprintf(path, sizeof path, "%s/native.gz", (const char *)z->ctx);
    f = gzopen(path, mode);
    if (!f) return -100;
    rc = gzwrite(f, src, n);
    rc += gzprintf(f, "|%s|%5d|%.3f|%x|\n", "printf through zlib", -42, 3.14159, 0xBEEFu);
    gzclose(f);
    f = gzopen(path, "rb");
    if (!f) return -101;
    got = gzread(f, out, *outn);
    gzclose(f);
    *outn = got > 0 ? (uint32_t)got : 0;
    remove(path);
    return rc;
}
#endif

/* ---- main ---------------------------------------------------------------------------- */

static void logger(void *user, b32_log_level level, const char *msg)
{
    (void)user;
    if (verbose || level >= B32_LOG_WARN) printf("    [%d] %s\n", (int)level, msg);
}

static void *read_file(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    long len;
    void *b;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    len = ftell(f);
    fseek(f, 0, SEEK_SET);
    b = malloc(len > 0 ? (size_t)len : 1);
    if (!b || fread(b, 1, (size_t)len, f) != (size_t)len) { fclose(f); free(b); return NULL; }
    fclose(f);
    *n = (size_t)len;
    return b;
}

static uint32_t need(emu *e, const char *name)
{
    uint32_t a = b32_module_export(e->m, name);
    if (!a) { printf("zlib DLL has no export %s\n", name); e->failed = 1; }
    return a;
}

int main(int argc, char **argv)
{
    const char *dll = NULL, *root;
    char rootbuf[1024];
    emu e;
    zops z;
    transcript te, tn;
    b32_process_config cfg;
    b32_win32_config wc;
    void *img;
    size_t size;
    int i, rc = 0;
    b32_status st;

    setvbuf(stdout, NULL, _IONBF, 0);
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) verbose = 1;
        else dll = argv[i];
    }
    if (!dll) dll = getenv("BRIDGE32_ZLIB_DLL");
    if (!dll || !*dll) { printf("no zlib DLL given: skipped\n"); return 77; }
    img = read_file(dll, &size);
    if (!img) { printf("cannot read %s\n", dll); return 1; }

    /* a scratch directory for the .gz files: next to the DLL's copy */
    root = getenv("BRIDGE32_TEST_ROOT");
    if (!root || !*root) {
        snprintf(rootbuf, sizeof rootbuf, "zlibtest-root");
        root = rootbuf;
    }
#ifdef _WIN32
    { char cmd[1100]; snprintf(cmd, sizeof cmd, "mkdir \"%s\\sub\" 2>nul", root); if (system(cmd)) {} }
#else
    { char cmd[1100]; snprintf(cmd, sizeof cmd, "mkdir -p '%s/sub'", root); if (system(cmd)) {} }
#endif

    memset(&cfg, 0, sizeof cfg);
    cfg.log = logger;
    memset(&e, 0, sizeof e);
    e.p = b32_process_create(&cfg);
    if (!e.p) { printf("cannot create a process\n"); return 1; }
    memset(&wc, 0, sizeof wc);
    wc.root = root;
    if (b32_process_add_win32(e.p, &wc) != B32_OK) { printf("b32_process_add_win32 failed\n"); return 1; }
    st = b32_process_load(e.p, "zlib1.dll", img, size, 0, &e.m);
    free(img);
    if (st != B32_OK) { printf("load failed (%d): %s\n", (int)st, b32_process_last_error(e.p)); return 1; }
    e.f_version = need(&e, "zlibVersion");
    e.f_crc32 = need(&e, "crc32");
    e.f_adler32 = need(&e, "adler32");
    e.f_bound = need(&e, "compressBound");
    e.f_compress2 = need(&e, "compress2");
    e.f_uncompress = need(&e, "uncompress");
    e.f_deflateInit2 = need(&e, "deflateInit2_");
    e.f_deflate = need(&e, "deflate");
    e.f_deflateEnd = need(&e, "deflateEnd");
    e.f_inflateInit2 = need(&e, "inflateInit2_");
    e.f_inflate = need(&e, "inflate");
    e.f_inflateEnd = need(&e, "inflateEnd");
    e.f_gzopen = need(&e, "gzopen");
    e.f_gzwrite = need(&e, "gzwrite");
    e.f_gzread = need(&e, "gzread");
    e.f_gzclose = need(&e, "gzclose");
    e.f_gzprintf = need(&e, "gzprintf");
    if (e.failed) return 1;

    memset(&z, 0, sizeof z);
    z.ctx = &e;
    z.version = e_version; z.crc32 = e_crc32; z.adler32 = e_adler32; z.bound = e_bound;
    z.compress2 = e_compress2; z.uncompress = e_uncompress;
    z.deflate_all = e_deflate_all; z.inflate_all = e_inflate_all; z.gz_roundtrip = e_gz_roundtrip;
    memset(&te, 0, sizeof te);
    scenario(&z, &te);
    if (e.failed) { printf("the emulated run stopped early\n"); rc = 1; }
    if (strstr(te.text, "DIFFERENT")) { printf("an emulated round trip lost data\n"); rc = 1; }

#ifdef B32_HAVE_NATIVE_ZLIB
    memset(&z, 0, sizeof z);
    z.ctx = (void *)root;
    z.version = n_version; z.crc32 = n_crc32; z.adler32 = n_adler32; z.bound = n_bound;
    z.compress2 = n_compress2; z.uncompress = n_uncompress;
    z.deflate_all = n_deflate_all; z.inflate_all = n_inflate_all; z.gz_roundtrip = n_gz_roundtrip;
    memset(&tn, 0, sizeof tn);
    scenario(&z, &tn);
    if (strcmp(te.text, tn.text)) {
        const char *a = te.text, *b = tn.text;
        int line = 1;
        while (*a && *a == *b) { if (*a == '\n') line++; a++; b++; }
        printf("emulated and native transcripts differ at line %d\n  emulated: %.120s\n  native:   %.120s\n", line, a, b);
        rc = 1;
    } else {
        printf("emulated and native transcripts match\n");
    }
    free(tn.text);
#else
    (void)tn;
    printf("no native zlib linked in: checked the emulated round trips only\n");
#endif
    {
        int lines = 0;
        const char *c;
        for (c = te.text; c && *c; c++) lines += *c == '\n';
        printf("%s: %d transcript lines, %s\n", dll, lines, rc ? "FAILED" : "ok");
    }
    free(te.text);
    b32_process_destroy(e.p);
    return rc;
}
