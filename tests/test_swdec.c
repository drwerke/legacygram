/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The CPU video path: sample tables of a whole MP4 file (tgl_mp4_movie_open), the H.264 decoder wrapper (tgl_swdec) and the limits
 * of each device. The clip is written here bit by bit, so every decoded pixel is known: High profile, three pictures sent verbatim
 * (I_PCM), two skipped B pictures between them (the decoder must average their neighbours and put them in order) and a skipped P
 * picture (a copy). Then truncated and damaged files, which must be refused or decoded without touching foreign memory. */
#include "tgl_common.h"
#include "tgl_mp4.h"
#include "tgl_swdec.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

typedef struct { uint8_t b[65536]; size_t n; int bit; } buf_t;

static void u(buf_t *x, int k, uint32_t v)
{
    while (k--) {
        if (!x->bit) x->b[x->n++] = 0;
        x->b[x->n - 1] |= (uint8_t)(((v >> k) & 1) << (7 - x->bit));
        x->bit = (x->bit + 1) & 7;
    }
}
static void ue(buf_t *x, uint32_t v) { int k = 0; while ((v + 1) >> (k + 1)) k++; u(x, k, 0); u(x, k + 1, v + 1); }
static void put8(buf_t *x, unsigned v) { x->b[x->n++] = (uint8_t)v; }
static void put16(buf_t *x, unsigned v) { put8(x, v >> 8); put8(x, v); }
static void put32(buf_t *x, uint32_t v) { put16(x, v >> 16); put16(x, v & 0xffff); }
static void putcc(buf_t *x, const char *c) { memcpy(x->b + x->n, c, 4); x->n += 4; }
static void zeros(buf_t *x, size_t k) { memset(x->b + x->n, 0, k); x->n += k; }
static size_t open_box(buf_t *x, const char *t) { size_t at = x->n; put32(x, 0); putcc(x, t); return at; }
static void close_box(buf_t *x, size_t at)
{
    uint32_t sz = (uint32_t)(x->n - at);
    x->b[at] = (uint8_t)(sz >> 24); x->b[at + 1] = (uint8_t)(sz >> 16); x->b[at + 2] = (uint8_t)(sz >> 8); x->b[at + 3] = (uint8_t)sz;
}

/* 40 x 32: three macroblocks wide with a crop of 8 on the right, two high */
enum { MBW = 3, MBH = 2, W = 40, H = 32, NPIC = 6, NAUDIO = 9 };

/* NAL unit: header byte and the payload with emulation prevention */
static size_t nal(uint8_t *out, int header, const buf_t *r)
{
    size_t i, n = 0;
    int zeros_seen = 0;
    out[n++] = (uint8_t)header;
    for (i = 0; i < r->n; i++) {
        if (zeros_seen >= 2 && r->b[i] <= 3) { out[n++] = 3; zeros_seen = 0; }
        zeros_seen = r->b[i] ? 0 : zeros_seen + 1;
        out[n++] = r->b[i];
    }
    return n;
}

static int sps_extra_bits;                                    /* bit depth above 8, for the refusal test */

static size_t make_sps(uint8_t *out)
{
    static buf_t x;
    memset(&x, 0, sizeof x);
    u(&x, 8, 100); u(&x, 8, 0); u(&x, 8, 30); ue(&x, 0);          /* High, level 3.0 */
    ue(&x, 1); ue(&x, (uint32_t)sps_extra_bits); ue(&x, (uint32_t)sps_extra_bits); u(&x, 1, 0); u(&x, 1, 0);   /* 4:2:0 */
    ue(&x, 0); ue(&x, 0); ue(&x, 4);                              /* frame_num 4 bits, picture order type 0 with 8 bits */
    ue(&x, 2); u(&x, 1, 0);
    ue(&x, MBW - 1); ue(&x, MBH - 1); u(&x, 1, 1); u(&x, 1, 1);
    u(&x, 1, 1); ue(&x, 0); ue(&x, (MBW * 16 - W) / 2); ue(&x, 0); ue(&x, 0);
    u(&x, 1, 1); u(&x, 8, 0); u(&x, 1, 1);                        /* VUI: nothing but the reordering limits */
    u(&x, 1, 1); ue(&x, 0); ue(&x, 0); ue(&x, 10); ue(&x, 10); ue(&x, 1); ue(&x, 3);
    u(&x, 1, 1);
    return nal(out, 0x67, &x);
}

