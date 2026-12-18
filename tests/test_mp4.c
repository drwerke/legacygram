/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Tests for the MP4 box reader and the device policy: a hand-built file, the profile / size rules of the three device classes,
 * and hostile input (truncation at every length, random byte flips, sizes that overflow, deep nesting, box floods). */
#include "tgl_mp4.h"
#include "tgl_common.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

typedef struct { uint8_t b[4096]; size_t n; } buf_t;

static void put32(buf_t *x, uint32_t v) { x->b[x->n++] = (uint8_t)(v >> 24); x->b[x->n++] = (uint8_t)(v >> 16); x->b[x->n++] = (uint8_t)(v >> 8); x->b[x->n++] = (uint8_t)v; }
static void put16(buf_t *x, unsigned v) { x->b[x->n++] = (uint8_t)(v >> 8); x->b[x->n++] = (uint8_t)v; }
static void putcc(buf_t *x, const char *c) { memcpy(x->b + x->n, c, 4); x->n += 4; }
static void zeros(buf_t *x, size_t k) { memset(x->b + x->n, 0, k); x->n += k; }
/* opens a box, returns the position of its size field */
static size_t open_box(buf_t *x, const char *t) { size_t at = x->n; put32(x, 0); putcc(x, t); return at; }
static void close_box(buf_t *x, size_t at) { uint32_t sz = (uint32_t)(x->n - at); x->b[at] = (uint8_t)(sz >> 24); x->b[at + 1] = (uint8_t)(sz >> 16); x->b[at + 2] = (uint8_t)(sz >> 8); x->b[at + 3] = (uint8_t)sz; }

/* A small but complete layout: ftyp, mdat (junk), moov{mvhd, trak{mdia{hdlr vide, minf{stbl{stsd{avc1{avcC}}}}}}, trak{audio}}. */
static void build(buf_t *x, const char *codec, int profile, int level, int w, int h, int moov_first, int with_audio)
{
    size_t ftyp, mdat, moov, mvhd, trak, mdia, hdlr, minf, stbl, stsd, ent, avcc;
    int pass;
    memset(x, 0, sizeof *x);
    ftyp = open_box(x, "ftyp"); putcc(x, "isom"); put32(x, 0); putcc(x, "isom"); putcc(x, "avc1"); close_box(x, ftyp);
    for (pass = 0; pass < 2; pass++) {
        if ((pass == 0) == (moov_first != 0)) {
            moov = open_box(x, "moov");
            mvhd = open_box(x, "mvhd"); put32(x, 0); put32(x, 0); put32(x, 0); put32(x, 1000); put32(x, 12500); zeros(x, 80); close_box(x, mvhd);
            trak = open_box(x, "trak");
            mdia = open_box(x, "mdia");
            hdlr = open_box(x, "hdlr"); put32(x, 0); put32(x, 0); putcc(x, "vide"); zeros(x, 12); close_box(x, hdlr);
            minf = open_box(x, "minf"); stbl = open_box(x, "stbl");
            stsd = open_box(x, "stsd"); put32(x, 0); put32(x, 1);
            ent = open_box(x, codec); zeros(x, 6); put16(x, 1); zeros(x, 16); put16(x, (unsigned)w); put16(x, (unsigned)h); zeros(x, 50);
            avcc = open_box(x, "avcC"); x->b[x->n++] = 1; x->b[x->n++] = (uint8_t)profile; x->b[x->n++] = 0xc0; x->b[x->n++] = (uint8_t)level; zeros(x, 6); close_box(x, avcc);
            close_box(x, ent); close_box(x, stsd); close_box(x, stbl); close_box(x, minf); close_box(x, mdia); close_box(x, trak);
            if (with_audio) {
                trak = open_box(x, "trak"); mdia = open_box(x, "mdia");
                hdlr = open_box(x, "hdlr"); put32(x, 0); put32(x, 0); putcc(x, "soun"); zeros(x, 12); close_box(x, hdlr);
                minf = open_box(x, "minf"); stbl = open_box(x, "stbl"); stsd = open_box(x, "stsd"); put32(x, 0); put32(x, 1);
                ent = open_box(x, "mp4a"); zeros(x, 28); close_box(x, ent);
                close_box(x, stsd); close_box(x, stbl); close_box(x, minf); close_box(x, mdia); close_box(x, trak);
            }
            close_box(x, moov);
        } else {
            mdat = open_box(x, "mdat"); zeros(x, 300); close_box(x, mdat);
        }
    }
}

static unsigned long long rng = 0x9e3779b97f4a7c15ULL;
static unsigned rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (unsigned)(rng >> 16); }

