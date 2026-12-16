/*
 * libjpeg-turbo, with its SIMD code: compression and decompression in
 * memory across qualities, subsamplings, progressive and arithmetic
 * coding, the DCT methods and scaling, plus a corrupt stream (libjpeg's
 * errors are a longjmp out of the library).
 *
 * The native run sets JSIMD_FORCESSE2=1, so that both runs take the SSE2
 * code paths bridge32's CPUID offers (rc_native32.c).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "rc.h"
#include <setjmp.h>
#include "jpeglib.h"

typedef struct { struct jpeg_error_mgr pub; jmp_buf jb; char msg[JMSG_LENGTH_MAX]; } errmgr;

static void on_error(j_common_ptr c)
{
    errmgr *e = (errmgr *)c->err;
    c->err->format_message(c, e->msg);
    longjmp(e->jb, 1);
}
static void on_message(j_common_ptr c) { (void)c; }

static unsigned char *make_image(int w, int h, int comps, unsigned seed)
{
    unsigned char *img = (unsigned char *)malloc((size_t)w * h * comps);
    int x, y, c;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            for (c = 0; c < comps; c++) {
                int v = (x * (c + 1) * 3 + y * (3 - c) * 2) & 255;
                if (((x / 16) ^ (y / 16)) & 1) v = 255 - v;          /* edges */
                if ((x - w / 2) * (x - w / 2) + (y - h / 2) * (y - h / 2) < h * h / 9) v = (v + 96) & 255;
                v ^= (int)(rc_rand(&seed) & 7);                      /* noise */
                img[((size_t)y * w + x) * comps + c] = (unsigned char)v;
            }
    return img;
}

typedef struct { int quality, progressive, arith, optimize, samp, gray, dct, smooth, restart; } enc_opts;

static int encode(const unsigned char *img, int w, int h, const enc_opts *eo, unsigned char **out, unsigned long *size, char *err)
{
    struct jpeg_compress_struct c;
    errmgr e;
    JSAMPROW row;
    *out = NULL; *size = 0;
    c.err = jpeg_std_error(&e.pub);
    e.pub.error_exit = on_error;
    e.pub.output_message = on_message;
    if (setjmp(e.jb)) { strcpy(err, e.msg); jpeg_destroy_compress(&c); free(*out); *out = NULL; return 0; }
    jpeg_create_compress(&c);
    jpeg_mem_dest(&c, out, size);
    c.image_width = (JDIMENSION)w;
    c.image_height = (JDIMENSION)h;
    c.input_components = eo->gray ? 1 : 3;
    c.in_color_space = eo->gray ? JCS_GRAYSCALE : JCS_RGB;
    jpeg_set_defaults(&c);
    jpeg_set_quality(&c, eo->quality, TRUE);
    if (!eo->gray) {
        c.comp_info[0].h_samp_factor = eo->samp == 444 ? 1 : 2;
        c.comp_info[0].v_samp_factor = eo->samp == 420 ? 2 : 1;
    }
    if (eo->progressive) jpeg_simple_progression(&c);
    c.arith_code = eo->arith ? TRUE : FALSE;
    c.optimize_coding = eo->optimize ? TRUE : FALSE;
    c.dct_method = (J_DCT_METHOD)eo->dct;
    c.smoothing_factor = eo->smooth;
    c.restart_in_rows = eo->restart;
    jpeg_start_compress(&c, TRUE);
    while (c.next_scanline < c.image_height) {
        row = (JSAMPROW)(img + (size_t)c.next_scanline * w * c.input_components);
        jpeg_write_scanlines(&c, &row, 1);
    }
    jpeg_finish_compress(&c);
    jpeg_destroy_compress(&c);
    return 1;
}

typedef struct { int dct, scale_denom, fancy, smooth, gray_out, quant; } dec_opts;

static int decode(const unsigned char *data, unsigned long size, const dec_opts *d, rc_u64 *hash, int *ow, int *oh, char *err)
{
    struct jpeg_decompress_struct c;
    errmgr e;
    unsigned char *volatile row = NULL;
    c.err = jpeg_std_error(&e.pub);
    e.pub.error_exit = on_error;
    e.pub.output_message = on_message;
    if (setjmp(e.jb)) { strcpy(err, e.msg); jpeg_destroy_decompress(&c); free((void *)row); return 0; }
    jpeg_create_decompress(&c);
    jpeg_mem_src(&c, data, size);
    jpeg_read_header(&c, TRUE);
    c.dct_method = (J_DCT_METHOD)d->dct;
    c.scale_num = 1;
    c.scale_denom = (unsigned)d->scale_denom;
    c.do_fancy_upsampling = d->fancy ? TRUE : FALSE;
    c.do_block_smoothing = d->smooth ? TRUE : FALSE;
    if (d->gray_out) c.out_color_space = JCS_GRAYSCALE;
    if (d->quant) { c.quantize_colors = TRUE; c.desired_number_of_colors = 64; c.dither_mode = JDITHER_FS; }
    jpeg_start_decompress(&c);
    *ow = (int)c.output_width; *oh = (int)c.output_height;
    row = (unsigned char *)malloc((size_t)c.output_width * c.output_components);
    *hash = 0xcbf29ce484222325ull;
    while (c.output_scanline < c.output_height) {
        JSAMPROW r = (JSAMPROW)row;
        jpeg_read_scanlines(&c, &r, 1);
        *hash = rc_hash_more(*hash, (const void *)row, (size_t)c.output_width * c.output_components);
    }
    jpeg_finish_decompress(&c);
    jpeg_destroy_decompress(&c);
    free((void *)row);
    return 1;
}

