/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_h264rtp.h"
#include <string.h>

enum { NAL_IDR = 5, NAL_SPS = 7, NAL_PPS = 8, NAL_STAPA = 24, NAL_FUA = 28 };

int tgl_h264_next(const uint8_t *p, size_t n, int prefix, size_t *pos, const uint8_t **nal, size_t *len)
{
    size_t l = 0;
    int i;
    if (!p || (prefix != 1 && prefix != 2 && prefix != 4) || *pos > n) return -1;
    if (*pos == n) return 0;
    if (n - *pos < (size_t)prefix) return -1;
    for (i = 0; i < prefix; i++) l = (l << 8) | p[*pos + (size_t)i];
    *pos += (size_t)prefix;
    if (l == 0 || l > n - *pos) return -1;
    *nal = p + *pos; *len = l; *pos += l;
    return 1;
}

/* ------------------------------------------------------------------ send */
static int sets_fit(const tgl_h264_params *ps, size_t max)
{
    return ps && ps->sps_n > 0 && ps->pps_n > 0 && ps->sps_n <= TGL_H264_MAX_SET && ps->pps_n <= TGL_H264_MAX_SET &&
           (size_t)(5 + ps->sps_n + ps->pps_n) <= max;
}

int tgl_h264_pk_init(tgl_h264_pk *k, const uint8_t *frame, size_t n, int prefix, const tgl_h264_params *ps, size_t max)
{
    size_t pos = 0, len = 0;
    const uint8_t *nal = NULL;
    int r, count = 0, idr = 0, own = 0;
    memset(k, 0, sizeof *k);
    if (max < 8) return 0;
    while ((r = tgl_h264_next(frame, n, prefix, &pos, &nal, &len)) == 1) {
        int t = nal[0] & 0x1f;
        if (t == 0 || t >= NAL_STAPA) return 0;                 /* those numbers are packet types: not a NAL unit of a stream */
        if (t == NAL_IDR) idr = 1;
        if (t == NAL_SPS) own = 1;                              /* the encoder put the sets in the frame itself */
        count += len <= max ? 1 : (int)((len - 1 + max - 3) / (max - 2));
    }
    if (r < 0 || !count) return 0;
    k->frame = frame; k->n = n; k->prefix = prefix; k->ps = ps;
    k->sets_due = idr && !own && sets_fit(ps, max);
    return count + k->sets_due;
}

size_t tgl_h264_pk_next(tgl_h264_pk *k, uint8_t *out, size_t max, int *last)
{
    size_t out_n;
    if (!k->frame) return 0;
    *last = 0;
    if (k->sets_due) {
        const tgl_h264_params *s = k->ps;
        k->sets_due = 0;
        out[0] = NAL_STAPA | (s->sps[0] & 0x60);
        out[1] = 0; out[2] = (uint8_t)s->sps_n; memcpy(out + 3, s->sps, (size_t)s->sps_n);
        out_n = 3 + (size_t)s->sps_n;
        out[out_n] = 0; out[out_n + 1] = (uint8_t)s->pps_n; memcpy(out + out_n + 2, s->pps, (size_t)s->pps_n);
        return out_n + 2 + (size_t)s->pps_n;
    }
    if (!k->nal && tgl_h264_next(k->frame, k->n, k->prefix, &k->pos, &k->nal, &k->len) != 1) return 0;
    if (k->len <= max) {
        memcpy(out, k->nal, k->len);
        out_n = k->len;
        k->nal = NULL;
    } else {                                                    /* FU-A: the header byte of the unit is split over two */
        size_t first = k->off == 0, room = max - 2, left;
        if (first) k->off = 1;
        left = k->len - k->off;
        if (first && left <= room) room = left - 1;             /* one fragment with both S and E is not allowed */
        if (left < room) room = left;
        out[0] = (uint8_t)((k->nal[0] & 0xe0) | NAL_FUA);
        out[1] = (uint8_t)((k->nal[0] & 0x1f) | (first ? 0x80 : 0) | (room == left ? 0x40 : 0));
        memcpy(out + 2, k->nal + k->off, room);
        out_n = 2 + room;
        k->off += room;
        if (k->off == k->len) { k->nal = NULL; k->off = 0; }
    }
    *last = !k->nal && k->pos == k->n;
    return out_n;
}

/* ------------------------------------------------------------------ receive */
static int plain_type(int t) { return t >= 1 && t < NAL_STAPA; }

