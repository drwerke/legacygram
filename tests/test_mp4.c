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

/* The three outcomes and the per-device memory of the middle one. */
static void three_way(void)
{
    static const struct { const char *codec; int profile, level, w, h; tgl_vtry gs, a4, a5; } t[] = {
        { "avc1", 66, 30, 640, 480, TGL_VTRY_SURE, TGL_VTRY_SURE, TGL_VTRY_SURE },
        { "avc1", 66, 30, 640, 640, TGL_VTRY_MAYBE, TGL_VTRY_SURE, TGL_VTRY_SURE },      /* the large round video */
        { "avc1", 77, 31, 640, 480, TGL_VTRY_MAYBE, TGL_VTRY_SURE, TGL_VTRY_SURE },
        { "avc1", 100, 40, 1280, 720, TGL_VTRY_MAYBE, TGL_VTRY_MAYBE, TGL_VTRY_SURE },
        { "avc1", 100, 51, 1920, 1080, TGL_VTRY_MAYBE, TGL_VTRY_MAYBE, TGL_VTRY_MAYBE },
        { "avc1", 66, 30, 2560, 1440, TGL_VTRY_NEVER, TGL_VTRY_NEVER, TGL_VTRY_NEVER },
        { "avc1", 110, 30, 640, 480, TGL_VTRY_NEVER, TGL_VTRY_NEVER, TGL_VTRY_NEVER },   /* 10-bit */
        { "avc1", 122, 30, 640, 480, TGL_VTRY_NEVER, TGL_VTRY_NEVER, TGL_VTRY_NEVER },
        { "hvc1", 66, 30, 640, 480, TGL_VTRY_NEVER, TGL_VTRY_NEVER, TGL_VTRY_NEVER },
        { "vp09", 66, 30, 640, 480, TGL_VTRY_NEVER, TGL_VTRY_NEVER, TGL_VTRY_NEVER },
        { "av01", 66, 30, 640, 480, TGL_VTRY_NEVER, TGL_VTRY_NEVER, TGL_VTRY_NEVER },
        { "mp4v", 66, 30, 640, 480, TGL_VTRY_MAYBE, TGL_VTRY_MAYBE, TGL_VTRY_MAYBE },
    };
    static tgl_vmem m, r;
    uint8_t blob[TGL_VMEM_BYTES];
    tgl_mp4_info i;
    buf_t x;
    size_t k, n;
    int works, fails;
    uint32_t key;
    for (k = 0; k < sizeof t / sizeof t[0]; k++) {
        build(&x, t[k].codec, t[k].profile, t[k].level, t[k].w, t[k].h, 1, 0);
        CHECK(tgl_mp4_probe(x.b, x.n, &i) == TGL_OK);
        CHECK(tgl_video_verdict(&i, TGL_VDEV_3GS) == t[k].gs && tgl_video_verdict(&i, TGL_VDEV_A4) == t[k].a4 &&
              tgl_video_verdict(&i, TGL_VDEV_A5) == t[k].a5);
    }
    CHECK(tgl_video_verdict(NULL, TGL_VDEV_3GS) == TGL_VTRY_NEVER);
    CHECK(tgl_video_size_verdict(0, 0, TGL_VDEV_3GS) == TGL_VTRY_SURE && tgl_video_size_verdict(640, 640, TGL_VDEV_3GS) == TGL_VTRY_MAYBE &&
          tgl_video_size_verdict(3840, 2160, TGL_VDEV_A5) == TGL_VTRY_NEVER);
    build(&x, "avc1", 77, 30, 640, 640, 1, 0);
    CHECK(tgl_mp4_probe(x.b, x.n, &i) == TGL_OK);
    key = tgl_video_class(&i);
    CHECK(key && tgl_vmem_recall(&m, key) == 0 && tgl_video_decide(&i, TGL_VDEV_3GS, &m) == TGL_VTRY_MAYBE);
    tgl_vmem_record(&m, key, 0);                                                  /* one failure is not a verdict */
    CHECK(tgl_video_decide(&i, TGL_VDEV_3GS, &m) == TGL_VTRY_MAYBE);
    tgl_vmem_record(&m, key, 0);
    CHECK(tgl_video_decide(&i, TGL_VDEV_3GS, &m) == TGL_VTRY_NEVER);
    tgl_vmem_record(&m, key, 1);
    CHECK(tgl_video_decide(&i, TGL_VDEV_3GS, &m) == TGL_VTRY_SURE);
    tgl_vmem_record(&m, key, 0);
    CHECK(tgl_vmem_recall(&m, key) == 1);                                          /* it works here: one bad file changes nothing */
    tgl_vmem_record(&m, key + 1, 0);
    tgl_vmem_record(&m, key + 1, 0);
    tgl_vmem_counts(&m, &works, &fails);
    CHECK(works == 1 && fails == 1);
    for (k = 0; k < TGL_VMEM_MAX + 5; k++)
        tgl_vmem_record(&m, (uint32_t)(1000 + k), 1);
    CHECK(m.n == TGL_VMEM_MAX && tgl_vmem_recall(&m, key) == 0 && tgl_vmem_recall(&m, 1000 + TGL_VMEM_MAX + 4) == 1);
    n = tgl_vmem_save(&m, TGL_VDEV_3GS, blob);
    CHECK(n == TGL_VMEM_BYTES && tgl_vmem_load(&r, TGL_VDEV_3GS, blob, n) == TGL_OK && r.n == m.n && tgl_vmem_recall(&r, 1000 + 10) == 1);
    CHECK(tgl_vmem_load(&r, TGL_VDEV_A4, blob, n) == TGL_ERR_PROTO && r.n == 0);
    CHECK(tgl_vmem_load(&r, TGL_VDEV_3GS, blob, n - 1) == TGL_ERR_PROTO && tgl_vmem_load(&r, TGL_VDEV_3GS, NULL, 0) == TGL_ERR_PROTO);
    for (k = 0; k < 20000; k++) {                                                 /* damaged blobs: refused or harmless */
        uint8_t *tight = (uint8_t *)malloc(n);
        size_t len = rnd() % (n + 1);
        CHECK(tight);
        memcpy(tight, blob, n);
        tight[rnd() % n] = (uint8_t)rnd();
        (void)tgl_vmem_load(&r, TGL_VDEV_3GS, tight, (rnd() & 1) ? n : len);
        CHECK(r.n <= TGL_VMEM_MAX);
        free(tight);
    }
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

/* ---- what we send carries no tag of the original ---- */
#define GPS "+12.3456+065.4321/"

static void putstr(buf_t *x, const char *t) { memcpy(x->b + x->n, t, strlen(t)); x->n += strlen(t); }

static void tag(buf_t *x, const char *name) { size_t b = open_box(x, name); putstr(x, GPS); close_box(x, b); }

static void track(buf_t *x, const char *handler, uint32_t off, uint32_t len)
{
    size_t trak, tkhd, mdia, hdlr, minf, stbl, b;
    trak = open_box(x, "trak");
    tkhd = open_box(x, "tkhd"); put32(x, 0); put32(x, 3000000000u); put32(x, 3000000001u); zeros(x, 72); close_box(x, tkhd);
    tag(x, "udta");
    mdia = open_box(x, "mdia");
    hdlr = open_box(x, "hdlr"); put32(x, 0); put32(x, 0); putcc(x, handler); zeros(x, 12); close_box(x, hdlr);
    minf = open_box(x, "minf"); stbl = open_box(x, "stbl");
    b = open_box(x, "stsd"); put32(x, 0); put32(x, 1);
    {
        size_t e = open_box(x, strcmp(handler, "vide") ? "mebx" : "avc1");
        zeros(x, 6); put16(x, 1); zeros(x, 16); put16(x, 400); put16(x, 400); zeros(x, 50);
        close_box(x, e);
    }
    close_box(x, b);
    b = open_box(x, "stsz"); put32(x, 0); put32(x, len); put32(x, 1); close_box(x, b);
    b = open_box(x, "stsc"); put32(x, 0); put32(x, 1); put32(x, 1); put32(x, 1); put32(x, 1); close_box(x, b);
    b = open_box(x, "stco"); put32(x, 0); put32(x, 1); put32(x, off); close_box(x, b);
    close_box(x, stbl); close_box(x, minf); close_box(x, mdia); close_box(x, trak);
}

static void write_file(const char *path, const void *p, size_t n)
{
    FILE *f = fopen(path, "wb");
    CHECK(f && fwrite(p, 1, n, f) == n && fclose(f) == 0);
}

static size_t read_back(const char *path, uint8_t *p, size_t cap)
{
    FILE *f = fopen(path, "rb");
    size_t n;
    CHECK(f != NULL);
    n = fread(p, 1, cap, f);
    fclose(f);
    return n;
}

static int has(const uint8_t *p, size_t n, const char *what)
{
    size_t i, k = strlen(what);
    for (i = 0; i + k <= n; i++)
        if (!memcmp(p + i, what, k))
            return 1;
    return 0;
}

static void scrubbing(void)
{
    static buf_t x;
    static uint8_t back[sizeof x.b];
    const char *path = "build/test_scrub.mp4";
    size_t b, moov, mvhd, data, n;
    tgl_mp4_info info;
    int first = 0, i, k;
    memset(&x, 0, sizeof x);
    b = open_box(&x, "ftyp"); putcc(&x, "isom"); put32(&x, 0); close_box(&x, b);
    b = open_box(&x, "mdat"); data = x.n; putstr(&x, "PICTUREDATA-KEPT"); putstr(&x, GPS); close_box(&x, b);
    moov = open_box(&x, "moov");
    mvhd = open_box(&x, "mvhd"); put32(&x, 0); put32(&x, 3000000000u); put32(&x, 3000000001u); put32(&x, 1000); put32(&x, 4000);
    zeros(&x, 80); close_box(&x, mvhd);
    track(&x, "vide", (uint32_t)data, 16);
    track(&x, "meta", (uint32_t)data + 16, (uint32_t)strlen(GPS));
    b = open_box(&x, "udta"); tag(&x, "\251xyz"); tag(&x, "\251mak"); close_box(&x, b);
    tag(&x, "meta");
    tag(&x, "XMP_");
    close_box(&x, moov);
    tag(&x, "uuid");
    tag(&x, "udta");

    write_file(path, x.b, x.n);
    CHECK(tgl_mp4_file_clean(path, &first) == 1 && first == 0);
    CHECK(read_back(path, back, sizeof back) == x.n && !memcmp(back, x.b, x.n));      /* looking changes nothing */
    CHECK(tgl_mp4_scrub_file(path) == TGL_OK);
    CHECK(tgl_mp4_file_clean(path, NULL) == 0);
    n = read_back(path, back, sizeof back);
    CHECK(n == x.n && !has(back, n, "+12.34") && !has(back, n, "udta") && !has(back, n, "uuid") && !has(back, n, "XMP_"));
    CHECK(has(back, n, "PICTUREDATA-KEPT"));
    CHECK(tgl_mp4_probe(back, n, &info) == TGL_OK && info.has_video && info.width == 400 && info.duration_ms == 4000);

    /* damaged input is refused or handled, never read outside */
    for (i = 0; i < 3000; i++) {
        static uint8_t d[sizeof x.b];
        size_t len = x.n;
        memcpy(d, x.b, len);
        if (i % 3 == 0)
            len = rnd() % x.n;
        for (k = 0; k < 1 + (int)(rnd() % 6); k++)
            if (len)
                d[rnd() % len] = (uint8_t)rnd();
        write_file(path, d, len);
        if (tgl_mp4_scrub_file(path) == TGL_OK)
            CHECK(tgl_mp4_file_clean(path, NULL) == 0);
    }
    remove(path);
}

int main(void)
{
    scrubbing();
    unit();
    three_way();
    hostile();
    puts("mp4 tests passed");
    return 0;
}