int RC_CALL rc_test(char *out, int cap)
{
    static const enc_opts encs[] = {
        { 90, 0, 0, 0, 420, 0, JDCT_ISLOW, 0, 0 },
        { 50, 0, 0, 1, 422, 0, JDCT_ISLOW, 0, 0 },
        { 75, 1, 0, 0, 444, 0, JDCT_ISLOW, 0, 0 },
        { 95, 0, 1, 0, 420, 0, JDCT_IFAST, 0, 2 },
        { 30, 1, 1, 0, 420, 0, JDCT_FLOAT, 0, 0 },
        { 85, 0, 0, 1, 420, 1, JDCT_ISLOW, 0, 0 },
        { 70, 0, 0, 0, 420, 0, JDCT_ISLOW, 20, 0 },
        { 100, 0, 0, 0, 444, 0, JDCT_ISLOW, 0, 0 },
    };
    static const dec_opts decs[] = {
        { JDCT_ISLOW, 1, 1, 1, 0, 0 },
        { JDCT_IFAST, 1, 0, 1, 0, 0 },
        { JDCT_FLOAT, 1, 1, 1, 0, 0 },
        { JDCT_ISLOW, 2, 1, 1, 0, 0 },
        { JDCT_ISLOW, 8, 1, 0, 0, 0 },
        { JDCT_ISLOW, 1, 1, 1, 1, 0 },
        { JDCT_ISLOW, 4, 1, 1, 0, 1 },
    };
    unsigned char *rgb = make_image(227, 173, 3, 1), *gray = make_image(227, 173, 1, 2);
    size_t i, j;
    char err[JMSG_LENGTH_MAX];
    RC_BEGIN(out, cap);
    rc_printf(o, "libjpeg-turbo, JPEG_LIB_VERSION %d\n", JPEG_LIB_VERSION);
    for (i = 0; i < sizeof encs / sizeof encs[0]; i++) {
        unsigned char *jpg = NULL;
        unsigned long size = 0;
        if (!encode(encs[i].gray ? gray : rgb, 227, 173, &encs[i], &jpg, &size, err)) { rc_printf(o, "enc %u: %s\n", (unsigned)i, err); continue; }
        rc_printf(o, "enc %u: %lu bytes " RC_HASH_FMT "\n", (unsigned)i, size, RC_HASH_ARG(rc_hash(jpg, size)));
        for (j = 0; j < sizeof decs / sizeof decs[0]; j++) {
            rc_u64 h = 0;
            int w = 0, hh = 0;
            if (decode(jpg, size, &decs[j], &h, &w, &hh, err))
                rc_printf(o, "  dec %u: %dx%d " RC_HASH_FMT "\n", (unsigned)j, w, hh, RC_HASH_ARG(h));
            else
                rc_printf(o, "  dec %u: error %s\n", (unsigned)j, err);
        }
        if (i == 0) {
            /* truncated, and with the entropy-coded data damaged */
            rc_u64 h = 0;
            int w = 0, hh = 0;
            unsigned char *bad = (unsigned char *)malloc(size);
            memcpy(bad, jpg, size);
            rc_printf(o, "  truncated: %s\n", decode(jpg, 300, &decs[0], &h, &w, &hh, err) ? "decoded" : err);
            memset(bad + 4, 0x55, 40);
            rc_printf(o, "  bad header: %s\n", decode(bad, size, &decs[0], &h, &w, &hh, err) ? "decoded" : err);
            free(bad);
        }
        free(jpg);
    }
    free(rgb);
    free(gray);
    RC_END();
}

int RC_CALL rc_bench_count(void) { return 2; }
const char *RC_CALL rc_bench_name(int i) { return i ? "libjpeg-turbo decompress" : "libjpeg-turbo compress (q85)"; }

/* The input image and its compressed form are made once, outside the
 * timed calls' work as far as possible: the first call of each size pays. */
static unsigned char *bench_img, *bench_jpg;
static unsigned long bench_size;
static int bench_w;

unsigned RC_CALL rc_bench(int i, int quick)
{
    enc_opts eo = { 85, 0, 0, 0, 420, 0, JDCT_ISLOW, 0, 0 };
    dec_opts dd = { JDCT_ISLOW, 1, 1, 1, 0, 0 };
    int w = quick ? 320 : 1600, h = quick ? 240 : 1200, ow, oh;
    char err[JMSG_LENGTH_MAX];
    rc_u64 hash = 0;
    if (bench_w != w) {
        free(bench_img); free(bench_jpg);
        bench_img = make_image(w, h, 3, 7);
        bench_jpg = NULL;
        encode(bench_img, w, h, &eo, &bench_jpg, &bench_size, err);
        bench_w = w;
    }
    if (i == 0) {
        unsigned char *jpg = NULL;
        unsigned long size = 0;
        unsigned r;
        encode(bench_img, w, h, &eo, &jpg, &size, err);
        r = (unsigned)rc_hash(jpg, size);
        free(jpg);
        return r;
    }
    decode(bench_jpg, bench_size, &dd, &hash, &ow, &oh, err);
    return (unsigned)hash;
}