int tgl_h264_peek(const uint8_t *p, size_t n, int *opens)
{
    int t;
    if (opens) *opens = 0;
    if (!p || n < 1 || (p[0] & 0x80)) return -1;                /* the forbidden bit */
    t = p[0] & 0x1f;
    if (plain_type(t)) { if (opens) *opens = t == NAL_SPS ? 2 : t == NAL_IDR; return 0; }
    if (t == NAL_STAPA) {
        size_t i = 1;
        int units = 0;
        while (i < n) {
            size_t l;
            if (n - i < 2) return -1;
            l = (size_t)(p[i] << 8 | p[i + 1]);
            i += 2;
            if (!l || l > n - i || !plain_type(p[i] & 0x1f) || (p[i] & 0x80)) return -1;
            if (opens && (p[i] & 0x1f) == NAL_SPS) *opens = 2;
            if (opens && !*opens && (p[i] & 0x1f) == NAL_IDR) *opens = 1;
            i += l; units++;
        }
        return units ? 0 : -1;
    }
    if (t == NAL_FUA) {
        if (n < 3 || !plain_type(p[1] & 0x1f) || (p[1] & 0xc0) == 0xc0) return -1;
        if (opens) *opens = (p[1] & 0x80) && (p[1] & 0x1f) == NAL_IDR;
        return 0;
    }
    return -1;                                                  /* STAP-B, MTAP, FU-B belong to the interleaved mode */
}

