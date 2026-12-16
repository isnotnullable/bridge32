/*
 * libpng (with zlib): encoding and decoding in memory across colour
 * types, bit depths, interlacing, filters and compression levels, the
 * read transforms, the simplified API, and a damaged CRC (libpng's errors
 * are a longjmp out of the library).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "rc.h"
#include "png.h"
#include "zlib.h"

typedef struct { const unsigned char *p; size_t n, at; } rd_src;

static void wr_fn(png_structp png, png_bytep data, size_t n) { rc_buf_put((rc_buf *)png_get_io_ptr(png), data, n); }
static void fl_fn(png_structp png) { (void)png; }
static void rd_fn(png_structp png, png_bytep data, size_t n)
{
    rd_src *s = (rd_src *)png_get_io_ptr(png);
    if (s->at + n > s->n) png_error(png, "read past the end");
    memcpy(data, s->p + s->at, n);
    s->at += n;
}
static char last_err[256];
static void err_fn(png_structp png, png_const_charp msg)
{
    snprintf(last_err, sizeof last_err, "%s", msg);
    png_longjmp(png, 1);
}
static void warn_fn(png_structp png, png_const_charp msg) { (void)png; (void)msg; }

typedef struct { int w, h, color, depth, interlace, filters, level, strategy; } enc_opts;

static int channels(int color)
{
    switch (color) {
    case PNG_COLOR_TYPE_GRAY: case PNG_COLOR_TYPE_PALETTE: return 1;
    case PNG_COLOR_TYPE_GRAY_ALPHA: return 2;
    case PNG_COLOR_TYPE_RGB: return 3;
    default: return 4;
    }
}

static unsigned char *make_rows(const enc_opts *e, size_t *rowbytes)
{
    int ch = channels(e->color), x, y, c;
    size_t rb = ((size_t)e->w * ch * e->depth + 7) / 8;
    unsigned char *img = (unsigned char *)calloc(rb, (size_t)e->h);
    unsigned s = (unsigned)(e->w * 31 + e->color);
    int maxv = (1 << e->depth) - 1;
    for (y = 0; y < e->h; y++)
        for (x = 0; x < e->w; x++)
            for (c = 0; c < ch; c++) {
                int v = ((x * (c + 2) + y * 3 + ((x ^ y) & 12)) * 37) & 0xFFFF;
                if ((x / 8 + y / 8) % 3 == 0) v = (int)(rc_rand(&s) & 0xFFFF);
                v = v % (maxv + 1);
                if (e->color == PNG_COLOR_TYPE_PALETTE && v > 99) v %= 100;
                {
                    size_t bit = ((size_t)x * ch + c) * e->depth;
                    unsigned char *row = img + (size_t)y * rb;
                    if (e->depth == 16) { row[bit / 8] = (unsigned char)(v >> 8); row[bit / 8 + 1] = (unsigned char)v; }
                    else if (e->depth == 8) row[bit / 8] = (unsigned char)v;
                    else row[bit / 8] |= (unsigned char)(v << (8 - e->depth - (int)(bit % 8)));
                }
            }
    *rowbytes = rb;
    return img;
}

static int encode(const enc_opts *e, const unsigned char *img, size_t rb, rc_buf *out)
{
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, err_fn, warn_fn);
    png_infop info = png_create_info_struct(png);
    png_bytep *rows = (png_bytep *)malloc(sizeof(png_bytep) * (size_t)e->h);
    int y;
    if (setjmp(png_jmpbuf(png))) { png_destroy_write_struct(&png, &info); free(rows); return 0; }
    png_set_write_fn(png, out, wr_fn, fl_fn);
    png_set_IHDR(png, info, (png_uint_32)e->w, (png_uint_32)e->h, e->depth, e->color, e->interlace,
                 PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    if (e->color == PNG_COLOR_TYPE_PALETTE) {
        png_color pal[100];
        png_byte trans[10];
        int i;
        for (i = 0; i < 100; i++) { pal[i].red = (png_byte)(i * 7); pal[i].green = (png_byte)(255 - i * 2); pal[i].blue = (png_byte)(i * i); }
        for (i = 0; i < 10; i++) trans[i] = (png_byte)(i * 25);
        png_set_PLTE(png, info, pal, 1 << e->depth < 100 ? 1 << e->depth : 100);
        png_set_tRNS(png, info, trans, 10, NULL);
    }
    {
        png_text t[2];
        memset(t, 0, sizeof t);
        t[0].compression = PNG_TEXT_COMPRESSION_NONE; t[0].key = (png_charp)"Title"; t[0].text = (png_charp)"bridge32 rc";
        t[1].compression = PNG_TEXT_COMPRESSION_zTXt; t[1].key = (png_charp)"Comment"; t[1].text = (png_charp)"compressed text chunk, compressed text chunk";
        png_set_text(png, info, t, 2);
    }
    png_set_gAMA(png, info, 0.45455);
    png_set_filter(png, 0, e->filters);
    png_set_compression_level(png, e->level);
    png_set_compression_strategy(png, e->strategy);
    for (y = 0; y < e->h; y++) rows[y] = (png_bytep)(img + (size_t)y * rb);
    png_set_rows(png, info, rows);
    png_write_png(png, info, PNG_TRANSFORM_IDENTITY, NULL);
    png_destroy_write_struct(&png, &info);
    free(rows);
    return 1;
}

/* the low-level reader with a set of transforms; the result's hash */
static int decode(const unsigned char *data, size_t n, int xf, rc_u64 *hash, png_uint_32 *w, png_uint_32 *h, int *ch)
{
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, err_fn, warn_fn);
    png_infop info = png_create_info_struct(png);
    rd_src src;
    unsigned char *volatile img = NULL;
    png_bytep *volatile rows = NULL;
    png_uint_32 y;
    size_t rb;
    src.p = data; src.n = n; src.at = 0;
    if (setjmp(png_jmpbuf(png))) { png_destroy_read_struct(&png, &info, NULL); free((void *)img); free((void *)rows); return 0; }
    png_set_read_fn(png, &src, rd_fn);
    png_read_info(png, info);
    if (xf & 1) png_set_expand(png);
    if (xf & 2) png_set_strip_16(png);
    if (xf & 4) png_set_gray_to_rgb(png);
    if (xf & 8) png_set_add_alpha(png, 0xFF, PNG_FILLER_AFTER);
    if (xf & 16) png_set_bgr(png);
    if (xf & 32) { double g; if (png_get_gAMA(png, info, &g)) png_set_gamma(png, 2.2, g); }
    if (xf & 64) png_set_rgb_to_gray_fixed(png, 1, -1, -1);
    png_set_interlace_handling(png);
    png_read_update_info(png, info);
    *w = png_get_image_width(png, info);
    *h = png_get_image_height(png, info);
    *ch = png_get_channels(png, info);
    rb = png_get_rowbytes(png, info);
    /* zeroed: an interlaced image of sub-byte pixels leaves a row's padding
     * bits as they were */
    img = (unsigned char *)calloc(rb, *h);
    rows = (png_bytep *)malloc(sizeof(png_bytep) * *h);
    for (y = 0; y < *h; y++) rows[y] = img + y * rb;
    png_read_image(png, (png_bytepp)rows);
    png_read_end(png, info);
    *hash = rc_hash(img, rb * *h);
    png_destroy_read_struct(&png, &info, NULL);
    free((void *)img);
    free((void *)rows);
    return 1;
}

