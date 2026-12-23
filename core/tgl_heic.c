/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* HEIC decoding, see tgl_heic.h. */
#include "tgl_heic.h"
#include "tgl_heif.h"
#include "tgl_client.h"            /* the error codes */
#include <libavcodec/avcodec.h>
#include <libavutil/log.h>
#include <libavutil/mem.h>
#include <stdlib.h>
#include <string.h>

int tgl_heic_size(const uint8_t *file, size_t n, int *w, int *h)
{
    tgl_heif *f = (tgl_heif *)malloc(sizeof *f);
    int rc;
    if (!f)
        return TGL_ERR_MEM;
    rc = tgl_heif_parse(file, n, f);
    if (rc == TGL_OK) {
        if (w) *w = f->rotation & 1 ? f->crop_h : f->crop_w;
        if (h) *h = f->rotation & 1 ? f->crop_w : f->crop_h;
    }
    free(f);
    return rc;
}

typedef struct {
    int sw, sh, ow, oh;            /* source picture and scaled picture, both before rotation */
    int *xmap, *xcount;            /* source column -> scaled column, and how many columns fall into each */
    uint32_t *band;                /* sums (Y, Cb, Cr) of the scaled rows from `top` on */
    int top, rows;
    uint8_t *out;                  /* the result, rotated */
    int rw;                        /* its width */
    int rotation, mirror, mirror_first;
    int yoff, ymul, rv, gu, gv, bu;           /* YCbCr -> RGB, 16.16 fixed point */
} sink_t;

static void colour_setup(sink_t *s, int matrix, int full)
{
    double kr = 0.299, kb = 0.114, kg, cs = full ? 1.0 : 255.0 / 224.0, ys = full ? 1.0 : 255.0 / 219.0;
    if (matrix == 1) { kr = 0.2126; kb = 0.0722; }
    else if (matrix == 9 || matrix == 10) { kr = 0.2627; kb = 0.0593; }
    kg = 1.0 - kr - kb;
    s->yoff = full ? 0 : 16;
    s->ymul = (int)(ys * 65536 + 0.5);
    s->rv = (int)(2 * (1 - kr) * cs * 65536 + 0.5);
    s->bu = (int)(2 * (1 - kb) * cs * 65536 + 0.5);
    s->gu = (int)(2 * (1 - kb) * kb / kg * cs * 65536 + 0.5);
    s->gv = (int)(2 * (1 - kr) * kr / kg * cs * 65536 + 0.5);
}

