/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* HEIC pictures for a system that cannot read them: the container is read by tgl_heif, each tile is decoded on its own by the HEVC
 * decoder (libavcodec) and averaged straight into a picture no larger than asked for, so memory does not grow with the camera's
 * megapixels: one tile's frames, one band of sums and the result (about 20 MB in all for a 12 MP photo at 2048 points).
 * Any thread; no global state besides the library's log level. A decode takes seconds on an old device: pass a `cancelled`. */
#ifndef TGL_HEIC_H
#define TGL_HEIC_H
#include <stddef.h>
#include <stdint.h>

typedef struct tgl_heic_ctl_s {
    int (*cancelled)(void *ctx);                     /* asked before every tile; may be NULL */
    void (*progress)(void *ctx, int done, int total);/* after every tile; may be NULL */
    void *ctx;
} tgl_heic_ctl;

/* Size of the picture as shown (after rotation), without decoding anything. TGL_OK or tgl_heif_parse's codes. */
int tgl_heic_size(const uint8_t *file, size_t n, int *w, int *h);
/* The picture as shown, its longer side at most max_side (never enlarged): *rgba is malloc'ed w * h * 4 (R, G, B, 255), the caller
 * frees it. TGL_OK, tgl_heif_parse's codes, TGL_ERR_UNSUPPORTED (10 bit, 4:2:2, 4:4:4), TGL_ERR_PROTO (the decoder refused a
 * tile), TGL_ERR_MEM, TGL_ERR_INTERRUPTED (cancelled). */
int tgl_heic_render(const uint8_t *file, size_t n, int max_side, const tgl_heic_ctl *ctl, uint8_t **rgba, int *w, int *h);
#endif