static size_t make_pps(uint8_t *out)
{
    static buf_t x;
    memset(&x, 0, sizeof x);
    ue(&x, 0); ue(&x, 0); u(&x, 1, 0); u(&x, 1, 0); ue(&x, 0); ue(&x, 0); ue(&x, 0); u(&x, 3, 0);
    ue(&x, 0); ue(&x, 0); ue(&x, 0); u(&x, 1, 1); u(&x, 2, 0);
    u(&x, 1, 1);
    return nal(out, 0x68, &x);
}

/* the value of pixel (x, y) of plane p of the verbatim picture k; B's chroma differs too */
static uint8_t pix(int k, int p, int x, int y) { return (uint8_t)(16 + ((x * 3 + y * 5 + p * 40 + k * 61) % 200)); }

/* type: 'I' verbatim picture `k`, 'B' skipped two-sided, 'P' skipped copy. Returns the length prefixed sample. */
static size_t make_picture(uint8_t *out, int type, int idr, int frame_num, int poc, int k)
{
    static buf_t x;
    static uint8_t tmp[65536];
    int ref = type != 'B', mbx, mby, p, i, j;
    size_t n;
    memset(&x, 0, sizeof x);
    ue(&x, 0);
    ue(&x, type == 'I' ? 7 : type == 'P' ? 5 : 6);
    ue(&x, 0);
    u(&x, 4, (uint32_t)frame_num);
    if (idr) ue(&x, 0);
    u(&x, 8, (uint32_t)poc);
    if (type == 'B') u(&x, 1, 1);                                 /* spatial direct */
    if (type != 'I') { u(&x, 1, 0); u(&x, 1, 0); if (type == 'B') u(&x, 1, 0); }
    if (ref) { if (idr) u(&x, 2, 0); else u(&x, 1, 0); }
    ue(&x, 0);                                                    /* qp */
    ue(&x, 1);                                                    /* no deblocking: pixels stay verbatim */
    if (type != 'I') {
        ue(&x, MBW * MBH);                                        /* everything skipped */
    } else {
        for (mby = 0; mby < MBH; mby++)
            for (mbx = 0; mbx < MBW; mbx++) {
                ue(&x, 25);                                       /* I_PCM */
                while (x.bit) u(&x, 1, 0);
                for (p = 0; p < 3; p++) {
                    int s = p ? 8 : 16;
                    for (j = 0; j < s; j++)
                        for (i = 0; i < s; i++)
                            u(&x, 8, pix(k, p, mbx * s + i, mby * s + j));
                }
            }
    }
    u(&x, 1, 1);
    n = nal(tmp, idr ? 0x65 : ref ? 0x41 : 0x01, &x);
    out[0] = 0; out[1] = 0; out[2] = (uint8_t)(n >> 8); out[3] = (uint8_t)n;
    memcpy(out + 4, tmp, n);
    return n + 4;
}

/* decoding order: A, B-picture's right neighbour, the B, ... ; shown: A, AB, B, BC, C, C */
static const struct { char type; int idr, frame_num, poc, k, shown; } PICS[NPIC] = {
    { 'I', 1, 0, 0, 0, 0 }, { 'I', 0, 1, 4, 1, 2 }, { 'B', 0, 2, 2, 0, 1 }, { 'I', 0, 2, 8, 2, 4 }, { 'B', 0, 3, 6, 0, 3 },
    { 'P', 0, 3, 10, 2, 5 },
};

static size_t vsize[NPIC], voff[NPIC], aoff, avcc_at, avcc_len;

static void handler(buf_t *x, const char *h)
{
    size_t b = open_box(x, "hdlr"); put32(x, 0); put32(x, 0); putcc(x, h); zeros(x, 13); close_box(x, b);
}

