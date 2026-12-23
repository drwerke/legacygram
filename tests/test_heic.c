/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Tests for tgl_heif and tgl_heic: grids and single pictures made by heic_make.h (every sample known), rotation and mirror,
 * averaging when shrunk, cancel, the limits, and hostile input (truncation, random byte flips, forged numbers) under ASan/UBSan:
 * every outcome must be a clean error or a picture within the requested size. */
#include "tgl_heic.h"
#include "tgl_heif.h"
#include "tgl_client.h"
#include "heic_make.h"
#include <stdio.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static uint32_t rs = 4321;
static uint32_t rnd(void) { rs = rs * 1664525u + 1013904223u; return rs >> 8; }

/* Every corner and every tile different: a wrong turn or tile order shows. */
static void sample(void *ctx, int x, int y, uint8_t yuv[3])
{
    int w = ((const int *)ctx)[0], h = ((const int *)ctx)[1];
    yuv[0] = (uint8_t)(20 + (x % w) * 100 / w + (y % h) * 110 / h);
    yuv[1] = (uint8_t)(x * 2 < w ? 100 : 160);
    yuv[2] = (uint8_t)(y * 2 < h ? 90 : 170);
    if (x < w / 5 && y < h / 5) yuv[0] = 250;
}

static int clip(double v) { return v < 0 ? 0 : v > 255 ? 255 : (int)(v + 0.5); }

static void source_rgb(int *dim, int x, int y, int rgb[3])
{
    uint8_t a[3], c[3];
    double u, v;
    sample(dim, x, y, a);
    sample(dim, x & ~1, y & ~1, c);
    u = c[1] - 128.0; v = c[2] - 128.0;
    rgb[0] = clip(a[0] + 1.402 * v);
    rgb[1] = clip(a[0] - 0.344136 * u - 0.714136 * v);
    rgb[2] = clip(a[0] + 1.772 * u);
}

/* Where source pixel (x, y) is shown, by the standard's meaning of irot (quarter turns anticlockwise) and imir (axis 0: top and
 * bottom change places, 1: left and right). */
static void shown_at(const hm_spec *s, int w, int h, int x, int y, int *ox, int *oy)
{
    int k, t;
    int mirror_now;
    for (k = 0; k < 2; k++) {
        mirror_now = (k == 0) == (s->mirror_first != 0);
        if (mirror_now) {
            if (s->imir == 0) y = h - 1 - y;
            if (s->imir == 1) x = w - 1 - x;
        } else if (s->irot > 0) {
            int r;
            for (r = 0; r < s->irot; r++) {          /* one quarter turn anticlockwise: the right edge goes to the top */
                t = x; x = y; y = w - 1 - t;
                t = w; w = h; h = t;
            }
        }
    }
    *ox = x; *oy = y;
}

static void exact(const hm_spec *s)
{
    int dim[2] = { s->width, s->height }, w, h, x, y, k, ew, eh, dw, dh;
    size_t n;
    uint8_t *f = hm_heic(s, sample, dim, &n), *px = NULL;
    int cw = s->clap_w ? s->clap_w : s->width, ch = s->clap_w ? s->clap_h : s->height;
    int cx = s->clap_w ? (s->width - cw + s->clap_x) / 2 : 0, cy = s->clap_w ? (s->height - ch + s->clap_y) / 2 : 0;
    CHECK(tgl_heif_sniff(f, n));
    CHECK(tgl_heic_size(f, n, &dw, &dh) == TGL_OK);
    CHECK(tgl_heic_render(f, n, 4096, NULL, &px, &w, &h) == TGL_OK);
    ew = s->irot > 0 && (s->irot & 1) ? ch : cw;
    eh = s->irot > 0 && (s->irot & 1) ? cw : ch;
    CHECK(w == ew && h == eh && dw == ew && dh == eh);
    for (y = 0; y < ch; y++)
        for (x = 0; x < cw; x++) {
            int rgb[3], ox, oy;
            source_rgb(dim, x + cx, y + cy, rgb);
            shown_at(s, cw, ch, x, y, &ox, &oy);
            for (k = 0; k < 3; k++)
                if (abs(px[((size_t)oy * w + ox) * 4 + k] - rgb[k]) > 1) {
                    fprintf(stderr, "irot %d imir %d first %d: pixel %d,%d channel %d is %d, expected %d\n", s->irot, s->imir,
                            s->mirror_first, x, y, k, px[((size_t)oy * w + ox) * 4 + k], rgb[k]);
                    CHECK(0);
                }
        }
    free(px);
    free(f);
}

