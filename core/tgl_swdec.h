/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The CPU fallback for received videos the hardware decoder refuses: H.264 (up to High profile, 8 bit 4:2:0) through libavcodec
 * (ios/tools/build_ffmpeg.sh; the HEVC decoder built beside it is for HEIC pictures only, tgl_heic.c). The pictures are hostile input: the size is capped before anything is
 * allocated for it, and only 4:2:0 8-bit pictures come out. No threads, no I/O, no logging; one decoder is used by one thread. */
#ifndef TGL_SWDEC_H
#define TGL_SWDEC_H
#include <stddef.h>
#include <stdint.h>

typedef struct tgl_swdec tgl_swdec;

/* A decoded picture: a reference to the decoder's own buffers (no copy). Allocated once and reused. */
typedef struct {
    const uint8_t *plane[3];          /* Y, U, V */
    int stride[3];
    int width, height;                /* of Y; U and V are half, rounded up */
    int full_range;                   /* 0: video range */
    int bt709;                        /* 0: BT.601 */
    int sar_num, sar_den;             /* shape of a pixel, 1/1 when unknown */
    int64_t pts;                      /* what was given to tgl_swdec_send with this picture */
    void *priv;
} tgl_swframe;

tgl_swframe *tgl_swframe_new(void);
void tgl_swframe_drop(tgl_swframe *f);         /* lets go of the picture, keeps the holder */
void tgl_swframe_free(tgl_swframe *f);

/* avcc: the AVCDecoderConfigurationRecord of the file. max_mbs: macroblocks of the largest picture accepted. NULL on failure. */
tgl_swdec *tgl_swdec_open(const uint8_t *avcc, size_t n, int max_mbs);
void tgl_swdec_close(tgl_swdec *d);
/* One MP4 sample (length prefixed NAL units), or NULL / 0 at the end of the stream. pace: TGL_PACE_* of tgl_mp4.h.
 * TGL_OK, TGL_ERR_PROTO (this sample is damaged: go on with the next), TGL_ERR_MEM. */
int tgl_swdec_send(tgl_swdec *d, const uint8_t *p, size_t n, int64_t pts, int pace);
/* 1: f holds the next picture in presentation order; 0: give more samples (or the drain is complete); < 0: TGL_ERR_*. */
int tgl_swdec_receive(tgl_swdec *d, tgl_swframe *f);
/* Forgets every picture, for a seek. */
void tgl_swdec_flush(tgl_swdec *d);
#endif
