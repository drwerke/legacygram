/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TL serialisation: write buffer, read cursor, gunzip. Pure C99. */
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <zlib.h>
#include "tgl_tl.h"

/* ---------- scrittura ---------- */

void tgl_w_init(tgl_wbuf *w)
{
    w->data = NULL;
    w->len = 0;
    w->cap = 0;
    w->err = 0;
}

void tgl_w_free(tgl_wbuf *w)
{
    if (w->data) {
        tgl_wipe(w->data, w->cap);
        free(w->data);
    }
    w->data = NULL;
    w->len = 0;
    w->cap = 0;
    w->err = 0;
}

/* Guarantees n free bytes. The old block is zeroed (it may hold secrets). */
static int w_reserve(tgl_wbuf *w, size_t n)
{
    size_t need, ncap;
    uint8_t *nd;
    if (w->err) return -1;
    if (n > SIZE_MAX - w->len) { w->err = TGL_ERR_MEM; return -1; }
    need = w->len + n;
    if (need <= w->cap) return 0;
    ncap = w->cap ? w->cap : 64;
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2) { ncap = need; break; }
        ncap *= 2;
    }
    nd = (uint8_t *)malloc(ncap);
    if (!nd) { w->err = TGL_ERR_MEM; return -1; }
    if (w->len) memcpy(nd, w->data, w->len);
    if (w->data) {
        tgl_wipe(w->data, w->cap);
        free(w->data);
    }
    w->data = nd;
    w->cap = ncap;
    return 0;
}

void tgl_w_raw(tgl_wbuf *w, const void *p, size_t n)
{
    if (w->err) return;
    if (n == 0) return;
    if (!p) { w->err = TGL_ERR_ARG; return; }
    if (w_reserve(w, n)) return;
    memcpy(w->data + w->len, p, n);
    w->len += n;
}

void tgl_w_u32(tgl_wbuf *w, uint32_t v)
{
    uint8_t b[4];
    b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24);
    tgl_w_raw(w, b, 4);
}

void tgl_w_u64(tgl_wbuf *w, uint64_t v)
{
    uint8_t b[8];
    int i;
    for (i = 0; i < 8; i++) b[i] = (uint8_t)(v >> (8 * i));
    tgl_w_raw(w, b, 8);
}

void tgl_w_bytes(tgl_wbuf *w, const void *p, size_t n)
{
    static const uint8_t zero[4] = {0, 0, 0, 0};
    size_t hdr, pad;
    uint8_t h[4];
    if (w->err) return;
    if (n > 0xffffff) { w->err = TGL_ERR_ARG; return; }
    if (n > 0 && !p) { w->err = TGL_ERR_ARG; return; }
    if (n < 254) {
        h[0] = (uint8_t)n;
        hdr = 1;
    } else {
        h[0] = 0xfe;
        h[1] = (uint8_t)n; h[2] = (uint8_t)(n >> 8); h[3] = (uint8_t)(n >> 16);
        hdr = 4;
    }
    pad = (4 - ((hdr + n) & 3)) & 3;
    if (w_reserve(w, hdr + n + pad)) return;
    tgl_w_raw(w, h, hdr);
    tgl_w_raw(w, p, n);
    tgl_w_raw(w, zero, pad);
}

void tgl_w_str(tgl_wbuf *w, const char *s)
{
    if (!s) { if (!w->err) w->err = TGL_ERR_ARG; return; }
    tgl_w_bytes(w, s, strlen(s));
}

/* ---------- lettura ---------- */

void tgl_r_init(tgl_rbuf *r, const void *p, size_t n)
{
    r->err = 0;
    if (!p) {
        r->p = r->end = NULL;
        if (n) r->err = TGL_ERR_ARG;
        return;
    }
    r->p = (const uint8_t *)p;
    r->end = r->p + n;
}

size_t tgl_r_left(const tgl_rbuf *r)
{
    if (!r->p) return 0;
    return (size_t)(r->end - r->p);
}

uint32_t tgl_r_u32(tgl_rbuf *r)
{
    uint32_t v;
    if (r->err) return 0;
    if (tgl_r_left(r) < 4) { r->err = TGL_ERR_PROTO; return 0; }
    v = (uint32_t)r->p[0] | ((uint32_t)r->p[1] << 8) |
        ((uint32_t)r->p[2] << 16) | ((uint32_t)r->p[3] << 24);
    r->p += 4;
    return v;
}

uint64_t tgl_r_u64(tgl_rbuf *r)
{
    uint64_t v = 0;
    int i;
    if (r->err) return 0;
    if (tgl_r_left(r) < 8) { r->err = TGL_ERR_PROTO; return 0; }
    for (i = 0; i < 8; i++) v |= (uint64_t)r->p[i] << (8 * i);
    r->p += 8;
    return v;
}

