/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_webp.h"
#include "tgl_common.h"
#include <stdlib.h>
#include <string.h>
#include <webp/decode.h>

int tgl_webp_sniff(const uint8_t *d, size_t n)
{
    return d && n >= 16 && memcmp(d, "RIFF", 4) == 0 && memcmp(d + 8, "WEBP", 4) == 0;
}

int tgl_webp_probe(const uint8_t *d, size_t n, int *w, int *h, int *has_alpha)
{
    WebPBitstreamFeatures f;
    if (w) *w = 0;
    if (h) *h = 0;
    if (has_alpha) *has_alpha = 0;
    if (!d || n == 0)
        return TGL_WEBP_ERR_FORMAT;
    if (n > TGL_WEBP_MAX_BYTES)
        return TGL_WEBP_ERR_LIMIT;
    if (!tgl_webp_sniff(d, n))
        return TGL_WEBP_ERR_FORMAT;
    memset(&f, 0, sizeof f);
    if (WebPGetFeatures(d, n, &f) != VP8_STATUS_OK)
        return TGL_WEBP_ERR_FORMAT;
    if (f.has_animation)
        return TGL_WEBP_ERR_ANIMATED;
    if (f.width <= 0 || f.height <= 0 || f.width > TGL_WEBP_MAX_DIM || f.height > TGL_WEBP_MAX_DIM ||
        (int64_t)f.width * f.height > TGL_WEBP_MAX_PIXELS)
        return TGL_WEBP_ERR_LIMIT;
    if (w) *w = f.width;
    if (h) *h = f.height;
    if (has_alpha) *has_alpha = f.has_alpha ? 1 : 0;
    return TGL_OK;
}

int tgl_webp_decode(const uint8_t *d, size_t n, uint8_t **rgba, int *w, int *h)
{
    WebPDecoderConfig cfg;
    int cw, ch, rc;
    uint8_t *px;
    size_t bytes;
    if (rgba) *rgba = NULL;
    if (!rgba || !w || !h)
        return TGL_ERR_ARG;
    *w = *h = 0;
    rc = tgl_webp_probe(d, n, &cw, &ch, NULL);
    if (rc != TGL_OK)
        return rc;
    bytes = (size_t)cw * (size_t)ch * 4;
    px = (uint8_t *)malloc(bytes);
    if (!px)
        return TGL_ERR_MEM;
    if (!WebPInitDecoderConfig(&cfg)) {
        free(px);
        return TGL_WEBP_ERR_FORMAT;
    }
    /* The decoder writes into our buffer (external memory) and cannot grow it: a wrong size inside the file cannot overrun it. */
    cfg.output.colorspace = MODE_rgbA;
    cfg.output.is_external_memory = 1;
    cfg.output.u.RGBA.rgba = px;
    cfg.output.u.RGBA.stride = cw * 4;
    cfg.output.u.RGBA.size = bytes;
    cfg.output.width = cw; cfg.output.height = ch;
    cfg.options.use_threads = 0;
    if (WebPDecode(d, n, &cfg) != VP8_STATUS_OK) {
        WebPFreeDecBuffer(&cfg.output);
        free(px);
        return TGL_WEBP_ERR_FORMAT;
    }
    WebPFreeDecBuffer(&cfg.output);        /* external memory: only resets the structure, px stays ours */
    *rgba = px; *w = cw; *h = ch;
    return TGL_OK;
}