static void build(buf_t *x)
{
    static uint8_t sample[NPIC][4096], sps[64], pps[64];
    size_t ftyp, mdat, moov, trak, mdia, minf, stbl, stsd, ent, box, avcc, i, nsps, npps;
    static const int ctts[NPIC] = { 1, 2, 0, 2, 0, 1 };
    memset(x, 0, sizeof *x);
    ftyp = open_box(x, "ftyp"); putcc(x, "isom"); put32(x, 0); close_box(x, ftyp);
    mdat = open_box(x, "mdat");
    for (i = 0; i < NPIC; i++) {
        vsize[i] = make_picture(sample[i], PICS[i].type, PICS[i].idr, PICS[i].frame_num, PICS[i].poc, PICS[i].k);
        voff[i] = x->n;
        memcpy(x->b + x->n, sample[i], vsize[i]); x->n += vsize[i];
    }
    aoff = x->n;
    for (i = 0; i < NAUDIO * 10; i++) put8(x, (unsigned)i);
    close_box(x, mdat);
    nsps = make_sps(sps); npps = make_pps(pps);
    moov = open_box(x, "moov");

    trak = open_box(x, "trak");
    box = open_box(x, "tkhd"); zeros(x, 40);                     /* matrix of a quarter turn clockwise */
    put32(x, 0); put32(x, 0x10000); put32(x, 0); put32(x, 0xffff0000u); put32(x, 0); put32(x, 0); put32(x, 0); put32(x, 0);
    put32(x, 0x40000000); put32(x, W << 16); put32(x, H << 16); close_box(x, box);
    mdia = open_box(x, "mdia");
    box = open_box(x, "mdhd"); put32(x, 0); put32(x, 0); put32(x, 0); put32(x, 30000); put32(x, NPIC * 1000); put32(x, 0); close_box(x, box);
    handler(x, "vide");
    minf = open_box(x, "minf"); stbl = open_box(x, "stbl");
    stsd = open_box(x, "stsd"); put32(x, 0); put32(x, 1);
    ent = open_box(x, "avc1"); zeros(x, 6); put16(x, 1); zeros(x, 16); put16(x, W); put16(x, H); zeros(x, 50);
    avcc = open_box(x, "avcC"); avcc_at = x->n;
    put8(x, 1); put8(x, 100); put8(x, 0); put8(x, 30); put8(x, 0xff); put8(x, 0xe1);
    put16(x, (unsigned)nsps); memcpy(x->b + x->n, sps, nsps); x->n += nsps;
    put8(x, 1); put16(x, (unsigned)npps); memcpy(x->b + x->n, pps, npps); x->n += npps;
    avcc_len = x->n - avcc_at;
    close_box(x, avcc); close_box(x, ent); close_box(x, stsd);
    box = open_box(x, "stts"); put32(x, 0); put32(x, 1); put32(x, NPIC); put32(x, 1000); close_box(x, box);
    box = open_box(x, "ctts"); put32(x, 0); put32(x, NPIC); for (i = 0; i < NPIC; i++) { put32(x, 1); put32(x, (uint32_t)ctts[i] * 1000); } close_box(x, box);
    box = open_box(x, "stss"); put32(x, 0); put32(x, 1); put32(x, 1); close_box(x, box);
    /* two pictures in each chunk */
    box = open_box(x, "stsc"); put32(x, 0); put32(x, 1); put32(x, 1); put32(x, 2); put32(x, 1); close_box(x, box);
    box = open_box(x, "stsz"); put32(x, 0); put32(x, 0); put32(x, NPIC); for (i = 0; i < NPIC; i++) put32(x, (uint32_t)vsize[i]); close_box(x, box);
    box = open_box(x, "stco"); put32(x, 0); put32(x, 3); for (i = 0; i < NPIC; i += 2) put32(x, (uint32_t)voff[i]); close_box(x, box);
    close_box(x, stbl); close_box(x, minf); close_box(x, mdia); close_box(x, trak);

    trak = open_box(x, "trak"); mdia = open_box(x, "mdia");
    box = open_box(x, "mdhd"); put32(x, 0); put32(x, 0); put32(x, 0); put32(x, 44100); put32(x, NAUDIO * 1024); put32(x, 0); close_box(x, box);
    handler(x, "soun");
    minf = open_box(x, "minf"); stbl = open_box(x, "stbl");
    stsd = open_box(x, "stsd"); put32(x, 0); put32(x, 1);
    ent = open_box(x, "mp4a"); zeros(x, 6); put16(x, 1); zeros(x, 8); put16(x, 1); put16(x, 16); zeros(x, 4); put32(x, 44100u << 16);
    box = open_box(x, "esds"); put32(x, 0);
    put8(x, 3); put8(x, 25); put16(x, 1); put8(x, 0);
    put8(x, 4); put8(x, 17); put8(x, 0x40); put8(x, 0x15); zeros(x, 11);
    put8(x, 5); put8(x, 2); put8(x, 0x12); put8(x, 0x08);        /* AAC LC, 44100 Hz, mono */
    put8(x, 6); put8(x, 1); put8(x, 2);
    close_box(x, box); close_box(x, ent); close_box(x, stsd);
    box = open_box(x, "stts"); put32(x, 0); put32(x, 1); put32(x, NAUDIO); put32(x, 1024); close_box(x, box);
    box = open_box(x, "stsc"); put32(x, 0); put32(x, 1); put32(x, 1); put32(x, NAUDIO); put32(x, 1); close_box(x, box);
    box = open_box(x, "stsz"); put32(x, 0); put32(x, 10); put32(x, NAUDIO); close_box(x, box);
    box = open_box(x, "co64"); put32(x, 0); put32(x, 1); put32(x, 0); put32(x, (uint32_t)aoff); close_box(x, box);
    close_box(x, stbl); close_box(x, minf); close_box(x, mdia); close_box(x, trak);
    close_box(x, moov);
}