const uint8_t *tgl_r_raw(tgl_rbuf *r, size_t n)
{
    const uint8_t *q;
    if (r->err) return NULL;
    if (n > tgl_r_left(r)) { r->err = TGL_ERR_PROTO; return NULL; }
    q = r->p;
    r->p += n;
    return q;
}

const uint8_t *tgl_r_bytes(tgl_rbuf *r, size_t *n)
{
    size_t left, hdr, len, pad;
    const uint8_t *q;
    if (n) *n = 0;
    if (r->err) return NULL;
    left = tgl_r_left(r);
    if (left < 1) { r->err = TGL_ERR_PROTO; return NULL; }
    if (r->p[0] < 254) {
        hdr = 1;
        len = r->p[0];
    } else if (r->p[0] == 254) {
        if (left < 4) { r->err = TGL_ERR_PROTO; return NULL; }
        hdr = 4;
        len = (size_t)r->p[1] | ((size_t)r->p[2] << 8) | ((size_t)r->p[3] << 16);
    } else {
        r->err = TGL_ERR_PROTO;   /* 255 riservato */
        return NULL;
    }
    pad = (4 - ((hdr + len) & 3)) & 3;
    /* hdr + len + pad <= 4 + 0xffffff + 3: no overflow */
    if (hdr + len + pad > left) { r->err = TGL_ERR_PROTO; return NULL; }
    q = r->p + hdr;
    r->p += hdr + len + pad;
    if (n) *n = len;
    return q;
}

/* ---------- gunzip ---------- */

int tgl_gunzip(const uint8_t *in, size_t n, size_t max_out, uint8_t **out, size_t *out_n)
{
    z_stream zs;
    uint8_t *buf, *nb;
    size_t cap, len = 0, limit, inpos = 0;
    int rc = TGL_ERR_PROTO, zr;
    if (!out || !out_n || (!in && n)) return TGL_ERR_ARG;
    *out = NULL;
    *out_n = 0;
    /* at most max_out+1 bytes are produced: the +1 tells "exactly max_out" apart from "too much" */
    limit = (max_out == SIZE_MAX) ? SIZE_MAX : max_out + 1;
    cap = (n <= SIZE_MAX / 4) ? n * 4 : n;
    if (cap < 256) cap = 256;
    if (cap > limit) cap = limit;
    if (cap == 0) cap = 1;
    buf = (uint8_t *)malloc(cap);
    if (!buf) return TGL_ERR_MEM;
    memset(&zs, 0, sizeof zs);
    if (inflateInit2(&zs, 15 + 32) != Z_OK) { free(buf); return TGL_ERR_MEM; }
    for (;;) {
        size_t chunk_in = n - inpos, chunk_out = cap - len;
        uInt before_in, before_out;
        if (chunk_in > UINT_MAX) chunk_in = UINT_MAX;
        if (chunk_out > UINT_MAX) chunk_out = UINT_MAX;
        if (chunk_out == 0) {
            /* buffer pieno: crescere o rifiutare */
            if (cap >= limit) { rc = TGL_ERR_PROTO; goto fail; }
            {
                size_t ncap = (cap > SIZE_MAX / 2) ? limit : cap * 2;
                if (ncap > limit) ncap = limit;
                nb = (uint8_t *)realloc(buf, ncap);
                if (!nb) { rc = TGL_ERR_MEM; goto fail; }
                buf = nb;
                cap = ncap;
            }
            continue;
        }
        zs.next_in = (Bytef *)(uintptr_t)(in ? in + inpos : NULL);
        zs.avail_in = (uInt)chunk_in;
        zs.next_out = buf + len;
        zs.avail_out = (uInt)chunk_out;
        before_in = zs.avail_in;
        before_out = zs.avail_out;
        zr = inflate(&zs, Z_NO_FLUSH);
        inpos += before_in - zs.avail_in;
        len += before_out - zs.avail_out;
        if (zr == Z_STREAM_END) break;
        if (zr == Z_MEM_ERROR) { rc = TGL_ERR_MEM; goto fail; }
        if (zr != Z_OK && zr != Z_BUF_ERROR) goto fail;
        if (before_in == zs.avail_in && before_out == zs.avail_out) goto fail;  /* no progress: truncated */
    }
    if (inpos != n) goto fail;           /* byte in coda allo stream */
    if (len > max_out) goto fail;
    inflateEnd(&zs);
    *out = buf;
    *out_n = len;
    return TGL_OK;
fail:
    inflateEnd(&zs);
    tgl_wipe(buf, cap);
    free(buf);
    return rc;
}