static int stop_after;
static int cancelled(void *ctx) { (void)ctx; return stop_after-- <= 0; }
static int seen_done, seen_total;
static void progress(void *ctx, int done, int total) { (void)ctx; CHECK(done == seen_done + 1); seen_done = done; seen_total = total; }

/* Whatever the input, a success stays inside the asked size and a failure leaves no picture. */
static int checked(const uint8_t *d, size_t n, int side)
{
    uint8_t *px = (uint8_t *)1;
    int w = -1, h = -1, rc = tgl_heic_render(d, n, side, NULL, &px, &w, &h);
    if (rc == TGL_OK) {
        CHECK(px && w > 0 && h > 0 && w <= side && h <= side);
        CHECK(px[(size_t)w * h * 4 - 1] == 255);
        free(px);
    } else {
        CHECK(px == NULL);
    }
    return rc;
}

static void fuzz(const uint8_t *f, size_t n, size_t meta_end)
{
    size_t i;
    int k;
    uint8_t *c = (uint8_t *)malloc(n);
    CHECK(c);
    for (i = 0; i <= n; i += i < meta_end ? 1 : 97) {
        uint8_t *t = (uint8_t *)malloc(i ? i : 1);                  /* sized exactly: ASan sees any over-read */
        CHECK(t);
        memcpy(t, f, i);
        checked(t, i, 96);
        free(t);
    }
    for (k = 0; k < 2500; k++) {
        int flips = 1 + (int)(rnd() % 4), j;
        memcpy(c, f, n);
        for (j = 0; j < flips; j++) {
            size_t at = rnd() % (k & 1 ? meta_end : n);
            c[at] = (uint8_t)(rnd() % 3 == 0 ? 0xff : rnd());
        }
        { tgl_heif p; tgl_heif_parse(c, n, &p); }
        checked(c, n, 96);
    }
    free(c);
}