/* what picture `shown` must look like */
static uint8_t expect(int shown, int p, int x, int y)
{
    static const int left[6] = { 0, 0, 1, 1, 2, 2 }, right[6] = { 0, 1, 1, 2, 2, 2 };
    return (uint8_t)((pix(left[shown], p, x, y) + pix(right[shown], p, x, y) + 1) >> 1);
}

static void check_picture(const tgl_swframe *f, int shown)
{
    int p, x, y;
    CHECK(f->width == W && f->height == H);
    for (p = 0; p < 3; p++)
        for (y = 0; y < (p ? H / 2 : H); y++)
            for (x = 0; x < (p ? W / 2 : W); x++)
                CHECK(f->plane[p][y * f->stride[p] + x] == expect(shown, p, x, y));
}

/* Decodes the movie; returns the pictures that came out, checking them when `shown` lists what they must be. */
static int decode(const uint8_t *file, const tgl_mp4_movie *m, int pace, const int *shown, int nshown)
{
    tgl_swdec *d = tgl_swdec_open(m->avcc, m->navcc, 1200);
    tgl_swframe *f = tgl_swframe_new();
    int i, got = 0, r;
    int64_t last = -1;
    CHECK(f);
    if (!d) { tgl_swframe_free(f); return -1; }
    for (i = 0; i <= m->nv; i++) {
        if (i < m->nv) (void)tgl_swdec_send(d, file + m->v[i].off, m->v[i].size, m->v[i].pts_ms, pace);
        else (void)tgl_swdec_send(d, NULL, 0, 0, pace);
        while ((r = tgl_swdec_receive(d, f)) == 1) {
            if (shown) {
                CHECK(got < nshown);
                CHECK(f->pts > last);
                last = f->pts;
                check_picture(f, shown[got]);
            }
            got++;
        }
    }
    tgl_swdec_flush(d);
    tgl_swframe_free(f);
    tgl_swdec_close(d);
    return got;
}