int RC_CALL rc_test(char *out, int cap)
{
    static const enc_opts encs[] = {
        { 97, 61, PNG_COLOR_TYPE_RGB, 8, PNG_INTERLACE_NONE, PNG_ALL_FILTERS, 6, Z_DEFAULT_STRATEGY },
        { 97, 61, PNG_COLOR_TYPE_RGB_ALPHA, 16, PNG_INTERLACE_ADAM7, PNG_ALL_FILTERS, 9, Z_DEFAULT_STRATEGY },
        { 64, 40, PNG_COLOR_TYPE_GRAY, 1, PNG_INTERLACE_NONE, PNG_FILTER_NONE, 1, Z_FILTERED },
        { 63, 41, PNG_COLOR_TYPE_GRAY, 4, PNG_INTERLACE_ADAM7, PNG_FILTER_PAETH, 6, Z_RLE },
        { 80, 50, PNG_COLOR_TYPE_GRAY_ALPHA, 8, PNG_INTERLACE_NONE, PNG_FILTER_SUB | PNG_FILTER_UP, 3, Z_HUFFMAN_ONLY },
        { 77, 33, PNG_COLOR_TYPE_PALETTE, 8, PNG_INTERLACE_NONE, PNG_FILTER_AVG, 6, Z_DEFAULT_STRATEGY },
        { 50, 50, PNG_COLOR_TYPE_PALETTE, 2, PNG_INTERLACE_ADAM7, PNG_ALL_FILTERS, 0, Z_DEFAULT_STRATEGY },
    };
    static const int xfs[] = { 0, 1 | 2 | 4 | 8, 1 | 32, 1 | 2 | 64 | 16 };
    size_t i, j;
    RC_BEGIN(out, cap);
    rc_printf(o, "libpng %s, zlib %s\n", png_get_libpng_ver(NULL), zlibVersion());
    for (i = 0; i < sizeof encs / sizeof encs[0]; i++) {
        rc_buf b = { 0, 0, 0 };
        size_t rb;
        unsigned char *img = make_rows(&encs[i], &rb);
        if (!encode(&encs[i], img, rb, &b)) { rc_printf(o, "enc %u: error %s\n", (unsigned)i, last_err); free(img); continue; }
        rc_printf(o, "enc %u: %u bytes " RC_HASH_FMT "\n", (unsigned)i, (unsigned)b.n, RC_HASH_ARG(rc_hash(b.p, b.n)));
        for (j = 0; j < sizeof xfs / sizeof xfs[0]; j++) {
            rc_u64 h = 0;
            png_uint_32 w = 0, hh = 0;
            int ch = 0;
            if (decode(b.p, b.n, xfs[j], &h, &w, &hh, &ch))
                rc_printf(o, "  xf %d: %ux%ux%d " RC_HASH_FMT "%s\n", xfs[j], (unsigned)w, (unsigned)hh, ch, RC_HASH_ARG(h),
                          xfs[j] == 0 && encs[i].interlace == PNG_INTERLACE_NONE && h == rc_hash(img, rb * (size_t)encs[i].h) ? " (same as the input)" : "");
            else
                rc_printf(o, "  xf %d: error %s\n", xfs[j], last_err);
        }
        if (i == 0) {
            rc_u64 h;
            png_uint_32 w, hh;
            int ch;
            png_image im;
            b.p[b.n / 2] ^= 0x20;   /* inside IDAT: a CRC error */
            rc_printf(o, "  damaged: %s\n", decode(b.p, b.n, 0, &h, &w, &hh, &ch) ? "decoded" : last_err);
            rc_printf(o, "  truncated: %s\n", decode(b.p, 100, 0, &h, &w, &hh, &ch) ? "decoded" : last_err);
            b.p[b.n / 2] ^= 0x20;
            /* the simplified API */
            memset(&im, 0, sizeof im);
            im.version = PNG_IMAGE_VERSION;
            if (png_image_begin_read_from_memory(&im, b.p, b.n)) {
                png_bytep buf;
                im.format = PNG_FORMAT_BGRA;
                buf = (png_bytep)malloc(PNG_IMAGE_SIZE(im));
                if (png_image_finish_read(&im, NULL, buf, 0, NULL))
                    rc_printf(o, "  simplified: %ux%u " RC_HASH_FMT "\n", (unsigned)im.width, (unsigned)im.height, RC_HASH_ARG(rc_hash(buf, PNG_IMAGE_SIZE(im))));
                else rc_printf(o, "  simplified: %s\n", im.message);
                free(buf);
            }
        }
        free(b.p);
        free(img);
    }
    {
        /* zlib on its own */
        unsigned char src[5000], dst[6000], back[5000];
        uLongf dl = sizeof dst, bl = sizeof back;
        unsigned s = 5;
        for (i = 0; i < sizeof src; i++) src[i] = (unsigned char)(i % 13 < 6 ? 'a' + i % 7 : rc_rand(&s));
        compress2(dst, &dl, src, sizeof src, 9);
        uncompress(back, &bl, dst, dl);
        rc_printf(o, "zlib: %lu -> %lu, crc %08lx adler %08lx, round trip %s\n", (unsigned long)sizeof src, (unsigned long)dl,
                  crc32(0, src, sizeof src), adler32(1, src, sizeof src), bl == sizeof src && !memcmp(back, src, bl) ? "ok" : "FAILED");
    }
    RC_END();
}

