/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Test pictures for the HEIC reader, made here from nothing: a camera-like HEIF container (a grid of tiles, rotation, mirror) around
 * HEVC tiles coded in the standard's raw mode (PCM), so no encoder is needed and every decoded sample is known exactly.
 * One slice per 32 x 32 block keeps the entropy coder to a fixed handful of bits (no probability tables). Test code only. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint8_t *p; size_t n, cap; uint32_t acc; int nacc; } hm_buf;

static void hm_byte(hm_buf *b, unsigned v)
{
    if (b->n == b->cap) {
        b->cap = b->cap ? b->cap * 2 : 4096;
        b->p = (uint8_t *)realloc(b->p, b->cap);
        if (!b->p) abort();
    }
    b->p[b->n++] = (uint8_t)v;
}
static void hm_bytes(hm_buf *b, const void *p, size_t n) { size_t i; for (i = 0; i < n; i++) hm_byte(b, ((const uint8_t *)p)[i]); }
static void hm_be(hm_buf *b, uint32_t v, int bytes) { while (bytes--) hm_byte(b, v >> (8 * bytes)); }
static void hm_bits(hm_buf *b, uint32_t v, int n)
{
    while (n--) {
        b->acc = (b->acc << 1) | ((v >> n) & 1);
        if (++b->nacc == 8) { hm_byte(b, b->acc & 255); b->nacc = 0; b->acc = 0; }
    }
}
static void hm_align(hm_buf *b) { while (b->nacc) hm_bits(b, 0, 1); }
static void hm_ue(hm_buf *b, uint32_t v)
{
    int n = 0;
    uint32_t x = v + 1;
    while (x >> n) n++;
    hm_bits(b, 0, n - 1);
    hm_bits(b, x, n);
}

/* NAL unit = header + payload with the start code emulation bytes. */
static void hm_nal(hm_buf *out, int type, const hm_buf *rbsp)
{
    size_t i;
    int zeros = 0;
    hm_byte(out, (unsigned)type << 1);
    hm_byte(out, 1);
    for (i = 0; i < rbsp->n; i++) {
        if (zeros >= 2 && rbsp->p[i] <= 3) { hm_byte(out, 3); zeros = 0; }
        hm_byte(out, rbsp->p[i]);
        zeros = rbsp->p[i] ? 0 : zeros + 1;
    }
}

static void hm_ptl(hm_buf *b)
{
    hm_bits(b, 1, 8);                   /* main profile */
    hm_bits(b, 0x60000000u, 32);
    hm_bits(b, 9, 4);                   /* progressive, frame only */
    hm_bits(b, 0, 22); hm_bits(b, 0, 22);
    hm_bits(b, 120, 8);
}