static void test_clip(void)
{
    static buf_t x;
    static const int all[6] = { 0, 1, 2, 3, 4, 5 }, refs[4] = { 0, 2, 4, 5 };
    static const int pts[NPIC] = { 0, 66, 33, 133, 100, 166 };
    tgl_mp4_info info;
    tgl_mp4_movie m;
    int i;
    build(&x);
    CHECK(tgl_mp4_probe(x.b, x.n, &info) == TGL_OK);
    CHECK(info.avc_profile == 100 && info.width == W && info.height == H);
    CHECK(tgl_mp4_movie_open(x.b, x.n, &m) == TGL_OK);
    CHECK(m.nv == NPIC && m.na == NAUDIO && m.width == W && m.height == H && m.rotation == 90);
    CHECK(m.navcc == avcc_len && m.avcc == x.b + avcc_at);
    CHECK(m.audio_rate == 44100 && m.audio_channels == 1 && m.esds && m.nesds > 20 && m.esds[0] == 3);
    for (i = 0; i < NPIC; i++)
        CHECK(m.v[i].off == voff[i] && m.v[i].size == vsize[i] && m.v[i].pts_ms == pts[i] && m.v[i].key == (i == 0));
    for (i = 0; i < NAUDIO; i++) CHECK(m.a[i].off == aoff + (size_t)i * 10 && m.a[i].size == 10);
    CHECK(m.a[1].pts_ms == 23 && m.duration_ms >= 199 && m.duration_ms <= 210);
    CHECK(tgl_mp4_key_before(&m, 0) == 0 && tgl_mp4_key_before(&m, 100000) == 0);
    CHECK(tgl_mp4_audio_at(&m, 0) == 0 && tgl_mp4_audio_at(&m, 30) == 1 && tgl_mp4_audio_at(&m, 100000) == NAUDIO);
    CHECK(tgl_soft_movie_ok(&info, &m, TGL_VDEV_3GS));
    CHECK(decode(x.b, &m, TGL_PACE_ALL, all, 6) == 6);
    CHECK(decode(x.b, &m, TGL_PACE_NONREF, refs, 4) == 4);        /* the two B pictures are left out, the rest is exact */
    CHECK(decode(x.b, &m, TGL_PACE_NOFILTER, refs, 4) == 4);
    tgl_mp4_movie_free(&m);
}

static unsigned long long rng = 0x2545f4914f6cdd1dULL;
static unsigned rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (unsigned)(rng >> 16); }

/* Every input lives in a block of its exact size, so that AddressSanitizer sees a read past its end. */
static void run(const uint8_t *p, size_t n)
{
    uint8_t *c = malloc(n ? n : 1);
    tgl_mp4_movie m;
    CHECK(c);
    memcpy(c, p, n);
    if (tgl_mp4_movie_open(c, n, &m) == TGL_OK) {
        (void)decode(c, &m, (int)(rnd() % 3), NULL, 0);
        (void)tgl_mp4_key_before(&m, 100);
        (void)tgl_mp4_audio_at(&m, 100);
        tgl_mp4_movie_free(&m);
    }
    free(c);
}

static void test_hostile(void)
{
    static buf_t x, y;
    size_t n, moov;
    int i, k;
    build(&x);
    for (n = 0; n < x.n; n += 3) run(x.b, n);
    for (moov = 0; moov + 4 < x.n && memcmp(x.b + moov, "moov", 4); moov++) {}
    for (i = 0; i < 3000; i++) {
        memcpy(&y, &x, sizeof x);
        for (k = 1 + (int)(rnd() % 6); k > 0; k--) {
            size_t at = i & 1 ? rnd() % x.n : moov + rnd() % (x.n - moov);
            if (rnd() & 1) y.b[at] ^= (uint8_t)(1u << (rnd() % 8));
            else y.b[at] = (uint8_t)(rnd() % 3 ? 0xff : 0);
        }
        run(y.b, y.n);
    }
    /* damaged coded pictures alone */
    for (i = 0; i < 1500; i++) {
        memcpy(&y, &x, sizeof x);
        for (k = 1 + (int)(rnd() % 8); k > 0; k--) y.b[voff[0] + rnd() % (aoff - voff[0])] ^= (uint8_t)rnd();
        run(y.b, y.n);
    }
    /* a picture larger than the cap is refused by the decoder */
    {
        tgl_mp4_movie m;
        tgl_swframe *f = tgl_swframe_new();
        tgl_swdec *d;
        CHECK(tgl_mp4_movie_open(x.b, x.n, &m) == TGL_OK);
        CHECK(!tgl_swdec_open(m.avcc, 3, 1200) && !tgl_swdec_open(NULL, 100, 1200) && !tgl_swdec_open(m.avcc, m.navcc, 0));
        d = tgl_swdec_open(m.avcc, m.navcc, 1);
        if (d) {
            static const uint8_t junk[5] = { 0, 0, 0, 1, 0x65 };
            (void)tgl_swdec_send(d, junk, sizeof junk, 0, 0);
            (void)tgl_swdec_receive(d, f);
            tgl_swdec_close(d);
        }
        tgl_swframe_free(f);
        tgl_mp4_movie_free(&m);
    }
}

