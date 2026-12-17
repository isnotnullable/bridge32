/*
 * libvorbis and libogg: encoding a synthetic signal at several qualities
 * and channel counts, then decoding it with vorbisfile from memory,
 * seeking included.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "rc.h"
#include <math.h>
#include "vorbis/vorbisenc.h"
#include "vorbis/vorbisfile.h"

static float sample(long i, int ch, int rate)
{
    double t = (double)i / rate;
    double v = 0.4 * sin(2 * 3.14159265358979 * (220.0 + 110.0 * ch) * t)
             + 0.2 * sin(2 * 3.14159265358979 * 1375.0 * t * (1.0 + 0.3 * t))
             + 0.1 * ((i * 7919 + ch * 104729) % 2001 - 1000) / 1000.0;
    if ((i / (rate / 8)) % 4 == 3) v *= 0.05;    /* quiet passages */
    return (float)v;
}

static void encode(rc_buf *out, int channels, int rate, long frames, float q, long bitrate)
{
    vorbis_info vi;
    vorbis_comment vc;
    vorbis_dsp_state vd;
    vorbis_block vb;
    ogg_stream_state os;
    ogg_page og;
    ogg_packet op, hc, hcc;
    long at = 0;
    int eos = 0, k;
    vorbis_info_init(&vi);
    if (bitrate) vorbis_encode_init(&vi, channels, rate, -1, bitrate, -1);
    else vorbis_encode_init_vbr(&vi, channels, rate, q);
    vorbis_comment_init(&vc);
    vorbis_comment_add_tag(&vc, "ENCODER", "bridge32 rc");
    vorbis_analysis_init(&vd, &vi);
    vorbis_block_init(&vd, &vb);
    ogg_stream_init(&os, 12345);
    vorbis_analysis_headerout(&vd, &vc, &op, &hc, &hcc);
    ogg_stream_packetin(&os, &op);
    ogg_stream_packetin(&os, &hc);
    ogg_stream_packetin(&os, &hcc);
    while (ogg_stream_flush(&os, &og)) { rc_buf_put(out, og.header, (size_t)og.header_len); rc_buf_put(out, og.body, (size_t)og.body_len); }
    while (!eos) {
        long n = frames - at < 1024 ? frames - at : 1024, i;
        if (n <= 0) vorbis_analysis_wrote(&vd, 0);
        else {
            float **buf = vorbis_analysis_buffer(&vd, (int)n);
            for (i = 0; i < n; i++) for (k = 0; k < channels; k++) buf[k][i] = sample(at + i, k, rate);
            vorbis_analysis_wrote(&vd, (int)n);
            at += n;
        }
        while (vorbis_analysis_blockout(&vd, &vb) == 1) {
            vorbis_analysis(&vb, NULL);
            vorbis_bitrate_addblock(&vb);
            while (vorbis_bitrate_flushpacket(&vd, &op)) {
                ogg_stream_packetin(&os, &op);
                while (!eos && ogg_stream_pageout(&os, &og)) {
                    rc_buf_put(out, og.header, (size_t)og.header_len);
                    rc_buf_put(out, og.body, (size_t)og.body_len);
                    if (ogg_page_eos(&og)) eos = 1;
                }
            }
        }
    }
    ogg_stream_clear(&os);
    vorbis_block_clear(&vb);
    vorbis_dsp_clear(&vd);
    vorbis_comment_clear(&vc);
    vorbis_info_clear(&vi);
}

typedef struct { const unsigned char *p; size_t n, at; } mem_src;
static size_t m_read(void *ptr, size_t size, size_t nmemb, void *src)
{
    mem_src *m = (mem_src *)src;
    size_t want = size * nmemb, left = m->n - m->at;
    if (want > left) want = left;
    memcpy(ptr, m->p + m->at, want);
    m->at += want;
    return size ? want / size : 0;
}
static int m_seek(void *src, ogg_int64_t off, int whence)
{
    mem_src *m = (mem_src *)src;
    ogg_int64_t to = whence == SEEK_SET ? off : whence == SEEK_CUR ? (ogg_int64_t)m->at + off : (ogg_int64_t)m->n + off;
    if (to < 0 || to > (ogg_int64_t)m->n) return -1;
    m->at = (size_t)to;
    return 0;
}
static long m_tell(void *src) { return (long)((mem_src *)src)->at; }

