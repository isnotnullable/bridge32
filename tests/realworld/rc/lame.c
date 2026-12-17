/*
 * LAME: MP3 encoding at constant and variable bit rates, mono and stereo,
 * several sample rates, then decoding with LAME's own decoder (hip).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "rc.h"
#include <math.h>
#include "lame.h"

static short *make_pcm(long frames, int channels, int rate)
{
    short *pcm = (short *)malloc(sizeof(short) * (size_t)frames * channels);
    long i;
    int c;
    unsigned s = 99;
    for (i = 0; i < frames; i++)
        for (c = 0; c < channels; c++) {
            double t = (double)i / rate;
            double v = 0.35 * sin(2 * 3.14159265358979 * (330.0 + 55.0 * c) * t)
                     + 0.25 * sin(2 * 3.14159265358979 * 2500.0 * t * (1.0 + t))
                     + 0.08 * (((int)(rc_rand(&s) & 0xFFFF)) - 32768) / 32768.0;
            if ((i / (rate / 5)) % 5 == 4) v = 0.0;          /* digital silence */
            pcm[i * channels + c] = (short)(v * 32000.0);
        }
    return pcm;
}

typedef struct { int ch, rate, vbr, brate, quality, vbr_q; } enc_opts;

static void encode(const enc_opts *e, const short *pcm, long frames, rc_buf *out)
{
    lame_global_flags *g = lame_init();
    unsigned char *mp3 = (unsigned char *)malloc(1 << 16);
    long at = 0;
    int n;
    lame_set_num_channels(g, e->ch);
    lame_set_in_samplerate(g, e->rate);
    lame_set_mode(g, e->ch == 1 ? MONO : JOINT_STEREO);
    lame_set_quality(g, e->quality);
    if (e->vbr) { lame_set_VBR(g, vbr_default); lame_set_VBR_q(g, e->vbr_q); }
    else lame_set_brate(g, e->brate);
    lame_set_bWriteVbrTag(g, 0);
    id3tag_init(g);
    id3tag_set_title(g, "bridge32 rc");
    lame_init_params(g);
    while (at < frames) {
        long k = frames - at < 4096 ? frames - at : 4096;
        if (e->ch == 2) n = lame_encode_buffer_interleaved(g, (short *)(pcm + at * 2), (int)k, mp3, 1 << 16);
        else n = lame_encode_buffer(g, pcm + at, pcm + at, (int)k, mp3, 1 << 16);
        if (n > 0) rc_buf_put(out, mp3, (size_t)n);
        at += k;
    }
    n = lame_encode_flush(g, mp3, 1 << 16);
    if (n > 0) rc_buf_put(out, mp3, (size_t)n);
    lame_close(g);
    free(mp3);
}

static long decode(const rc_buf *b, rc_u64 *hash, int *rate, int *ch)
{
    hip_t hip = hip_decode_init();
    short *l = (short *)malloc(sizeof(short) * 1152 * 64), *r = (short *)malloc(sizeof(short) * 1152 * 64);
    size_t at = 0;
    long total = 0;
    mp3data_struct md;
    memset(&md, 0, sizeof md);
    *hash = 0xcbf29ce484222325ull;
    while (at < b->n) {
        size_t k = b->n - at < 1000 ? b->n - at : 1000;
        int n = hip_decode_headers(hip, b->p + at, k, l, r, &md);
        while (n > 0) {
            *hash = rc_hash_more(*hash, l, sizeof(short) * (size_t)n);
            if (md.stereo == 2) *hash = rc_hash_more(*hash, r, sizeof(short) * (size_t)n);
            total += n;
            n = hip_decode_headers(hip, b->p, 0, l, r, &md);
        }
        at += k;
    }
    *rate = md.samplerate;
    *ch = md.stereo;
    hip_decode_exit(hip);
    free(l);
    free(r);
    return total;
}

int RC_CALL rc_test(char *out, int cap)
{
    static const enc_opts encs[] = {
        { 2, 44100, 0, 128, 5, 0 },
        { 2, 44100, 1, 0, 2, 2 },
        { 1, 22050, 0, 48, 7, 0 },
        { 2, 32000, 1, 0, 5, 6 },
        { 1, 8000, 0, 16, 5, 0 },
        { 2, 48000, 0, 320, 0, 0 },
    };
    size_t i;
    RC_BEGIN(out, cap);
    rc_printf(o, "LAME %s\n", get_lame_version());
    for (i = 0; i < sizeof encs / sizeof encs[0]; i++) {
        long frames = encs[i].rate * 3 / 2, n;
        short *pcm = make_pcm(frames, encs[i].ch, encs[i].rate);
        rc_buf b = { 0, 0, 0 };
        rc_u64 h;
        int rate = 0, ch = 0;
        encode(&encs[i], pcm, frames, &b);
        rc_printf(o, "enc %u: %u bytes " RC_HASH_FMT "\n", (unsigned)i, (unsigned)b.n, RC_HASH_ARG(rc_hash(b.p, b.n)));
        n = decode(&b, &h, &rate, &ch);
        rc_printf(o, "  decoded %ld samples, %d Hz, %d ch " RC_HASH_FMT "\n", n, rate, ch, RC_HASH_ARG(h));
        free(b.p);
        free(pcm);
    }
    RC_END();
}

int RC_CALL rc_bench_count(void) { return 2; }
const char *RC_CALL rc_bench_name(int i) { return i ? "LAME decode (hip)" : "LAME encode (128k stereo)"; }

static short *bench_pcm;
static rc_buf bench_mp3;
static int bench_q = -1;

unsigned RC_CALL rc_bench(int i, int quick)
{
    enc_opts e = { 2, 44100, 0, 128, 5, 0 };
    long frames = quick ? 44100 : 44100 * 10;
    rc_u64 h;
    int rate, ch;
    if (bench_q != quick) {
        free(bench_pcm); free(bench_mp3.p);
        memset(&bench_mp3, 0, sizeof bench_mp3);
        bench_pcm = make_pcm(frames, 2, 44100);
        encode(&e, bench_pcm, frames, &bench_mp3);
        bench_q = quick;
    }
    if (i == 0) {
        rc_buf b = { 0, 0, 0 };
        unsigned r;
        encode(&e, bench_pcm, frames, &b);
        r = (unsigned)rc_hash(b.p, b.n);
        free(b.p);
        return r;
    }
    decode(&bench_mp3, &h, &rate, &ch);
    return (unsigned)h;
}