/* The hvcC record for tiles of w x h (both multiples of 32). */
static void hm_hvcc(hm_buf *out, int w, int h, int full_range, int depth)
{
    hm_buf r, nal[3];
    static const int types[3] = { 32, 33, 34 };
    int i;
    memset(nal, 0, sizeof nal);
    memset(&r, 0, sizeof r);
    /* VPS */
    hm_bits(&r, 0, 4); hm_bits(&r, 3, 2); hm_bits(&r, 0, 6); hm_bits(&r, 0, 3); hm_bits(&r, 1, 1); hm_bits(&r, 0xffff, 16);
    hm_ptl(&r);
    hm_bits(&r, 1, 1); hm_ue(&r, 0); hm_ue(&r, 0); hm_ue(&r, 0);
    hm_bits(&r, 0, 6); hm_ue(&r, 0); hm_bits(&r, 0, 2);
    hm_bits(&r, 1, 1); hm_align(&r);
    hm_nal(&nal[0], 32, &r);
    r.n = 0;
    /* SPS */
    hm_bits(&r, 0, 4); hm_bits(&r, 0, 3); hm_bits(&r, 1, 1);
    hm_ptl(&r);
    hm_ue(&r, 0); hm_ue(&r, 1); hm_ue(&r, (uint32_t)w); hm_ue(&r, (uint32_t)h);
    hm_bits(&r, 0, 1);
    hm_ue(&r, (uint32_t)depth - 8); hm_ue(&r, (uint32_t)depth - 8); hm_ue(&r, 4);
    hm_bits(&r, 1, 1); hm_ue(&r, 0); hm_ue(&r, 0); hm_ue(&r, 0);
    hm_ue(&r, 2); hm_ue(&r, 0); hm_ue(&r, 0); hm_ue(&r, 3); hm_ue(&r, 0); hm_ue(&r, 0);      /* 32 x 32 blocks */
    hm_bits(&r, 0, 3);                                        /* no scaling lists, AMP, SAO */
    hm_bits(&r, 1, 1); hm_bits(&r, 7, 4); hm_bits(&r, 7, 4); hm_ue(&r, 2); hm_ue(&r, 0); hm_bits(&r, 1, 1);   /* PCM */
    hm_ue(&r, 0); hm_bits(&r, 0, 3);
    hm_bits(&r, 1, 1);                                        /* VUI: colour */
    hm_bits(&r, 0, 2); hm_bits(&r, 1, 1); hm_bits(&r, 5, 3); hm_bits(&r, (uint32_t)full_range, 1); hm_bits(&r, 1, 1);
    hm_bits(&r, 1, 8); hm_bits(&r, 13, 8); hm_bits(&r, 6, 8);
    hm_bits(&r, 0, 7);
    hm_bits(&r, 0, 1);
    hm_bits(&r, 1, 1); hm_align(&r);
    hm_nal(&nal[1], 33, &r);
    r.n = 0;
    /* PPS */
    hm_ue(&r, 0); hm_ue(&r, 0); hm_bits(&r, 0, 7); hm_ue(&r, 0); hm_ue(&r, 0); hm_ue(&r, 0); hm_bits(&r, 0, 3);
    hm_ue(&r, 0); hm_ue(&r, 0); hm_bits(&r, 0, 6); hm_bits(&r, 0, 1);
    hm_bits(&r, 1, 1); hm_bits(&r, 0, 1); hm_bits(&r, 1, 1);  /* deblocking off */
    hm_bits(&r, 0, 2); hm_ue(&r, 0); hm_bits(&r, 0, 2);
    hm_bits(&r, 1, 1); hm_align(&r);
    hm_nal(&nal[2], 34, &r);

    hm_byte(out, 1); hm_byte(out, 1); hm_be(out, 0x60000000u, 4); hm_byte(out, 0x90); hm_be(out, 0, 4); hm_byte(out, 0);
    hm_byte(out, 120); hm_be(out, 0xf000, 2); hm_byte(out, 0xfc); hm_byte(out, 0xfd); hm_byte(out, 0xf8); hm_byte(out, 0xf8);
    hm_be(out, 0, 2); hm_byte(out, 0x0f); hm_byte(out, 3);
    for (i = 0; i < 3; i++) {
        hm_byte(out, 0x80u | (unsigned)types[i]); hm_be(out, 1, 2); hm_be(out, (uint32_t)nal[i].n, 2);
        hm_bytes(out, nal[i].p, nal[i].n);
        free(nal[i].p);
    }
    free(r.p);
}

/* The arithmetic coder of the standard (9.3.4.3 run backwards), only what one PCM block needs. */
typedef struct { uint32_t low, range; int first, outstanding; hm_buf *b; } hm_cabac;
static void hm_put(hm_cabac *c, unsigned bit)
{
    if (c->first) c->first = 0; else hm_bits(c->b, bit, 1);
    while (c->outstanding) { hm_bits(c->b, 1 - bit, 1); c->outstanding--; }
}
static void hm_terminate1(hm_cabac *c)
{
    c->range -= 2;
    c->low += c->range;
    c->range = 2;
    while (c->range < 256) {
        if (c->low < 256) hm_put(c, 0);
        else if (c->low >= 512) { c->low -= 512; hm_put(c, 1); }
        else { c->low -= 256; c->outstanding++; }
        c->range <<= 1;
        c->low <<= 1;
    }
    hm_put(c, (c->low >> 9) & 1);
    hm_bits(c->b, ((c->low >> 7) & 3) | 1, 2);
}

typedef void (*hm_sample)(void *ctx, int x, int y, uint8_t yuv[3]);