static uint8_t clip(int v) { v >>= 16; return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

/* First source row (or column) that falls into scaled row d. */
static int first_of(int d, int src, int dst) { return (int)(((int64_t)d * src + dst - 1) / dst); }

/* Averages, converts and places scaled row `dy` from its sums. */
static void emit_row(sink_t *s, int dy, const uint32_t *sum)
{
    int dx, ny = first_of(dy + 1, s->sh, s->oh) - first_of(dy, s->sh, s->oh);
    for (dx = 0; dx < s->ow; dx++, sum += 3) {
        uint32_t n = (uint32_t)(s->xcount[dx] * ny);
        int Y = (int)((sum[0] + n / 2) / n) - s->yoff, U = (int)((sum[1] + n / 2) / n) - 128, V = (int)((sum[2] + n / 2) / n) - 128;
        int x = dx, y = dy, w = s->ow, h = s->oh, t;
        uint8_t *o;
        Y = Y * s->ymul + 32768;
        if (s->mirror_first && s->mirror == 1) x = w - 1 - x;
        if (s->mirror_first && s->mirror == 2) y = h - 1 - y;
        if (s->rotation == 1) { t = x; x = y; y = w - 1 - t; }
        else if (s->rotation == 2) { x = w - 1 - x; y = h - 1 - y; }
        else if (s->rotation == 3) { t = x; x = h - 1 - y; y = t; }
        if (s->rotation & 1) { t = w; w = h; h = t; }
        if (!s->mirror_first && s->mirror == 1) x = w - 1 - x;
        if (!s->mirror_first && s->mirror == 2) y = h - 1 - y;
        o = s->out + ((size_t)y * s->rw + x) * 4;
        o[0] = clip(Y + s->rv * V);
        o[1] = clip(Y - s->gu * U - s->gv * V);
        o[2] = clip(Y + s->bu * U);
        o[3] = 255;
    }
}

/* Adds a decoded tile whose top left corner is at (x0, y0) of the shown part of the picture (negative when cropped). */
static void add_tile(sink_t *s, const AVFrame *f, int x0, int y0)
{
    int w = f->width < s->sw - x0 ? f->width : s->sw - x0, h = f->height < s->sh - y0 ? f->height : s->sh - y0;
    int xa = x0 < 0 ? -x0 : 0, ya = y0 < 0 ? -y0 : 0;
    int gray = f->format == AV_PIX_FMT_GRAY8, x, y;
    for (y = ya; y < h; y++) {
        int dy = (int)((int64_t)(y0 + y) * s->oh / s->sh);
        uint32_t *row = s->band + (size_t)(dy - s->top) * s->ow * 3;
        const uint8_t *yp = f->data[0] + (ptrdiff_t)y * f->linesize[0];
        const uint8_t *up = gray ? NULL : f->data[1] + (ptrdiff_t)(y >> 1) * f->linesize[1];
        const uint8_t *vp = gray ? NULL : f->data[2] + (ptrdiff_t)(y >> 1) * f->linesize[2];
        if (gray) {
            for (x = xa; x < w; x++) {
                uint32_t *a = row + s->xmap[x0 + x] * 3;
                a[0] += yp[x]; a[1] += 128; a[2] += 128;
            }
        } else {
            for (x = xa; x < w; x++) {
                uint32_t *a = row + s->xmap[x0 + x] * 3;
                a[0] += yp[x]; a[1] += up[x >> 1]; a[2] += vp[x >> 1];
            }
        }
    }
}

/* A row of tiles is in: writes the scaled rows that are complete and keeps the sums of the rest. */
static void flush_rows(sink_t *s, int source_rows_done)
{
    int done = s->top, keep;
    while (done < s->oh && first_of(done + 1, s->sh, s->oh) <= source_rows_done) {
        emit_row(s, done, s->band + (size_t)(done - s->top) * s->ow * 3);
        done++;
    }
    keep = s->rows - (done - s->top);
    memmove(s->band, s->band + (size_t)(done - s->top) * s->ow * 3, (size_t)keep * s->ow * 3 * sizeof *s->band);
    memset(s->band + (size_t)keep * s->ow * 3, 0, (size_t)(s->rows - keep) * s->ow * 3 * sizeof *s->band);
    s->top = done;
}

static int decode_tile(AVCodecContext *c, AVPacket *pkt, AVFrame *fr, const tgl_heif_span *d)
{
    int rc;
    if (d->n > (16u << 20) || av_new_packet(pkt, (int)d->n) < 0)
        return TGL_ERR_MEM;
    memcpy(pkt->data, d->p, d->n);
    rc = avcodec_send_packet(c, pkt);
    av_packet_unref(pkt);
    if (rc >= 0)
        rc = avcodec_send_packet(c, NULL);                  /* one picture: ask for it now */
    if (rc >= 0)
        rc = avcodec_receive_frame(c, fr);
    avcodec_flush_buffers(c);
    return rc >= 0 ? TGL_OK : rc == AVERROR(ENOMEM) ? TGL_ERR_MEM : TGL_ERR_PROTO;
}

int tgl_heic_render(const uint8_t *file, size_t n, int max_side, const tgl_heic_ctl *ctl, uint8_t **rgba, int *w, int *h)
{
    tgl_heif *f;
    sink_t s;
    const AVCodec *codec;
    AVCodecContext *c = NULL;
    AVPacket *pkt = NULL;
    AVFrame *fr = NULL;
    int rc, side, x, r, col, tile = 0, coloured = 0;

    if (rgba) *rgba = NULL;
    if (!file || !rgba || !w || !h || max_side < 1 || max_side > 4096)
        return TGL_ERR_ARG;
    f = (tgl_heif *)malloc(sizeof *f);
    if (!f)
        return TGL_ERR_MEM;
    memset(&s, 0, sizeof s);
    rc = tgl_heif_parse(file, n, f);
    if (rc != TGL_OK)
        goto out;

    s.sw = f->crop_w; s.sh = f->crop_h;
    side = s.sw > s.sh ? s.sw : s.sh;
    if (side <= max_side) { s.ow = s.sw; s.oh = s.sh; }
    else {
        s.ow = (int)(((int64_t)s.sw * max_side + side / 2) / side);
        s.oh = (int)(((int64_t)s.sh * max_side + side / 2) / side);
        if (s.ow < 1) s.ow = 1;
        if (s.oh < 1) s.oh = 1;
    }
    s.rotation = f->rotation; s.mirror = f->mirror; s.mirror_first = f->mirror_first;
    s.rw = s.rotation & 1 ? s.oh : s.ow;
    s.rows = (int)((int64_t)f->tile_h * s.oh / s.sh) + 3;
    s.xmap = (int *)malloc((size_t)s.sw * sizeof *s.xmap);
    s.xcount = (int *)malloc((size_t)s.ow * sizeof *s.xcount);
    s.band = (uint32_t *)calloc((size_t)s.rows * s.ow * 3, sizeof *s.band);
    s.out = (uint8_t *)malloc((size_t)s.ow * s.oh * 4);
    rc = TGL_ERR_MEM;
    if (!s.xmap || !s.xcount || !s.band || !s.out)
        goto out;
    for (x = 0; x < s.sw; x++)
        s.xmap[x] = (int)((int64_t)x * s.ow / s.sw);
    for (x = 0; x < s.ow; x++)
        s.xcount[x] = first_of(x + 1, s.sw, s.ow) - first_of(x, s.sw, s.ow);

    av_log_set_level(AV_LOG_QUIET);                       /* nothing about the user's files in any log */
    codec = avcodec_find_decoder(AV_CODEC_ID_HEVC);
    rc = TGL_ERR_UNSUPPORTED;
    if (!codec)
        goto out;
    c = avcodec_alloc_context3(codec);
    pkt = av_packet_alloc();
    fr = av_frame_alloc();
    rc = TGL_ERR_MEM;
    if (!c || !pkt || !fr)
        goto out;
    c->extradata = (uint8_t *)av_mallocz(f->config.n + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!c->extradata)
        goto out;
    memcpy(c->extradata, f->config.p, f->config.n);
    c->extradata_size = (int)f->config.n;
    c->thread_count = 1;
    c->max_pixels = (int64_t)(f->tile_w + 64) * (f->tile_h + 64);      /* the stream may not ask for more than the container said */
    c->err_recognition = AV_EF_CRCCHECK | AV_EF_BITSTREAM | AV_EF_BUFFER | AV_EF_EXPLODE;
    /* Shown at half the size or less, the filters that smooth block edges are averaged away anyway: skipping them saves time. */
    if (side >= 2 * max_side)
        c->skip_loop_filter = AVDISCARD_ALL;
    rc = TGL_ERR_PROTO;
    if (avcodec_open2(c, codec, NULL) < 0)
        goto out;

    for (r = 0; r < f->rows; r++) {
        for (col = 0; col < f->cols; col++, tile++) {
            if (ctl && ctl->cancelled && ctl->cancelled(ctl->ctx)) { rc = TGL_ERR_INTERRUPTED; goto out; }
            rc = decode_tile(c, pkt, fr, &f->data[tile]);
            if (rc != TGL_OK)
                goto out;
            if (fr->format != AV_PIX_FMT_YUV420P && fr->format != AV_PIX_FMT_YUVJ420P && fr->format != AV_PIX_FMT_GRAY8) {
                rc = TGL_ERR_UNSUPPORTED;
                goto out;
            }
            if (fr->width != f->tile_w || fr->height != f->tile_h) { rc = TGL_ERR_PROTO; goto out; }
            if (!coloured) {
                int matrix = f->has_nclx ? f->matrix : (int)fr->colorspace;
                int full = f->has_nclx ? f->full_range : (fr->color_range == AVCOL_RANGE_JPEG || fr->format == AV_PIX_FMT_YUVJ420P);
                colour_setup(&s, matrix, full);
                coloured = 1;
            }
            add_tile(&s, fr, col * f->tile_w - f->crop_x, r * f->tile_h - f->crop_y);
            av_frame_unref(fr);
            if (ctl && ctl->progress)
                ctl->progress(ctl->ctx, tile + 1, f->ntiles);
        }
        {
            int done = (r + 1) * f->tile_h - f->crop_y;
            flush_rows(&s, r + 1 == f->rows || done > s.sh ? s.sh : done);
        }
    }
    *rgba = s.out;
    s.out = NULL;
    *w = s.rw;
    *h = s.rotation & 1 ? s.ow : s.oh;
    rc = TGL_OK;
out:
    avcodec_free_context(&c);
    av_packet_free(&pkt);
    av_frame_free(&fr);
    free(s.xmap); free(s.xcount); free(s.band); free(s.out); free(f);
    return rc;
}