static void unit(void)
{
    buf_t x;
    tgl_mp4_info i;
    int moov_first;
    for (moov_first = 0; moov_first < 2; moov_first++) {        /* moov before or after mdat (not "faststart") */
        build(&x, "avc1", 66, 30, 640, 480, moov_first, 1);
        CHECK(tgl_mp4_probe(x.b, x.n, &i) == TGL_OK);
        CHECK(i.has_ftyp && i.has_moov && i.has_video && i.has_audio && i.has_avcc);
        CHECK(i.video_codec == TGL_MP4_FOURCC('a', 'v', 'c', '1') && i.audio_codec == TGL_MP4_FOURCC('m', 'p', '4', 'a'));
        CHECK(i.width == 640 && i.height == 480 && i.avc_profile == 66 && i.avc_level == 30 && i.duration_ms == 12500);
    }
    /* the policy of the three device classes */
    build(&x, "avc1", 66, 30, 640, 480, 1, 1); tgl_mp4_probe(x.b, x.n, &i);
    CHECK(tgl_video_can_play(&i, TGL_VDEV_3GS) == TGL_VPLAY_OK && tgl_video_can_play(&i, TGL_VDEV_A4) == TGL_VPLAY_OK &&
          tgl_video_can_play(&i, TGL_VDEV_A5) == TGL_VPLAY_OK);
    build(&x, "avc1", 66, 30, 480, 640, 1, 1); tgl_mp4_probe(x.b, x.n, &i);             /* portrait */
    CHECK(tgl_video_can_play(&i, TGL_VDEV_3GS) == TGL_VPLAY_OK);
    build(&x, "avc1", 66, 30, 640, 640, 1, 1); tgl_mp4_probe(x.b, x.n, &i);             /* more pixels than 640x480 */
    CHECK(tgl_video_can_play(&i, TGL_VDEV_3GS) == TGL_VPLAY_SIZE && tgl_video_can_play(&i, TGL_VDEV_A4) == TGL_VPLAY_OK);
    build(&x, "avc1", 77, 30, 480, 360, 1, 1); tgl_mp4_probe(x.b, x.n, &i);             /* Main: not on a 3GS */
    CHECK(tgl_video_can_play(&i, TGL_VDEV_3GS) == TGL_VPLAY_PROFILE && tgl_video_can_play(&i, TGL_VDEV_A4) == TGL_VPLAY_OK);
    build(&x, "avc1", 100, 31, 1280, 720, 1, 1); tgl_mp4_probe(x.b, x.n, &i);           /* High: only A5 and later */
    CHECK(tgl_video_can_play(&i, TGL_VDEV_A4) == TGL_VPLAY_PROFILE && tgl_video_can_play(&i, TGL_VDEV_A5) == TGL_VPLAY_OK);
    build(&x, "avc1", 77, 40, 1280, 720, 1, 1); tgl_mp4_probe(x.b, x.n, &i);
    CHECK(tgl_video_can_play(&i, TGL_VDEV_A4) == TGL_VPLAY_LEVEL && tgl_video_can_play(&i, TGL_VDEV_A5) == TGL_VPLAY_OK);
    build(&x, "avc1", 100, 41, 1920, 1080, 1, 1); tgl_mp4_probe(x.b, x.n, &i);
    CHECK(tgl_video_can_play(&i, TGL_VDEV_A5) == TGL_VPLAY_OK);
    build(&x, "avc1", 100, 41, 3840, 2160, 1, 1); tgl_mp4_probe(x.b, x.n, &i);
    CHECK(tgl_video_can_play(&i, TGL_VDEV_A5) == TGL_VPLAY_SIZE);
    build(&x, "hvc1", 66, 30, 640, 480, 1, 1); CHECK(tgl_mp4_probe(x.b, x.n, &i) == TGL_OK);   /* HEVC: parsed, never played */
    CHECK(tgl_video_can_play(&i, TGL_VDEV_A5) == TGL_VPLAY_CODEC);
    CHECK(tgl_video_size_ok(1920, 1080, TGL_VDEV_3GS) == TGL_VPLAY_SIZE && tgl_video_size_ok(0, 0, TGL_VDEV_3GS) == TGL_VPLAY_OK &&
          tgl_video_size_ok(640, 480, TGL_VDEV_3GS) == TGL_VPLAY_OK && tgl_video_size_ok(1280, 720, TGL_VDEV_A4) == TGL_VPLAY_OK);
    CHECK(tgl_video_can_play(NULL, TGL_VDEV_A5) == TGL_VPLAY_NOT_MP4);
    /* not an MP4 at all */
    CHECK(tgl_mp4_probe((const uint8_t *)"GIF89a not a video at all, just text", 36, &i) == TGL_ERR_PROTO);
    CHECK(tgl_mp4_probe(NULL, 0, &i) == TGL_ERR_PROTO && tgl_mp4_probe(x.b, 3, &i) == TGL_ERR_PROTO);
}

