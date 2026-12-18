/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* WebP decoding for stickers: a thin, strict wrapper over libwebp (decoder only, built by ios/tools/build_webp.sh).
 *
 * Why a wrapper: the bytes come from other people (any chat can send a sticker), so nothing reaches libwebp before these checks:
 * the input is at most TGL_WEBP_MAX_BYTES, the header must be a still WebP (animated files are refused: stickers are not animated
 * WebP, Lottie and video stickers are other mime types), each side at most TGL_WEBP_MAX_DIM and the area at most TGL_WEBP_MAX_PIXELS,
 * all BEFORE any pixel memory is allocated. The output is the one thing the UI needs: 8-bit RGBA with PREMULTIPLIED alpha (what
 * CoreGraphics wants with kCGImageAlphaPremultipliedLast), tightly packed (stride = 4 * width), malloc'ed, owned by the caller.
 * Nothing is logged and no file is written. Not thread-safe beyond what libwebp promises (it is: no global state is changed). */
#ifndef TGL_WEBP_H
#define TGL_WEBP_H
#include <stddef.h>
#include <stdint.h>

#define TGL_WEBP_MAX_BYTES  (512 << 10)
#define TGL_WEBP_MAX_DIM    512
#define TGL_WEBP_MAX_PIXELS (512 * 512)

enum {
    TGL_WEBP_ERR_FORMAT = -70,     /* not a (complete, valid) still WebP */
    TGL_WEBP_ERR_LIMIT = -71,      /* input, side or area over the limits above */
    TGL_WEBP_ERR_ANIMATED = -72    /* animated WebP (refused on purpose) */
};

/* Looks at the header only (no pixels are decoded or allocated). TGL_OK and *w, *h, *has_alpha (each may be NULL), or an error. */
int tgl_webp_probe(const uint8_t *data, size_t n, int *w, int *h, int *has_alpha);
/* Decodes to premultiplied RGBA. TGL_OK: *rgba (malloc'ed, 4*w*h bytes), *w, *h. On error nothing is returned. TGL_ERR_MEM on no memory. */
int tgl_webp_decode(const uint8_t *data, size_t n, uint8_t **rgba, int *w, int *h);
/* True when the first bytes look like a WebP container (RIFF....WEBP). Used by the media loader to accept a downloaded file. */
int tgl_webp_sniff(const uint8_t *data, size_t n);
#endif