/* Pictures of more than 8 bits are not built into the decoder: refused, never decoded. */
static void test_deep(void)
{
    static buf_t x;
    for (sps_extra_bits = 1; sps_extra_bits <= 6; sps_extra_bits++) {
        tgl_mp4_movie m;
        build(&x);
        CHECK(tgl_mp4_movie_open(x.b, x.n, &m) == TGL_OK);
        CHECK(decode(x.b, &m, TGL_PACE_ALL, NULL, 0) <= 0);
        tgl_mp4_movie_free(&m);
    }
    sps_extra_bits = 0;
}

static int ok(tgl_vdev dev, int w, int h, int profile, int fps, int kbps)
{
    tgl_mp4_info i;
    memset(&i, 0, sizeof i);
    i.has_moov = i.has_video = i.has_avcc = 1;
    i.video_codec = TGL_MP4_FOURCC('a', 'v', 'c', '1');
    i.avc_profile = profile; i.width = w; i.height = h;
    return tgl_soft_ok(&i, dev, fps * 100, kbps);
}

static void test_limits(void)
{
    CHECK(ok(TGL_VDEV_3GS, 400, 400, 100, 30, 1000));             /* the round video */
    CHECK(ok(TGL_VDEV_3GS, 384, 384, 77, 30, 0));
    CHECK(ok(TGL_VDEV_3GS, 640, 480, 100, 15, 1500));
    CHECK(!ok(TGL_VDEV_3GS, 640, 480, 100, 30, 1500));
    CHECK(!ok(TGL_VDEV_3GS, 1280, 720, 100, 24, 2000));
    CHECK(!ok(TGL_VDEV_3GS, 400, 400, 110, 30, 1000));            /* 10 bit */
    CHECK(!ok(TGL_VDEV_3GS, 400, 400, 100, 60, 1000));
    CHECK(!ok(TGL_VDEV_3GS, 400, 400, 100, 30, 4000));
    CHECK(ok(TGL_VDEV_3GS, 400, 400, 100, 0, 1000));              /* unknown rate: 30 */
    CHECK(ok(TGL_VDEV_A4, 640, 480, 100, 25, 2000) && !ok(TGL_VDEV_A4, 1280, 720, 100, 30, 2000));
    CHECK(ok(TGL_VDEV_A5, 854, 480, 100, 30, 3000) && !ok(TGL_VDEV_A5, 1920, 1080, 100, 24, 3000));
    {
        tgl_mp4_info i;
        memset(&i, 0, sizeof i);
        i.has_moov = i.has_video = 1;
        i.video_codec = TGL_MP4_FOURCC('h', 'v', 'c', '1'); i.width = i.height = 400;
        CHECK(!tgl_soft_ok(&i, TGL_VDEV_A5, 3000, 100));
    }
    CHECK(tgl_soft_pace(0, TGL_PACE_NOFILTER) == TGL_PACE_ALL);
    CHECK(tgl_soft_pace(50, TGL_PACE_ALL) == TGL_PACE_ALL && tgl_soft_pace(50, TGL_PACE_NONREF) == TGL_PACE_NONREF);
    CHECK(tgl_soft_pace(100, TGL_PACE_ALL) == TGL_PACE_NONREF && tgl_soft_pace(100, TGL_PACE_NOFILTER) == TGL_PACE_NOFILTER);
    CHECK(tgl_soft_pace(300, TGL_PACE_ALL) == TGL_PACE_NOFILTER);
}

int main(void)
{
    test_clip();
    test_hostile();
    test_deep();
    test_limits();
    printf("swdec: all tests passed\n");
    return 0;
}