/* decodes the whole stream as 16-bit PCM; seeks when asked */
static int decode(rc_out *o, const rc_buf *b, int seek, rc_u64 *hash, long *samples)
{
    OggVorbis_File vf;
    ov_callbacks cb;
    mem_src m;
    char pcm[4096];
    int sec = 0;
    long n;
    m.p = b->p; m.n = b->n; m.at = 0;
    cb.read_func = m_read; cb.seek_func = m_seek; cb.close_func = NULL; cb.tell_func = m_tell;
    if (ov_open_callbacks(&m, &vf, NULL, 0, cb) < 0) { if (o) rc_printf(o, "  ov_open failed\n"); return 0; }
    if (o) {
        vorbis_info *vi = ov_info(&vf, -1);
        vorbis_comment *vc = ov_comment(&vf, -1);
        rc_printf(o, "  %d ch %ld Hz, nominal %ld, %lld samples, %.4f s, comments %d (%s)\n", vi->channels, vi->rate, vi->bitrate_nominal,
                  (long long)ov_pcm_total(&vf, -1), ov_time_total(&vf, -1), vc->comments, vc->comments ? vc->user_comments[0] : "");
    }
    *hash = 0xcbf29ce484222325ull;
    *samples = 0;
    if (seek) {
        int r1 = ov_pcm_seek(&vf, 12345), r2;
        long got = ov_read(&vf, pcm, 512, 0, 2, 1, &sec);
        if (got > 0) *hash = rc_hash_more(*hash, pcm, (size_t)got);
        r2 = ov_time_seek(&vf, 0.25);
        if (o) rc_printf(o, "  seek %d %d, at %lld\n", r1, r2, (long long)ov_pcm_tell(&vf));
    }
    while ((n = ov_read(&vf, pcm, sizeof pcm, 0, 2, 1, &sec)) > 0) {
        *hash = rc_hash_more(*hash, pcm, (size_t)n);
        *samples += n / 2;
    }
    ov_clear(&vf);
    return n == 0;
}

int RC_CALL rc_test(char *out, int cap)
{
    static const struct { int ch, rate; long frames; float q; long br; } cases[] = {
        { 1, 22050, 22050, 0.1f, 0 },
        { 2, 44100, 66150, 0.4f, 0 },
        { 2, 44100, 44100, 0.9f, 0 },
        { 2, 48000, 30000, 0, 96000 },
        { 6, 48000, 12000, 0.3f, 0 },
    };
    size_t i;
    RC_BEGIN(out, cap);
    rc_printf(o, "%s\n", vorbis_version_string());
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        rc_buf b = { 0, 0, 0 };
        rc_u64 h;
        long n;
        encode(&b, cases[i].ch, cases[i].rate, cases[i].frames, cases[i].q, cases[i].br);
        rc_printf(o, "enc %u: %u bytes " RC_HASH_FMT "\n", (unsigned)i, (unsigned)b.n, RC_HASH_ARG(rc_hash(b.p, b.n)));
        if (decode(o, &b, 0, &h, &n)) rc_printf(o, "  decoded %ld samples " RC_HASH_FMT "\n", n, RC_HASH_ARG(h));
        if (i == 1 && decode(o, &b, 1, &h, &n)) rc_printf(o, "  after seeking %ld samples " RC_HASH_FMT "\n", n, RC_HASH_ARG(h));
        if (i == 1) {
            b.n = b.n * 2 / 3;   /* cut short */
            if (decode(NULL, &b, 0, &h, &n)) rc_printf(o, "  cut short: %ld samples " RC_HASH_FMT "\n", n, RC_HASH_ARG(h));
            else rc_printf(o, "  cut short: failed\n");
        }
        free(b.p);
    }
    RC_END();
}

int RC_CALL rc_bench_count(void) { return 2; }
const char *RC_CALL rc_bench_name(int i) { return i ? "Vorbis decode" : "Vorbis encode (q0.4, stereo)"; }

static rc_buf bench_ogg;
static int bench_q = -1;

unsigned RC_CALL rc_bench(int i, int quick)
{
    long frames = quick ? 44100 : 44100 * 10, n;
    rc_u64 h;
    if (bench_q != quick) {
        free(bench_ogg.p);
        memset(&bench_ogg, 0, sizeof bench_ogg);
        encode(&bench_ogg, 2, 44100, frames, 0.4f, 0);
        bench_q = quick;
    }
    if (i == 0) {
        rc_buf b = { 0, 0, 0 };
        unsigned r;
        encode(&b, 2, 44100, frames, 0.4f, 0);
        r = (unsigned)rc_hash(b.p, b.n);
        free(b.p);
        return r;
    }
    decode(NULL, &bench_ogg, 0, &h, &n);
    return (unsigned)h;
}