/* One tile as length-prefixed slices; its samples come from `at` at picture offset (x0, y0). */
static void hm_tile(hm_buf *out, int w, int h, int x0, int y0, hm_sample at, void *ctx)
{
    int cols = w / 32, rows = h / 32, n = cols * rows, addr_bits = 0, a, p, x, y;
    while ((1 << addr_bits) < n) addr_bits++;
    for (a = 0; a < n; a++) {
        hm_buf r, nal;
        hm_cabac c;
        int bx = (a % cols) * 32, by = (a / cols) * 32;
        memset(&r, 0, sizeof r);
        memset(&nal, 0, sizeof nal);
        hm_bits(&r, a == 0, 1); hm_bits(&r, 0, 1); hm_ue(&r, 0);
        if (a) hm_bits(&r, (uint32_t)a, addr_bits);
        hm_ue(&r, 2); hm_ue(&r, 0);                                 /* I slice, QP 26 */
        hm_bits(&r, 1, 1); hm_align(&r);
        /* part_mode = 2Nx2N is the likely symbol of a fresh context (range 510 -> 270, nothing written), then pcm_flag = 1 */
        c.low = 0; c.range = 270; c.first = 1; c.outstanding = 0; c.b = &r;
        hm_terminate1(&c);
        hm_align(&r);
        for (p = 0; p < 3; p++) {
            int size = p ? 16 : 32;
            for (y = 0; y < size; y++)
                for (x = 0; x < size; x++) {
                    uint8_t yuv[3];
                    at(ctx, x0 + bx + (p ? 2 * x : x), y0 + by + (p ? 2 * y : y), yuv);
                    hm_bits(&r, yuv[p], 8);
                }
        }
        c.low = 0; c.range = 510; c.first = 1; c.outstanding = 0;
        hm_terminate1(&c);                                          /* end of slice; its last bit is the stop bit */
        hm_align(&r);
        hm_nal(&nal, 19, &r);
        hm_be(out, (uint32_t)nal.n, 4);
        hm_bytes(out, nal.p, nal.n);
        free(nal.p);
        free(r.p);
    }
}

/* ---- the container -------------------------------------------------------------------------------------- */

static size_t hm_open(hm_buf *b, const char *type) { size_t at = b->n; hm_be(b, 0, 4); hm_bytes(b, type, 4); return at; }
static size_t hm_full(hm_buf *b, const char *type, int version, int flags)
{
    size_t at = hm_open(b, type);
    hm_be(b, (uint32_t)version << 24 | (uint32_t)flags, 4);
    return at;
}
static void hm_close(hm_buf *b, size_t at)
{
    uint32_t n = (uint32_t)(b->n - at);
    b->p[at] = n >> 24; b->p[at + 1] = n >> 16; b->p[at + 2] = n >> 8; b->p[at + 3] = n;
}

typedef struct {
    int width, height, tile;        /* tile: a multiple of 32; single: width and height are the tile */
    int single;                     /* one hvc1 item instead of a grid */
    int irot, imir;                 /* -1: no such property */
    int mirror_first;
    int full_range, depth;          /* depth 0 = 8 */
    int clap_w, clap_h, clap_x, clap_y;     /* clean aperture, 0 width: none; x, y: offsets of its centre, in half pixels */
} hm_spec;