static void wr32(uint8_t *p, size_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

static int add_nal(uint8_t *out, size_t cap, size_t *len, const uint8_t *nal, size_t n)
{
    if (*len > cap || cap - *len < 4 + n) return -1;
    wr32(out + *len, n);
    memcpy(out + *len + 4, nal, n);
    *len += 4 + n;
    return 0;
}

int tgl_h264_append(const uint8_t *p, size_t n, uint8_t *out, size_t cap, size_t *len, size_t *fu)
{
    int t;
    if (tgl_h264_peek(p, n, NULL) != 0) return -1;
    t = p[0] & 0x1f;
    if (t == NAL_FUA) {
        if (p[1] & 0x80) {
            uint8_t h = (uint8_t)((p[0] & 0xe0) | (p[1] & 0x1f));
            if (*fu != (size_t)-1) return -1;
            *fu = *len;
            if (add_nal(out, cap, len, &h, 1) != 0) return -1;
        } else if (*fu == (size_t)-1) return -1;
        if (cap - *len < n - 2) return -1;
        memcpy(out + *len, p + 2, n - 2);
        *len += n - 2;
        if (p[1] & 0x40) { wr32(out + *fu, *len - *fu - 4); *fu = (size_t)-1; }
        return 0;
    }
    if (*fu != (size_t)-1) return -1;                           /* another unit inside a fragmented one */
    if (t == NAL_STAPA) {
        size_t i = 1;
        while (i < n) {                                         /* peek has checked every length */
            size_t l = (size_t)(p[i] << 8 | p[i + 1]);
            if (add_nal(out, cap, len, p + i + 2, l) != 0) return -1;
            i += 2 + l;
        }
        return 0;
    }
    return add_nal(out, cap, len, p, n);
}

int tgl_h264_is_idr(const uint8_t *p, size_t n)
{
    size_t pos = 0, len;
    const uint8_t *nal;
    while (tgl_h264_next(p, n, 4, &pos, &nal, &len) == 1) if ((nal[0] & 0x1f) == NAL_IDR) return 1;
    return 0;
}

size_t tgl_h264_take_sets(uint8_t *p, size_t n, tgl_h264_params *ps, int *changed)
{
    size_t pos = 0, len, out = 0;
    const uint8_t *nal;
    int r;
    *changed = 0;
    while ((r = tgl_h264_next(p, n, 4, &pos, &nal, &len)) == 1) {
        int t = nal[0] & 0x1f;
        if (t == NAL_SPS || t == NAL_PPS) {
            uint8_t *dst = t == NAL_SPS ? ps->sps : ps->pps;
            int *dn = t == NAL_SPS ? &ps->sps_n : &ps->pps_n;
            if (len > TGL_H264_MAX_SET) return 0;
            if (*dn != (int)len || memcmp(dst, nal, len) != 0) { memcpy(dst, nal, len); *dn = (int)len; *changed = 1; }
        } else {
            memmove(p + out, nal - 4, len + 4);
            out += len + 4;
        }
    }
    return r < 0 ? 0 : out;
}

size_t tgl_h264_avcc_build(const tgl_h264_params *ps, uint8_t *out, size_t cap)
{
    size_t need, i;
    if (ps->sps_n < 4 || ps->pps_n < 1 || ps->sps_n > TGL_H264_MAX_SET || ps->pps_n > TGL_H264_MAX_SET) return 0;
    need = 11 + (size_t)ps->sps_n + (size_t)ps->pps_n;
    if (cap < need) return 0;
    out[0] = 1; out[1] = ps->sps[1]; out[2] = ps->sps[2]; out[3] = ps->sps[3];
    out[4] = 0xff;                                              /* 4-byte lengths */
    out[5] = 0xe1; out[6] = 0; out[7] = (uint8_t)ps->sps_n; memcpy(out + 8, ps->sps, (size_t)ps->sps_n);
    i = 8 + (size_t)ps->sps_n;
    out[i] = 1; out[i + 1] = 0; out[i + 2] = (uint8_t)ps->pps_n; memcpy(out + i + 3, ps->pps, (size_t)ps->pps_n);
    return need;
}

int tgl_h264_avcc_parse(const uint8_t *p, size_t n, tgl_h264_params *ps)
{
    size_t i = 6, l;
    int k, count;
    memset(ps, 0, sizeof *ps);
    if (!p || n < 7 || p[0] != 1) return 0;
    count = p[5] & 0x1f;
    for (k = 0; k < count; k++) {
        if (n - i < 2) return 0;
        l = (size_t)(p[i] << 8 | p[i + 1]); i += 2;
        if (!l || l > n - i || l > TGL_H264_MAX_SET) return 0;
        if (!ps->sps_n) { memcpy(ps->sps, p + i, l); ps->sps_n = (int)l; }
        i += l;
    }
    if (i >= n) return 0;
    count = p[i++];
    for (k = 0; k < count; k++) {
        if (n - i < 2) return 0;
        l = (size_t)(p[i] << 8 | p[i + 1]); i += 2;
        if (!l || l > n - i || l > TGL_H264_MAX_SET) return 0;
        if (!ps->pps_n) { memcpy(ps->pps, p + i, l); ps->pps_n = (int)l; }
        i += l;
    }
    if (!ps->sps_n || !ps->pps_n || (p[4] & 3) == 2) return 0;
    return (p[4] & 3) + 1;
}

/* ------------------------------------------------------------------ SPS */
typedef struct { uint8_t d[TGL_H264_MAX_SET]; size_t n, bit; int bad; } bits;

static unsigned u(bits *b, int k)
{
    unsigned v = 0;
    while (k-- > 0) {
        if (b->bit >= b->n * 8) { b->bad = 1; return 0; }
        v = (v << 1) | ((b->d[b->bit / 8] >> (7 - b->bit % 8)) & 1);
        b->bit++;
    }
    return v;
}
static unsigned ue(bits *b)
{
    int z = 0;
    while (!u(b, 1)) if (b->bad || ++z > 24) { b->bad = 1; return 0; }
    return (1u << z) - 1 + u(b, z);
}

int tgl_h264_sps_size(const uint8_t *sps, size_t n, int *w, int *h)
{
    bits b;
    size_t i;
    unsigned profile, chroma = 1, poc, wm, hm, frames, k, c[4] = { 0, 0, 0, 0 };
    int pw, ph, zeros = 0;
    if (!sps || n < 4 || n > TGL_H264_MAX_SET || (sps[0] & 0x1f) != NAL_SPS) return 0;
    memset(&b, 0, sizeof b);
    for (i = 1; i < n; i++) {                                   /* drop the emulation prevention bytes */
        if (zeros >= 2 && sps[i] == 3) { zeros = 0; continue; }
        zeros = sps[i] ? 0 : zeros + 1;
        b.d[b.n++] = sps[i];
    }
    profile = u(&b, 8); (void)u(&b, 16); (void)ue(&b);
    if (profile >= 100) {
        chroma = ue(&b);
        if (chroma != 1) return 0;
        (void)ue(&b); (void)ue(&b); (void)u(&b, 1);
        if (u(&b, 1)) return 0;                                 /* scaling matrices: nothing we negotiate sends them */
    }
    (void)ue(&b);
    poc = ue(&b);
    if (poc == 0) (void)ue(&b);
    else if (poc == 1) {
        (void)u(&b, 1); (void)ue(&b); (void)ue(&b);
        k = ue(&b);
        if (k > 255) return 0;
        while (k--) (void)ue(&b);
    } else if (poc > 2) return 0;
    (void)ue(&b); (void)u(&b, 1);
    wm = ue(&b) + 1; hm = ue(&b) + 1;
    frames = u(&b, 1);
    if (!frames) (void)u(&b, 1);
    (void)u(&b, 1);
    if (u(&b, 1)) for (k = 0; k < 4; k++) c[k] = ue(&b);
    if (b.bad || wm > 512 || hm > 512) return 0;
    for (k = 0; k < 4; k++) if (c[k] > 4096) return 0;
    pw = (int)(wm * 16) - (int)(2 * (c[0] + c[1]));
    ph = (int)((2 - frames) * hm * 16) - (int)(2 * (2 - frames) * (c[2] + c[3]));
    if (pw < 16 || ph < 16) return 0;
    *w = pw; *h = ph;
    return 1;
}