int RC_CALL rc_bench_count(void) { return 2; }
const char *RC_CALL rc_bench_name(int i) { return i ? "libpng decode (RGBA)" : "libpng encode (RGBA, level 6)"; }

static unsigned char *bench_img;
static rc_buf bench_png;
static int bench_w;

unsigned RC_CALL rc_bench(int i, int quick)
{
    enc_opts e = { 1024, 768, PNG_COLOR_TYPE_RGB_ALPHA, 8, PNG_INTERLACE_NONE, PNG_ALL_FILTERS, 6, Z_DEFAULT_STRATEGY };
    size_t rb;
    rc_u64 h = 0;
    png_uint_32 w, hh;
    int ch;
    if (quick) { e.w = 256; e.h = 192; }
    if (bench_w != e.w) {
        free(bench_img); free(bench_png.p);
        memset(&bench_png, 0, sizeof bench_png);
        bench_img = make_rows(&e, &rb);
        encode(&e, bench_img, rb, &bench_png);
        bench_w = e.w;
    }
    rb = (size_t)e.w * 4;
    if (i == 0) {
        rc_buf b = { 0, 0, 0 };
        unsigned r;
        encode(&e, bench_img, rb, &b);
        r = (unsigned)rc_hash(b.p, b.n);
        free(b.p);
        return r;
    }
    decode(bench_png.p, bench_png.n, 0, &h, &w, &hh, &ch);
    return (unsigned)h;
}
