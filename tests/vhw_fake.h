/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* A stand-in for the hardware H.264 codec (core/tgl_vhw.h) for the host tests: pictures are counted NV12 buffers, the "stream" is
 * real NAL units with real parameter sets whose slice carries a coarse copy of the luma, so that what comes out can be checked.
 * Counters show leaks, and failures can be ordered. One of these per side of a call. */
#include "tgl_vhw.h"
#include "h264_fake.h"
#include <stdlib.h>
#include <string.h>

#define VHW_GRID 8
typedef struct fhw {
    tgl_vhw ops;
    int available;                              /* 0: like a phone without the hardware */
    int fail_enc, fail_dec, fail_new;           /* how many of the next calls fail (-1: all) */
    int encoders, decoders, pictures;           /* alive */
    unsigned made_enc, made_dec, encoded, decoded, keys, shared;       /* shared: pictures encoded without a copy */
    int width_in, height_in;                    /* of the last decoded picture */
} fhw;
typedef struct { int ref, w, h, camera; uint8_t *y, *uv; fhw *f; } fpic;
typedef struct { fhw *f; int w, h; } fenc;
typedef struct { fhw *f; int w, h; } fdec;

static int fhw_fails(int *n) { if (!*n) return 0; if (*n > 0) (*n)--; return 1; }
static int fhw_ready(void *c) { return ((fhw *)c)->available ? TGL_VHW_ENC | TGL_VHW_DEC : 0; }
static void *fhw_pic_new(void *c, int w, int h)
{
    fpic *p = (fpic *)calloc(1, sizeof *p);
    p->ref = 1; p->w = w; p->h = h; p->y = (uint8_t *)calloc((size_t)w, (size_t)h); p->uv = (uint8_t *)calloc((size_t)w, (size_t)h / 2);
    p->f = (fhw *)c; p->f->pictures++;
    return p;
}
static int fhw_pic_map(void *q, int write, uint8_t **y, int *sy, uint8_t **uv, int *suv, int *w, int *h)
{
    fpic *p = (fpic *)q;
    (void)write;
    *y = p->y; *uv = p->uv; *sy = *suv = p->w; *w = p->w; *h = p->h;
    return 1;
}
static void fhw_pic_unmap(void *q, int write) { (void)q; (void)write; }
static void *fhw_retain(void *q) { ((fpic *)q)->ref++; return q; }
static void fhw_release(void *q)
{
    fpic *p = (fpic *)q;
    if (p->ref <= 0) abort();
    if (--p->ref) return;
    p->f->pictures--;
    free(p->y); free(p->uv); free(p);
}
static void *fhw_enc_new(void *c, int w, int h, int fps, int kbps)
{
    fhw *f = (fhw *)c;
    fenc *e;
    (void)fps; (void)kbps;
    if (fhw_fails(&f->fail_new)) return NULL;
    e = (fenc *)calloc(1, sizeof *e);
    e->f = f; e->w = w; e->h = h; f->encoders++; f->made_enc++;
    return e;
}
static int fhw_encode(void *q, void *pic, int key, uint8_t *out, size_t cap, size_t *n, tgl_h264_params *ps)
{
    fenc *e = (fenc *)q;
    fpic *p = (fpic *)pic;
    uint8_t nal[4000];
    size_t len, i;
    int x, y;
    if (p->w != e->w || p->h != e->h || fhw_fails(&e->f->fail_enc)) return -1;
    if (p->camera) e->f->shared++;
    nal[0] = key ? 0x65 : 0x41;
    for (y = 0; y < VHW_GRID; y++) for (x = 0; x < VHW_GRID; x++)
        nal[1 + y * VHW_GRID + x] = (uint8_t)(p->y[(y * p->h / VHW_GRID + 1) * p->w + x * p->w / VHW_GRID + 1] | 1);
    len = (key ? 1800 : 500) + (e->f->encoded % 5) * 300;              /* several packets */
    for (i = 1 + VHW_GRID * VHW_GRID; i < len; i++) nal[i] = 0x55;
    if (cap < len + 4) return -1;
    *n = h264_fake_add(out, 0, nal, len);
    if (key) { h264_fake_params(ps, e->w, e->h); e->f->keys++; }
    e->f->encoded++;
    return 0;
}
static void fhw_rate(void *q, int kbps) { (void)q; (void)kbps; }
static void fhw_enc_free(void *q) { fenc *e = (fenc *)q; e->f->encoders--; free(e); }
static void *fhw_dec_new(void *c, const uint8_t *avcc, size_t n, int w, int h)
{
    fhw *f = (fhw *)c;
    tgl_h264_params ps;
    fdec *d;
    int pw, ph;
    if (fhw_fails(&f->fail_new)) return NULL;
    if (tgl_h264_avcc_parse(avcc, n, &ps) != 4 || !tgl_h264_sps_size(ps.sps, (size_t)ps.sps_n, &pw, &ph) || pw != w || ph != h) abort();
    d = (fdec *)calloc(1, sizeof *d);
    d->f = f; d->w = w; d->h = h; f->decoders++; f->made_dec++;
    return d;
}
static int fhw_decode(void *q, const uint8_t *unit, size_t n, void **pic)
{
    fdec *d = (fdec *)q;
    const uint8_t *nal;
    size_t pos = 0, len;
    *pic = NULL;
    if (fhw_fails(&d->f->fail_dec)) return -1;
    while (tgl_h264_next(unit, n, 4, &pos, &nal, &len) == 1) {
        fpic *p;
        int x, y;
        if (len < 1 + VHW_GRID * VHW_GRID) return -1;
        p = (fpic *)fhw_pic_new(d->f, d->w, d->h);
        for (y = 0; y < d->h; y++) for (x = 0; x < d->w; x++) p->y[y * d->w + x] = nal[1 + y * VHW_GRID / d->h * VHW_GRID + x * VHW_GRID / d->w];
        memset(p->uv, 128, (size_t)d->w * (size_t)d->h / 2);
        d->f->decoded++; d->f->width_in = d->w; d->f->height_in = d->h;
        *pic = p;
        break;
    }
    return 0;
}
static void fhw_dec_free(void *q) { fdec *d = (fdec *)q; d->f->decoders--; free(d); }
static void fhw_init(fhw *f, int available)
{
    memset(f, 0, sizeof *f);
    f->available = available;
    f->ops.ctx = f; f->ops.ready = fhw_ready;
    f->ops.enc_new = fhw_enc_new; f->ops.enc_encode = fhw_encode; f->ops.enc_rate = fhw_rate; f->ops.enc_free = fhw_enc_free;
    f->ops.dec_new = fhw_dec_new; f->ops.dec_decode = fhw_decode; f->ops.dec_free = fhw_dec_free;
    f->ops.pic_new = fhw_pic_new; f->ops.pic_map = fhw_pic_map; f->ops.pic_unmap = fhw_pic_unmap;
    f->ops.pic_retain = fhw_retain; f->ops.pic_release = fhw_release;
}