static void hostile(void)
{
    buf_t x, y;
    tgl_mp4_info i;
    size_t n, k;
    unsigned it;
    uint8_t *tight;
    build(&x, "avc1", 66, 30, 640, 480, 0, 1);
    /* every truncation must be rejected or accepted without reading outside: run on a heap copy of exactly that length (ASan) */
    for (n = 0; n <= x.n; n++) {
        tight = (uint8_t *)malloc(n ? n : 1);
        CHECK(tight);
        memcpy(tight, x.b, n);
        (void)tgl_mp4_probe(tight, n, &i);
        free(tight);
    }
    /* random byte flips and 32-bit overwrites, also on tight heap copies */
    for (it = 0; it < 60000; it++) {
        y = x;
        for (k = 0; k < 1 + rnd() % 6; k++) {
            size_t at = rnd() % y.n;
            if (rnd() & 1) y.b[at] = (uint8_t)rnd();
            else if (at + 4 <= y.n) { uint32_t v = (rnd() & 1) ? 0xffffffffu : (rnd() & 1) ? 0 : rnd(); y.b[at] = (uint8_t)(v >> 24); y.b[at + 1] = (uint8_t)(v >> 16); y.b[at + 2] = (uint8_t)(v >> 8); y.b[at + 3] = (uint8_t)v; }
        }
        tight = (uint8_t *)malloc(y.n);
        CHECK(tight);
        memcpy(tight, y.b, y.n);
        (void)tgl_mp4_probe(tight, y.n, &i);
        free(tight);
    }
    /* a 64-bit size that overflows, a size field of 1 without room, size 0 in the middle, pure random bytes */
    memset(&y, 0, sizeof y);
    put32(&y, 1); putcc(&y, "moov"); put32(&y, 0xffffffffu); put32(&y, 0xffffffffu); zeros(&y, 32);
    CHECK(tgl_mp4_probe(y.b, y.n, &i) == TGL_ERR_PROTO);
    memset(&y, 0, sizeof y);
    put32(&y, 1); putcc(&y, "moov"); zeros(&y, 4);
    CHECK(tgl_mp4_probe(y.b, y.n, &i) == TGL_ERR_PROTO);
    for (it = 0; it < 5000; it++) {
        y.n = 16 + rnd() % 400;
        for (k = 0; k < y.n; k++) y.b[k] = (uint8_t)rnd();
        (void)tgl_mp4_probe(y.b, y.n, &i);
    }
    /* nesting far deeper than the limit: moov{moov{moov{...}}} must stop, not recurse until the stack is gone */
    memset(&y, 0, sizeof y);
    for (k = 0; k < 400; k++) { put32(&y, 0); putcc(&y, "moov"); }
    for (k = 0; k < 400; k++) { size_t at = k * 8; uint32_t sz = (uint32_t)(y.n - at); y.b[at] = (uint8_t)(sz >> 24); y.b[at + 1] = (uint8_t)(sz >> 16); y.b[at + 2] = (uint8_t)(sz >> 8); y.b[at + 3] = (uint8_t)sz; }
    CHECK(tgl_mp4_probe(y.b, y.n, &i) == TGL_ERR_PROTO);
    /* a flood of tiny boxes beyond the box budget */
    {
        size_t cnt = TGL_MP4_MAX_BOXES + 100, p = 0;
        uint8_t *big = (uint8_t *)malloc(cnt * 8 + 16);
        CHECK(big);
        memset(big, 0, 16); big[3] = 16; memcpy(big + 4, "ftyp", 4); p = 16;
        for (k = 0; k < cnt; k++) { big[p + 3] = 8; memcpy(big + p + 4, "free", 4); p += 8; }
        CHECK(tgl_mp4_probe(big, p, &i) == TGL_ERR_PROTO);
        free(big);
    }
    /* a video sample entry too short to hold its fixed fields: no read past the entry */
    build(&x, "avc1", 66, 30, 640, 480, 0, 0);
    CHECK(tgl_mp4_probe(x.b, x.n, &i) == TGL_OK);
}

int main(void)
{
    unit();
    hostile();
    puts("mp4 tests passed");
    return 0;
}
