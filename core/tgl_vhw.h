/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The hardware H.264 codec of the platform, as the video engine (tgl_video) sees it. The app implements it (TGLVideoHW, over a
 * library loaded at run time), the host tests with a fake. "Picture" is an opaque, reference counted NV12 buffer of the platform.
 *
 * Two backends exist: sessions of the codec library (encode and decode), and the system's file writer, which only encodes
 * (tgl_vwriter). That is why the two are separate capabilities.
 *
 * Every call is synchronous: when it returns, the hardware holds nothing of the caller's and will call nothing back, so a session
 * can be freed at any moment between two calls. Encoder and decoder are each used by one thread at a time. */
#ifndef TGL_VHW_H
#define TGL_VHW_H
#include "tgl_h264rtp.h"

#define TGL_VHW_ENC 1
#define TGL_VHW_DEC 2
enum { TGL_VHW_NONE = 0, TGL_VHW_SESSIONS, TGL_VHW_WRITER };       /* which backend is in use */
typedef struct { int backend, delay_ms; unsigned restarts, stalls; } tgl_vhw_stats;

typedef struct tgl_vhw {
    void *ctx;
    int (*ready)(void *ctx);                    /* TGL_VHW_ENC | TGL_VHW_DEC that can be used (checked at call start) */
    void *(*enc_new)(void *ctx, int w, int h, int fps, int kbps);                                   /* NULL: failed */
    /* One picture of the session's size. out receives the NAL units with 4-byte lengths, without parameter sets; *ps is updated
     * on key pictures. *n = 0 with 0 returned: the encoder dropped the picture. Negative: the session is unusable. */
    int (*enc_encode)(void *enc, void *picture, int force_key, uint8_t *out, size_t cap, size_t *n, tgl_h264_params *ps);
    void (*enc_rate)(void *enc, int kbps);
    void (*enc_free)(void *enc);
    void *(*dec_new)(void *ctx, const uint8_t *avcc, size_t avcc_n, int w, int h);
    /* One access unit (4-byte lengths). *picture is a new reference, or NULL when nothing came out. Negative: unusable. */
    int (*dec_decode)(void *dec, const uint8_t *unit, size_t n, void **picture);
    void (*dec_free)(void *dec);
    void *(*pic_new)(void *ctx, int w, int h);                                                      /* to be filled by us */
    int (*pic_map)(void *picture, int write, uint8_t **y, int *stride_y, uint8_t **uv, int *stride_uv, int *w, int *h);   /* 1: mapped */
    void (*pic_unmap)(void *picture, int write);
    void *(*pic_retain)(void *picture);
    void (*pic_release)(void *picture);
    void (*stats)(void *ctx, tgl_vhw_stats *out);                                                   /* may be NULL */
} tgl_vhw;
#endif
