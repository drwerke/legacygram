/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_jpeg.h"
#include "tgl_common.h"
#include <stdlib.h>
#include <string.h>

/* One pass over the segments. When out != NULL the kept bytes are written there (out has room for n bytes: we never write more
 * than we read). *meta is set when something droppable was seen. */
static int walk(const uint8_t *in, size_t n, uint8_t *out, size_t *outn, int *w, int *h, int *meta)
{
    size_t p = 2, o = 0;
    int have_sof = 0, have_sos = 0, ww = 0, hh = 0;
    if (n < 4 || in[0] != 0xff || in[1] != 0xd8)
        return TGL_ERR_ARG;
    if (out) { out[0] = 0xff; out[1] = 0xd8; o = 2; }
    for (;;) {
        unsigned m;
        size_t len, seg;
        int keep = 1;
        while (p < n && in[p] == 0xff && p + 1 < n && in[p + 1] == 0xff)
            p++;                                           /* fill bytes */
        if (p + 2 > n || in[p] != 0xff)
            return TGL_ERR_ARG;
        m = in[p + 1];
        if (m == 0xd9) {                                   /* EOI */
            if (!have_sof || !have_sos)
                return TGL_ERR_ARG;
            if (out) { out[o++] = 0xff; out[o++] = 0xd9; }
            if (p + 2 != n)
                *meta = 1;                                 /* trailing bytes (appended thumbnails, MPF data, ...) */
            if (outn) *outn = o;
            if (w) *w = ww;
            if (h) *h = hh;
            return TGL_OK;
        }
        if (m == 0x00 || m == 0x01 || m == 0xd8 || (m >= 0xd0 && m <= 0xd7) || m == 0xff)
            return TGL_ERR_ARG;                            /* markers without a length cannot appear between segments */
        if (p + 4 > n)
            return TGL_ERR_ARG;
        len = ((size_t)in[p + 2] << 8) | in[p + 3];
        if (len < 2 || p + 2 + len > n)
            return TGL_ERR_ARG;
        seg = 2 + len;
        if (m >= 0xe0 && m <= 0xef) {                      /* APPn */
            keep = 0;
            if (m == 0xe0 && !have_sof && len == 16 && memcmp(in + p + 4, "JFIF\0", 5) == 0 && in[p + 4 + 12] == 0 && in[p + 4 + 13] == 0)
                keep = 1;                                  /* plain JFIF header, no thumbnail */
            else
                *meta = 1;
        } else if (m == 0xfe) {                            /* COM */
            keep = 0;
            *meta = 1;
        } else if (m == 0xc0 || m == 0xc1 || m == 0xc2) {  /* SOF */
            if (have_sof || len < 8 || in[p + 4] != 8 || (in[p + 9] != 1 && in[p + 9] != 3) || len != 8u + 3u * in[p + 9])
                return TGL_ERR_ARG;
            hh = (in[p + 5] << 8) | in[p + 6];
            ww = (in[p + 7] << 8) | in[p + 8];
            if (ww == 0 || hh == 0)
                return TGL_ERR_ARG;
            have_sof = 1;
        } else if ((m >= 0xc3 && m <= 0xcf && m != 0xc4 && m != 0xc8 && m != 0xcc) || m == 0xdc || m == 0xdf) {
            return TGL_ERR_ARG;                            /* lossless, arithmetic, hierarchical: not what we send */
        }
        if (keep && out) {
            memcpy(out + o, in + p, seg);
            o += seg;
        }
        p += seg;
        if (m == 0xda) {                                   /* SOS: entropy coded data up to the next real marker */
            if (!have_sof)
                return TGL_ERR_ARG;
            have_sos = 1;
            for (;;) {
                size_t q = p;
                while (q + 1 < n && !(in[q] == 0xff && in[q + 1] != 0x00 && !(in[q + 1] >= 0xd0 && in[q + 1] <= 0xd7) && in[q + 1] != 0xff))
                    q++;
                if (q + 1 >= n)
                    return TGL_ERR_ARG;                    /* ran off the end: no EOI */
                if (out) {
                    memcpy(out + o, in + p, q - p);
                    o += q - p;
                }
                p = q;
                break;
            }
        }
    }
}

int tgl_jpeg_sanitize(const uint8_t *in, size_t n, uint8_t **out, size_t *outn, int *w, int *h)
{
    uint8_t *o;
    size_t on = 0;
    int meta = 0, rc;
    if (!in || !out || !outn)
        return TGL_ERR_ARG;
    *out = NULL; *outn = 0;
    o = (uint8_t *)malloc(n ? n : 1);
    if (!o)
        return TGL_ERR_MEM;
    rc = walk(in, n, o, &on, w, h, &meta);
    if (rc != TGL_OK) {
        free(o);
        return rc;
    }
    *out = o; *outn = on;
    return TGL_OK;
}

int tgl_jpeg_has_metadata(const uint8_t *in, size_t n)
{
    int meta = 0;
    if (!in || walk(in, n, NULL, NULL, NULL, NULL, &meta) != TGL_OK)
        return -1;
    return meta;
}