static uint8_t *hm_heic(const hm_spec *s, hm_sample at, void *ctx, size_t *n)
{
    int tw = s->single ? s->width : s->tile, th = s->single ? s->height : s->tile;
    int cols = (s->width + tw - 1) / tw, rows = (s->height + th - 1) / th, nt = cols * rows, i, pass, k;
    int depth = s->depth ? s->depth : 8, grid_id = nt + 1, items = s->single ? 1 : nt + 1;
    hm_buf cfg, *tiles = (hm_buf *)calloc((size_t)nt, sizeof *tiles), f;
    size_t first = 0;
    memset(&cfg, 0, sizeof cfg);
    memset(&f, 0, sizeof f);
    hm_hvcc(&cfg, tw, th, s->full_range, depth);
    for (i = 0; i < nt; i++)
        hm_tile(&tiles[i], tw, th, (i % cols) * tw, (i / cols) * th, at, ctx);

    for (pass = 0; pass < 2; pass++) {          /* the first pass only finds where the data starts */
        size_t meta, b, c, d, off = first;
        f.n = 0;
        b = hm_open(&f, "ftyp"); hm_bytes(&f, "heic\0\0\0\0mif1heic", 16); hm_close(&f, b);
        meta = hm_full(&f, "meta", 0, 0);
        b = hm_full(&f, "pitm", 0, 0); hm_be(&f, s->single ? 1 : (uint32_t)grid_id, 2); hm_close(&f, b);
        b = hm_full(&f, "iloc", 1, 0); hm_byte(&f, 0x44); hm_byte(&f, 0); hm_be(&f, (uint32_t)items, 2);
        for (i = 0; i < nt; i++) {
            hm_be(&f, (uint32_t)i + 1, 2); hm_be(&f, 0, 2); hm_be(&f, 0, 2); hm_be(&f, 1, 2);
            hm_be(&f, (uint32_t)off, 4); hm_be(&f, (uint32_t)tiles[i].n, 4);
            off += tiles[i].n;
        }
        if (!s->single) {
            hm_be(&f, (uint32_t)grid_id, 2); hm_be(&f, 1, 2); hm_be(&f, 0, 2); hm_be(&f, 1, 2); hm_be(&f, 0, 4); hm_be(&f, 8, 4);
        }
        hm_close(&f, b);
        b = hm_full(&f, "iinf", 0, 0); hm_be(&f, (uint32_t)items, 2);
        for (i = 0; i < items; i++) {
            c = hm_full(&f, "infe", 2, 0); hm_be(&f, (uint32_t)i + 1, 2); hm_be(&f, 0, 2);
            hm_bytes(&f, i < nt ? "hvc1" : "grid", 4); hm_byte(&f, 0); hm_close(&f, c);
        }
        hm_close(&f, b);
        if (!s->single) {
            b = hm_full(&f, "iref", 0, 0); c = hm_open(&f, "dimg"); hm_be(&f, (uint32_t)grid_id, 2); hm_be(&f, (uint32_t)nt, 2);
            for (i = 0; i < nt; i++) hm_be(&f, (uint32_t)i + 1, 2);
            hm_close(&f, c); hm_close(&f, b);
        }
        b = hm_open(&f, "iprp");
        c = hm_open(&f, "ipco");
        d = hm_open(&f, "hvcC"); hm_bytes(&f, cfg.p, cfg.n); hm_close(&f, d);                                     /* 1 */
        d = hm_full(&f, "ispe", 0, 0); hm_be(&f, (uint32_t)tw, 4); hm_be(&f, (uint32_t)th, 4); hm_close(&f, d);   /* 2 */
        d = hm_full(&f, "ispe", 0, 0); hm_be(&f, (uint32_t)s->width, 4); hm_be(&f, (uint32_t)s->height, 4); hm_close(&f, d); /* 3 */
        d = hm_open(&f, "irot"); hm_byte(&f, s->irot < 0 ? 0 : (unsigned)s->irot); hm_close(&f, d);               /* 4 */
        d = hm_open(&f, "imir"); hm_byte(&f, s->imir < 0 ? 0 : (unsigned)s->imir); hm_close(&f, d);               /* 5 */
        d = hm_open(&f, "clap");                                                                                /* 6 */
        hm_be(&f, (uint32_t)s->clap_w, 4); hm_be(&f, 1, 4); hm_be(&f, (uint32_t)s->clap_h, 4); hm_be(&f, 1, 4);
        hm_be(&f, (uint32_t)s->clap_x, 4); hm_be(&f, 2, 4); hm_be(&f, (uint32_t)s->clap_y, 4); hm_be(&f, 2, 4);
        hm_close(&f, d);
        hm_close(&f, c);
        c = hm_full(&f, "ipma", 0, 0); hm_be(&f, (uint32_t)items, 4);
        for (i = 0; i < items; i++) {
            int primary = s->single || i == nt, turns[3], nturn = 0;
            if (primary && s->clap_w) turns[nturn++] = 6;
            if (primary && s->mirror_first && s->imir >= 0) turns[nturn++] = 5;
            if (primary && s->irot >= 0) turns[nturn++] = 4;
            if (primary && !s->mirror_first && s->imir >= 0) turns[nturn++] = 5;
            hm_be(&f, (uint32_t)i + 1, 2);
            if (i < nt) { hm_byte(&f, 2u + (unsigned)nturn); hm_byte(&f, 0x81); hm_byte(&f, 2); }
            else { hm_byte(&f, 1u + (unsigned)nturn); hm_byte(&f, 3); }
            for (k = 0; k < nturn; k++) hm_byte(&f, 0x80u | (unsigned)turns[k]);
        }
        hm_close(&f, c);
        hm_close(&f, b);
        if (!s->single) {
            b = hm_open(&f, "idat"); hm_byte(&f, 0); hm_byte(&f, 0); hm_byte(&f, (unsigned)rows - 1); hm_byte(&f, (unsigned)cols - 1);
            hm_be(&f, (uint32_t)s->width, 2); hm_be(&f, (uint32_t)s->height, 2); hm_close(&f, b);
        }
        hm_close(&f, meta);
        first = f.n + 8;
        b = hm_open(&f, "mdat");
        for (i = 0; i < nt; i++) hm_bytes(&f, tiles[i].p, tiles[i].n);
        hm_close(&f, b);
    }
    for (i = 0; i < nt; i++) free(tiles[i].p);
    free(tiles);
    free(cfg.p);
    *n = f.n;
    return f.p;
}