int main(void)
{
    hm_spec s = { 160, 96, 64, 0, -1, -1, 0, 1, 8, 0, 0, 0, 0 };
    int dim[2], w, h, r, m, first;
    size_t n;
    uint8_t *f, *px;

    /* a grid cropped by the output size, plain and with every turn and mirror, in both orders */
    dim[0] = s.width; dim[1] = s.height;
    exact(&s);
    for (r = 0; r < 4; r++)
        for (m = -1; m < 2; m++)
            for (first = 0; first < 2; first++) {
                s.irot = r; s.imir = m; s.mirror_first = first;
                exact(&s);
            }
    s.irot = s.imir = -1; s.mirror_first = 0;
    { hm_spec one = { 96, 64, 0, 1, 1, -1, 0, 1, 8, 0, 0, 0, 0 }; exact(&one); }           /* a single picture, turned */
    /* clean aperture: centred, moved, across tile edges, then turned; one that leaves the picture is ignored */
    for (r = 0; r < 4; r++) {
        hm_spec cut = s;
        cut.irot = r; cut.clap_w = 90; cut.clap_h = 30; cut.clap_x = 0; cut.clap_y = 0; exact(&cut);
        cut.clap_x = 60; cut.clap_y = -60; exact(&cut);                      /* the lower tile row is wholly outside */
        cut.clap_x = -40; cut.clap_y = 60; exact(&cut);                      /* the upper one */
    }
    { hm_spec bad = s; int bw, bh; size_t bn; uint8_t *b;
      bad.clap_w = 90; bad.clap_h = 30; bad.clap_x = 400; b = hm_heic(&bad, sample, dim, &bn);
      CHECK(tgl_heic_size(b, bn, &bw, &bh) == TGL_OK && bw == s.width && bh == s.height);
      free(b); }

    /* shrinking averages the right pixels: compare with the average of the source over the same area */
    dim[0] = s.width; dim[1] = s.height;
    f = hm_heic(&s, sample, dim, &n);
    CHECK(tgl_heic_render(f, n, 40, NULL, &px, &w, &h) == TGL_OK && w == 40 && h == 24);
    {
        int x, y, k, sx, sy;
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++) {
                double sum[3] = { 0, 0, 0 };
                uint8_t a[3], c[3];
                int rgb[3];
                for (sy = y * 4; sy < y * 4 + 4; sy++)
                    for (sx = x * 4; sx < x * 4 + 4; sx++) {
                        sample(dim, sx, sy, a);
                        sample(dim, sx & ~1, sy & ~1, c);
                        sum[0] += a[0]; sum[1] += c[1]; sum[2] += c[2];
                    }
                rgb[0] = clip(sum[0] / 16 + 1.402 * (sum[2] / 16 - 128));
                rgb[1] = clip(sum[0] / 16 - 0.344136 * (sum[1] / 16 - 128) - 0.714136 * (sum[2] / 16 - 128));
                rgb[2] = clip(sum[0] / 16 + 1.772 * (sum[1] / 16 - 128));
                for (k = 0; k < 3; k++)
                    CHECK(abs(px[((size_t)y * w + x) * 4 + k] - rgb[k]) <= 2);
            }
    }
    free(px);
    CHECK(tgl_heic_render(f, n, 37, NULL, &px, &w, &h) == TGL_OK && w == 37 && h == 22);      /* not a whole ratio */
    free(px);
    CHECK(tgl_heic_render(f, n, 1, NULL, &px, &w, &h) == TGL_OK && w == 1 && h == 1);
    free(px);

    /* progress counts the tiles, cancel stops between them */
    {
        tgl_heic_ctl ctl = { cancelled, progress, NULL };
        stop_after = 100; seen_done = 0;
        CHECK(tgl_heic_render(f, n, 64, &ctl, &px, &w, &h) == TGL_OK && seen_done == 6 && seen_total == 6);
        free(px);
        stop_after = 2; seen_done = 0;
        CHECK(tgl_heic_render(f, n, 64, &ctl, &px, &w, &h) == TGL_ERR_INTERRUPTED && px == NULL && seen_done == 2);
    }

    /* not HEIF at all, or another codec */
    CHECK(!tgl_heif_sniff((const uint8_t *)"\xff\xd8\xff\xe0----------------", 20));
    { uint8_t avif[] = "\0\0\0\x18" "ftypavif\0\0\0\0mif1miaf"; CHECK(!tgl_heif_sniff(avif, 24)); }
    CHECK(tgl_heic_render(NULL, 0, 100, NULL, &px, &w, &h) == TGL_ERR_ARG);
    CHECK(tgl_heic_render(f, n, 0, NULL, &px, &w, &h) == TGL_ERR_ARG);

    {   /* hostile numbers */
        tgl_heif p;
        size_t meta_end, i;
        CHECK(tgl_heif_parse(f, n, &p) == TGL_OK && p.ntiles == 6 && p.cols == 3 && p.rows == 2 && p.tile_w == 64);
        meta_end = (size_t)(p.data[0].p - f);
        fuzz(f, n, meta_end);
        for (i = 0; i + 4 <= meta_end; i++) {                        /* every 32-bit field as large as it goes */
            uint8_t save[4];
            memcpy(save, f + i, 4);
            memset(f + i, 0xff, 4);
            checked(f, n, 64);
            memset(f + i, 0x7f, 4);
            checked(f, n, 64);
            memcpy(f + i, save, 4);
        }
    }
    free(f);

    /* 10 bit is refused, not shown wrong */
    s.depth = 10; s.full_range = 0;
    f = hm_heic(&s, sample, dim, &n);
    CHECK(checked(f, n, 64) != TGL_OK);
    free(f);

    printf("heic: ok\n");
    return 0;
}
