/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_gif.h"
#include "tgl_common.h"
#include <string.h>

static int le16(const uint8_t *p) { return p[0] | (p[1] << 8); }

/* Skips the data sub-blocks starting at *at, up to and including the zero one. 0 when the file ends inside them. */
static int skip_blocks(const uint8_t *p, size_t n, size_t *at)
{
    size_t i = *at;
    for (;;) {
        size_t len;
        if (i >= n)
            return 0;
        len = p[i++];
        if (!len)
            break;
        if (len > n - i)
            return 0;
        i += len;
    }
    *at = i;
    return 1;
}

static int size_ok(int w, int h)
{
    return w > 0 && h > 0 && w <= TGL_GIF_MAX_SIDE && h <= TGL_GIF_MAX_SIDE && (long)w * h <= TGL_GIF_MAX_PIXELS;
}

int tgl_gif_scan(const uint8_t *p, size_t n, tgl_gif_info *out)
{
    size_t i = 13;
    int w, h, frames = 0;
    if (out)
        memset(out, 0, sizeof *out);
    if (!p || !out || n < 13 || n > TGL_GIF_MAX_BYTES || (memcmp(p, "GIF87a", 6) != 0 && memcmp(p, "GIF89a", 6) != 0))
        return TGL_ERR_PROTO;
    w = le16(p + 6); h = le16(p + 8);
    if (!size_ok(w, h))
        return TGL_ERR_PROTO;
    if (p[10] & 0x80)
        i += (size_t)3 << ((p[10] & 7) + 1);
    if (i > n)
        return TGL_ERR_PROTO;
    while (i < n) {
        unsigned tag = p[i++];
        if (tag == 0x3B)
            break;
        if (tag == 0x21) {                          /* extension: label, sub-blocks */
            if (i >= n)
                return TGL_ERR_PROTO;
            i++;
        } else if (tag == 0x2C) {                   /* a frame: descriptor, local colours, code size, sub-blocks */
            int left, top, fw, fh, packed;
            if (n - i < 9)
                return TGL_ERR_PROTO;
            left = le16(p + i); top = le16(p + i + 2); fw = le16(p + i + 4); fh = le16(p + i + 6);
            packed = p[i + 8];
            i += 9;
            /* a frame may stick out of the canvas (seen in real files) but not beyond what we would hold */
            if (!size_ok(fw, fh) || left + fw > TGL_GIF_MAX_SIDE || top + fh > TGL_GIF_MAX_SIDE)
                return TGL_ERR_PROTO;
            if (packed & 0x80) {
                size_t pal = (size_t)3 << ((packed & 7) + 1);
                if (pal > n - i)
                    return TGL_ERR_PROTO;
                i += pal;
            }
            if (i >= n)
                return TGL_ERR_PROTO;
            i++;                                    /* LZW minimum code size */
            if (++frames > TGL_GIF_MAX_FRAMES)
                return TGL_ERR_PROTO;
        } else {
            return TGL_ERR_PROTO;
        }
        if (!skip_blocks(p, n, &i))
            return TGL_ERR_PROTO;
    }
    if (!frames)
        return TGL_ERR_PROTO;
    out->width = w; out->height = h; out->frames = frames;
    return TGL_OK;
}

int tgl_gif_delay_ms(double s)
{
    if (!(s >= 0.0199))                             /* NaN fails too; 0.0199: 20 ms as a float must count as 20 ms */
        return 100;
    return s >= 10 ? 10000 : (int)(s * 1000 + 0.5);
}

void tgl_gif_fit(int w, int h, int max_side, int *dw, int *dh)
{
    int64_t x = w > 0 ? w : 1, y = h > 0 ? h : 1, m = max_side > 0 ? max_side : 1;
    if (x > m || y > m) {
        if (x >= y) { y = (y * m + x / 2) / x; x = m; }
        else { x = (x * m + y / 2) / y; y = m; }
    }
    *dw = x > 0 ? (int)x : 1;
    *dh = y > 0 ? (int)y : 1;
}

int tgl_gif_window(int dw, int dh, size_t budget)
{
    size_t frame, k;
    if (dw <= 0 || dh <= 0 || dw > TGL_GIF_MAX_SIDE || dh > TGL_GIF_MAX_SIDE)
        return 1;
    frame = (size_t)dw * (size_t)dh * 4;
    k = budget / frame;
    return k < 2 ? 1 : k > 8 ? 8 : (int)k;
}

int tgl_gif_auto_download(int64_t size) { return size > 0 && size <= TGL_GIF_AUTO_BYTES; }
