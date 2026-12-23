/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_swdec.h"
#include "tgl_common.h"
#include "tgl_mp4.h"
#include <libavcodec/avcodec.h>
#include <libavutil/mem.h>
#include <libavutil/pixfmt.h>
#include <stdlib.h>
#include <string.h>

struct tgl_swdec {
    AVCodecContext *ctx;
    AVPacket *pkt;
    AVFrame *frame;
    uint8_t *buf;                     /* the sample with the zeroed padding libavcodec reads into */
    size_t cap;
};

tgl_swframe *tgl_swframe_new(void)
{
    tgl_swframe *f = calloc(1, sizeof *f);
    if (f && !(f->priv = av_frame_alloc())) { free(f); f = NULL; }
    return f;
}

void tgl_swframe_drop(tgl_swframe *f)
{
    if (!f) return;
    av_frame_unref(f->priv);
    memset(f->plane, 0, sizeof f->plane);
    f->width = f->height = 0;
}

void tgl_swframe_free(tgl_swframe *f)
{
    AVFrame *a;
    if (!f) return;
    a = f->priv;
    av_frame_free(&a);
    free(f);
}

tgl_swdec *tgl_swdec_open(const uint8_t *avcc, size_t n, int max_mbs)
{
    const AVCodec *codec;
    tgl_swdec *d;
    if (!avcc || n < 7 || n > 4096 || avcc[0] != 1 || max_mbs <= 0 || max_mbs > 8192) return NULL;
    av_log_set_level(AV_LOG_QUIET);
    codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    d = calloc(1, sizeof *d);
    if (!codec || !d) { free(d); return NULL; }
    d->ctx = avcodec_alloc_context3(codec);
    d->pkt = av_packet_alloc();
    d->frame = av_frame_alloc();
    if (!d->ctx || !d->pkt || !d->frame) goto fail;
    d->ctx->extradata = av_mallocz(n + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!d->ctx->extradata) goto fail;
    memcpy(d->ctx->extradata, avcc, n);
    d->ctx->extradata_size = (int)n;
    d->ctx->thread_count = 1;
    /* libavcodec checks the coded size with a margin of its own for alignment: allow one more macroblock each way */
    d->ctx->max_pixels = (int64_t)(max_mbs + 2 * 128 + 1) * 256;
    if (avcodec_open2(d->ctx, codec, NULL) < 0) goto fail;
    return d;
fail:
    tgl_swdec_close(d);
    return NULL;
}

void tgl_swdec_close(tgl_swdec *d)
{
    if (!d) return;
    avcodec_free_context(&d->ctx);
    av_packet_free(&d->pkt);
    av_frame_free(&d->frame);
    free(d->buf);
    free(d);
}

static int map_error(int r) { return r == AVERROR(ENOMEM) ? TGL_ERR_MEM : TGL_ERR_PROTO; }

int tgl_swdec_send(tgl_swdec *d, const uint8_t *p, size_t n, int64_t pts, int pace)
{
    int r;
    if (!d) return TGL_ERR_PROTO;
    if (!p || !n) {
        r = avcodec_send_packet(d->ctx, NULL);
        return r < 0 && r != AVERROR_EOF ? map_error(r) : TGL_OK;
    }
    if (n > TGL_MP4_MAX_VSAMPLE) return TGL_ERR_PROTO;
    if (n + AV_INPUT_BUFFER_PADDING_SIZE > d->cap) {
        size_t cap = n + AV_INPUT_BUFFER_PADDING_SIZE + 4096;
        uint8_t *b = realloc(d->buf, cap);
        if (!b) return TGL_ERR_MEM;
        d->buf = b;
        d->cap = cap;
    }
    memcpy(d->buf, p, n);
    memset(d->buf + n, 0, AV_INPUT_BUFFER_PADDING_SIZE);
    d->ctx->skip_frame = pace >= TGL_PACE_NONREF ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
    d->ctx->skip_loop_filter = pace >= TGL_PACE_NOFILTER ? AVDISCARD_ALL : AVDISCARD_DEFAULT;
    d->pkt->data = d->buf;                         /* not reference counted: the decoder copies what it keeps */
    d->pkt->size = (int)n;
    d->pkt->pts = pts;
    r = avcodec_send_packet(d->ctx, d->pkt);
    d->pkt->data = NULL;
    d->pkt->size = 0;
    return r < 0 ? map_error(r) : TGL_OK;
}

int tgl_swdec_receive(tgl_swdec *d, tgl_swframe *f)
{
    AVFrame *a;
    int r, i;
    if (!d || !f) return TGL_ERR_PROTO;
    tgl_swframe_drop(f);
    r = avcodec_receive_frame(d->ctx, d->frame);
    if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) return 0;
    if (r < 0) return map_error(r);
    a = d->frame;
    if ((a->format != AV_PIX_FMT_YUV420P && a->format != AV_PIX_FMT_YUVJ420P) || a->width < 2 || a->height < 2 ||
        a->linesize[0] < a->width || a->linesize[1] < (a->width + 1) / 2 || a->linesize[2] < (a->width + 1) / 2) {
        av_frame_unref(a);
        return TGL_ERR_PROTO;
    }
    f->full_range = a->format == AV_PIX_FMT_YUVJ420P || a->color_range == AVCOL_RANGE_JPEG;
    f->bt709 = a->colorspace == AVCOL_SPC_BT709;
    f->sar_num = a->sample_aspect_ratio.num > 0 && a->sample_aspect_ratio.den > 0 ? a->sample_aspect_ratio.num : 1;
    f->sar_den = a->sample_aspect_ratio.num > 0 && a->sample_aspect_ratio.den > 0 ? a->sample_aspect_ratio.den : 1;
    f->pts = a->pts;
    f->width = a->width;
    f->height = a->height;
    av_frame_move_ref(f->priv, a);
    a = f->priv;
    for (i = 0; i < 3; i++) { f->plane[i] = a->data[i]; f->stride[i] = a->linesize[i]; }
    return 1;
}

void tgl_swdec_flush(tgl_swdec *d)
{
    if (d) avcodec_flush_buffers(d->ctx);
}
