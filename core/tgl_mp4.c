/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_mp4.h"
#include "tgl_common.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    const uint8_t *base;
    tgl_mp4_info *o;
    int boxes;
    int bad;
    int vtrack_done, atrack_done;
} walk_t;

static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static uint64_t be64(const uint8_t *p) { return ((uint64_t)be32(p) << 32) | be32(p + 4); }
static uint32_t be16(const uint8_t *p) { return ((uint32_t)p[0] << 8) | p[1]; }

/* Next box in [pos, end): its type, payload range and the position after it. 0 at the end or on a malformed box (w->bad set). */
static int next_box(walk_t *w, size_t *pos, size_t end, uint32_t *type, size_t *pay, size_t *pay_end)
{
    size_t p = *pos, hdr = 8;
    uint64_t sz;
    if (p >= end)
        return 0;
    if (end - p < 8) { w->bad = 1; return 0; }
    sz = be32(w->base + p);
    *type = be32(w->base + p + 4);
    if (sz == 1) {
        if (end - p < 16) { w->bad = 1; return 0; }
        sz = be64(w->base + p + 8);
        hdr = 16;
    } else if (sz == 0) {
        sz = end - p;                              /* to the end of the parent */
    }
    if (sz < hdr || sz > (uint64_t)(end - p)) { w->bad = 1; return 0; }
    if (++w->boxes > TGL_MP4_MAX_BOXES) { w->bad = 1; return 0; }
    *pay = p + hdr;
    *pay_end = p + (size_t)sz;
    *pos = p + (size_t)sz;
    return 1;
}

static int is_video_fourcc(uint32_t c)
{
    return c == TGL_MP4_FOURCC('a', 'v', 'c', '1') || c == TGL_MP4_FOURCC('a', 'v', 'c', '3') ||
           c == TGL_MP4_FOURCC('h', 'v', 'c', '1') || c == TGL_MP4_FOURCC('h', 'e', 'v', '1') ||
           c == TGL_MP4_FOURCC('m', 'p', '4', 'v') || c == TGL_MP4_FOURCC('v', 'p', '0', '9') ||
           c == TGL_MP4_FOURCC('a', 'v', '0', '1') || c == TGL_MP4_FOURCC('j', 'p', 'e', 'g') ||
           c == TGL_MP4_FOURCC('a', 'p', 'c', 'n') || c == TGL_MP4_FOURCC('a', 'p', 'c', 'h');
}

static void walk(walk_t *w, size_t pos, size_t end, int depth, uint32_t handler);

/* stsd: full box header (4), entry count (4), then sample entries that are themselves boxes. Only the first entry is read. */
static void read_stsd(walk_t *w, size_t pay, size_t end, uint32_t handler)
{
    size_t pos = pay + 8, epay, eend;
    uint32_t type;
    if (end < pay || end - pay < 8 || be32(w->base + pay + 4) == 0)
        return;
    if (!next_box(w, &pos, end, &type, &epay, &eend))
        return;
    if (handler == TGL_MP4_FOURCC('v', 'i', 'd', 'e') || (handler == 0 && is_video_fourcc(type))) {
        if (w->vtrack_done)
            return;
        w->vtrack_done = 1;
        w->o->has_video = 1;
        w->o->video_codec = type;
        /* VisualSampleEntry: 6 reserved + 2 index + 16 predefined + width(2) height(2) + 50 more bytes = 78, then child boxes */
        if (eend - epay >= 78) {
            w->o->width = (int)be16(w->base + epay + 24);
            w->o->height = (int)be16(w->base + epay + 26);
            walk(w, epay + 78, eend, TGL_MP4_MAX_DEPTH - 1, 0);      /* only avcC matters there; the depth cap stops the recursion */
        }
    } else if (handler == TGL_MP4_FOURCC('s', 'o', 'u', 'n')) {
        if (w->atrack_done)
            return;
        w->atrack_done = 1;
        w->o->has_audio = 1;
        w->o->audio_codec = type;
    }
}

static void walk(walk_t *w, size_t pos, size_t end, int depth, uint32_t handler)
{
    uint32_t type;
    size_t pay, pend;
    if (depth > TGL_MP4_MAX_DEPTH) { w->bad = 1; return; }
    while (!w->bad && next_box(w, &pos, end, &type, &pay, &pend)) {
        switch (type) {
        case TGL_MP4_FOURCC('m', 'o', 'o', 'v'):
            w->o->has_moov = 1;
            walk(w, pay, pend, depth + 1, 0);
            break;
        case TGL_MP4_FOURCC('t', 'r', 'a', 'k'):
        case TGL_MP4_FOURCC('m', 'd', 'i', 'a'):
        case TGL_MP4_FOURCC('m', 'i', 'n', 'f'):
        case TGL_MP4_FOURCC('s', 't', 'b', 'l'):
            /* a new trak resets the handler: hdlr of the mdia sets it for the boxes after it */
            walk(w, pay, pend, depth + 1, type == TGL_MP4_FOURCC('t', 'r', 'a', 'k') ? 0 : handler);
            break;
        case TGL_MP4_FOURCC('h', 'd', 'l', 'r'):
            if (pend - pay >= 12)
                handler = be32(w->base + pay + 8);
            break;
        case TGL_MP4_FOURCC('s', 't', 's', 'd'):
            read_stsd(w, pay, pend, handler);
            break;
        case TGL_MP4_FOURCC('a', 'v', 'c', 'C'):
            if (pend - pay >= 4 && w->base[pay] == 1 && !w->o->has_avcc) {
                w->o->has_avcc = 1;
                w->o->avc_profile = w->base[pay + 1];
                w->o->avc_compat = w->base[pay + 2];
                w->o->avc_level = w->base[pay + 3];
            }
            break;
        case TGL_MP4_FOURCC('m', 'v', 'h', 'd'):
            if (pend - pay >= 20) {
                int v = w->base[pay];
                uint64_t ts, dur;
                if (v == 1 && pend - pay >= 32) { ts = be32(w->base + pay + 20); dur = be64(w->base + pay + 24); }
                else if (v == 0) { ts = be32(w->base + pay + 12); dur = be32(w->base + pay + 16); }
                else break;
                if (ts > 0 && dur / ts < 86400 * 365ull)
                    w->o->duration_ms = (int64_t)(dur * 1000 / ts);
            }
            break;
        case TGL_MP4_FOURCC('f', 't', 'y', 'p'):
            if (pend - pay >= 8) {
                w->o->has_ftyp = 1;
                w->o->brand = be32(w->base + pay);
            }
            break;
        default:
            break;
        }
    }
}

int tgl_mp4_probe(const uint8_t *p, size_t n, tgl_mp4_info *out)
{
    walk_t w;
    tgl_mp4_info local;
    tgl_mp4_info *o = out ? out : &local;
    memset(o, 0, sizeof *o);
    if (!p || n < 16)
        return TGL_ERR_PROTO;
    memset(&w, 0, sizeof w);
    w.base = p;
    w.o = o;
    walk(&w, 0, n, 0, 0);
    if (w.bad || !o->has_moov || !o->has_video || o->width <= 0 || o->height <= 0 || o->width > 16384 || o->height > 16384)
        return TGL_ERR_PROTO;
    return TGL_OK;
}

typedef struct { int max_level; int max_w, max_h; int main_ok, high_ok; } caps_t;

static const caps_t *caps(tgl_vdev dev)
{
    static const caps_t c3gs = { 30, 640, 480, 0, 0 };
    static const caps_t ca4 = { 31, 1280, 720, 1, 0 };
    static const caps_t ca5 = { 41, 1920, 1080, 1, 1 };
    return dev == TGL_VDEV_3GS ? &c3gs : dev == TGL_VDEV_A4 ? &ca4 : &ca5;
}

tgl_vplay tgl_video_size_ok(int w, int h, tgl_vdev dev)
{
    const caps_t *c = caps(dev);
    int big = w > h ? w : h, small = w > h ? h : w;
    if (w <= 0 || h <= 0)
        return TGL_VPLAY_OK;                 /* unknown: the real check happens on the file */
    if (big > c->max_w || small > c->max_h || (int64_t)w * h > (int64_t)c->max_w * c->max_h)
        return TGL_VPLAY_SIZE;
    return TGL_VPLAY_OK;
}

tgl_vplay tgl_video_can_play(const tgl_mp4_info *i, tgl_vdev dev)
{
    const caps_t *c = caps(dev);
    if (!i || !i->has_video || !i->has_moov)
        return TGL_VPLAY_NOT_MP4;
    if (i->video_codec != TGL_MP4_FOURCC('a', 'v', 'c', '1') && i->video_codec != TGL_MP4_FOURCC('a', 'v', 'c', '3'))
        return TGL_VPLAY_CODEC;
    if (!i->has_avcc)
        return TGL_VPLAY_NOT_MP4;
    if (i->avc_profile != 66 && !(i->avc_profile == 77 && c->main_ok) && !(i->avc_profile == 100 && c->high_ok))
        return TGL_VPLAY_PROFILE;
    if (i->avc_level > c->max_level)
        return TGL_VPLAY_LEVEL;
    return tgl_video_size_ok(i->width, i->height, dev);
}

tgl_vtry tgl_video_size_verdict(int w, int h, tgl_vdev dev)
{
    int big = w > h ? w : h, small = w > h ? h : w;
    if (tgl_video_size_ok(w, h, dev) == TGL_VPLAY_OK)
        return TGL_VTRY_SURE;
    return big > 1920 || small > 1088 ? TGL_VTRY_NEVER : TGL_VTRY_MAYBE;
}

static int is_avc(uint32_t c) { return c == TGL_MP4_FOURCC('a', 'v', 'c', '1') || c == TGL_MP4_FOURCC('a', 'v', 'c', '3'); }

tgl_vtry tgl_video_verdict(const tgl_mp4_info *i, tgl_vdev dev)
{
    if (tgl_video_can_play(i, dev) == TGL_VPLAY_OK)
        return TGL_VTRY_SURE;
    if (!i || !i->has_video || !i->has_moov)
        return TGL_VTRY_NEVER;
    if (is_avc(i->video_codec)) {
        /* 8-bit 4:2:0 profiles only: 110 (High 10), 122 (4:2:2), 244 and the rest no phone of this age can decode */
        if (!i->has_avcc || (i->avc_profile != 66 && i->avc_profile != 77 && i->avc_profile != 88 && i->avc_profile != 100))
            return TGL_VTRY_NEVER;
    } else if (i->video_codec != TGL_MP4_FOURCC('m', 'p', '4', 'v')) {
        return TGL_VTRY_NEVER;
    }
    return tgl_video_size_verdict(i->width, i->height, dev) == TGL_VTRY_NEVER ? TGL_VTRY_NEVER : TGL_VTRY_MAYBE;
}

uint32_t tgl_video_class(const tgl_mp4_info *i)
{
    int big, small, avc;
    if (!i)
        return 0;
    avc = is_avc(i->video_codec);
    big = i->width > i->height ? i->width : i->height;
    small = i->width > i->height ? i->height : i->width;
    big = (big + 15) / 16; small = (small + 15) / 16;
    return ((uint32_t)(avc ? i->avc_profile & 0xff : 0) << 24) | ((uint32_t)(avc ? i->avc_level & 0xff : 0) << 16) |
           ((uint32_t)(big & 0xff) << 8) | (uint32_t)(small & 0xff);
}

static int vmem_find(const tgl_vmem *m, uint32_t key)
{
    int i;
    for (i = 0; i < m->n; i++)
        if (m->e[i].key == key)
            return i;
    return -1;
}

int tgl_vmem_recall(const tgl_vmem *m, uint32_t key)
{
    int i = m && key ? vmem_find(m, key) : -1;
    if (i < 0)
        return 0;
    return m->e[i].ok ? 1 : m->e[i].fails >= TGL_VMEM_FAILS ? -1 : 0;
}

void tgl_vmem_record(tgl_vmem *m, uint32_t key, int worked)
{
    int i;
    if (!m || !key)
        return;
    i = vmem_find(m, key);
    if (i < 0) {
        if (m->n >= TGL_VMEM_MAX) {
            memmove(&m->e[0], &m->e[1], (TGL_VMEM_MAX - 1) * sizeof m->e[0]);
            m->n = TGL_VMEM_MAX - 1;
        }
        i = m->n++;
        m->e[i].key = key; m->e[i].ok = 0; m->e[i].fails = 0;
    }
    if (worked) {
        m->e[i].ok = 1; m->e[i].fails = 0;
    } else {
        if (m->e[i].fails < 255)
            m->e[i].fails++;
        if (m->e[i].fails > TGL_VMEM_FAILS)          /* it used to work and no longer does (another OS, ...) */
            m->e[i].ok = 0;
    }
}

tgl_vtry tgl_video_decide(const tgl_mp4_info *i, tgl_vdev dev, const tgl_vmem *m)
{
    tgl_vtry v = tgl_video_verdict(i, dev);
    if (v == TGL_VTRY_MAYBE) {
        int r = tgl_vmem_recall(m, tgl_video_class(i));
        if (r)
            v = r > 0 ? TGL_VTRY_SURE : TGL_VTRY_NEVER;
    }
    return v;
}

void tgl_vmem_counts(const tgl_vmem *m, int *works, int *fails)
{
    int i, w = 0, f = 0;
    for (i = 0; m && i < m->n; i++) {
        int r = tgl_vmem_recall(m, m->e[i].key);
        w += r > 0; f += r < 0;
    }
    if (works) *works = w;
    if (fails) *fails = f;
}

size_t tgl_vmem_save(const tgl_vmem *m, tgl_vdev dev, uint8_t *out)
{
    int i;
    size_t n = 6;
    memcpy(out, "TVM1", 4);
    out[4] = (uint8_t)dev;
    out[5] = (uint8_t)m->n;
    for (i = 0; i < m->n; i++, n += 6) {
        out[n] = (uint8_t)(m->e[i].key >> 24); out[n + 1] = (uint8_t)(m->e[i].key >> 16);
        out[n + 2] = (uint8_t)(m->e[i].key >> 8); out[n + 3] = (uint8_t)m->e[i].key;
        out[n + 4] = m->e[i].ok; out[n + 5] = m->e[i].fails;
    }
    return n;
}

int tgl_vmem_load(tgl_vmem *m, tgl_vdev dev, const uint8_t *p, size_t n)
{
    int i, count;
    memset(m, 0, sizeof *m);
    if (!p || n < 6 || memcmp(p, "TVM1", 4) != 0 || p[4] != (uint8_t)dev)
        return TGL_ERR_PROTO;
    count = p[5];
    if (count > TGL_VMEM_MAX || n != 6 + (size_t)count * 6)
        return TGL_ERR_PROTO;
    for (i = 0, p += 6; i < count; i++, p += 6) {
        uint32_t key = be32(p);
        if (!key || p[4] > 1 || vmem_find(m, key) >= 0) {
            memset(m, 0, sizeof *m);
            return TGL_ERR_PROTO;
        }
        m->e[i].key = key; m->e[i].ok = p[4]; m->e[i].fails = p[5];
        m->n = i + 1;
    }
    return TGL_OK;
}

/* ---- sample tables ------------------------------------------------------------------------------------- */

typedef struct { const uint8_t *p; size_t n; } span_t;
typedef struct {
    uint32_t handler, timescale;
    span_t tkhd, stsd, stts, ctts, stsc, stsz, stco, co64, stss;
} track_t;

static void collect(walk_t *w, size_t pos, size_t end, int depth, track_t *t)
{
    uint32_t type;
    size_t pay, pend;
    if (depth > TGL_MP4_MAX_DEPTH) { w->bad = 1; return; }
    while (!w->bad && next_box(w, &pos, end, &type, &pay, &pend)) {
        span_t s;
        s.p = w->base + pay; s.n = pend - pay;
        switch (type) {
        case TGL_MP4_FOURCC('m', 'd', 'i', 'a'):
        case TGL_MP4_FOURCC('m', 'i', 'n', 'f'):
        case TGL_MP4_FOURCC('s', 't', 'b', 'l'): collect(w, pay, pend, depth + 1, t); break;
        case TGL_MP4_FOURCC('t', 'k', 'h', 'd'): t->tkhd = s; break;
        case TGL_MP4_FOURCC('h', 'd', 'l', 'r'):
            if (s.n >= 12 && !t->handler) t->handler = be32(s.p + 8);      /* the first one is that of mdia */
            break;
        case TGL_MP4_FOURCC('m', 'd', 'h', 'd'):
            if (s.n >= 24 && s.p[0] == 1) t->timescale = be32(s.p + 20);
            else if (s.n >= 16 && s.p[0] == 0) t->timescale = be32(s.p + 12);
            break;
        case TGL_MP4_FOURCC('s', 't', 's', 'd'): t->stsd = s; break;
        case TGL_MP4_FOURCC('s', 't', 't', 's'): t->stts = s; break;
        case TGL_MP4_FOURCC('c', 't', 't', 's'): t->ctts = s; break;
        case TGL_MP4_FOURCC('s', 't', 's', 'c'): t->stsc = s; break;
        case TGL_MP4_FOURCC('s', 't', 's', 'z'): t->stsz = s; break;
        case TGL_MP4_FOURCC('s', 't', 'c', 'o'): t->stco = s; break;
        case TGL_MP4_FOURCC('c', 'o', '6', '4'): t->co64 = s; break;
        case TGL_MP4_FOURCC('s', 't', 's', 's'): t->stss = s; break;
        default: break;
        }
    }
}

/* Entry count of a table: version and flags (4), count (4), then entries of `each` bytes that must all be there. -1 = broken. */
static int64_t entries(span_t s, size_t each)
{
    uint32_t n;
    if (s.n < 8) return -1;
    n = be32(s.p + 4);
    return n <= (s.n - 8) / each ? (int64_t)n : -1;
}

/* The samples of one track. TGL_ERR_PROTO when the tables contradict each other or point outside the file. */
static int build_samples(const track_t *t, size_t file_n, size_t max_size, tgl_mp4_sample **out, int *nout, uint64_t *total)
{
    tgl_mp4_sample *s;
    uint32_t fixed, count, i, k, spc = 0;
    int64_t nstts, nctts = 0, nstsc, nchunks, nstss = -1, e, c, *pts = NULL, dts = 0, delta = 0, low = INT64_MAX;
    size_t done = 0, cw;
    int wide = 0;
    uint32_t left;
    uint64_t sum = 0;
    if (t->stsz.n < 12 || !t->timescale) return TGL_ERR_PROTO;
    fixed = be32(t->stsz.p + 4);
    count = be32(t->stsz.p + 8);
    if (!count || count > TGL_MP4_MAX_SAMPLES || (!fixed && count > (t->stsz.n - 12) / 4)) return TGL_ERR_PROTO;
    nstts = entries(t->stts, 8);
    nstsc = entries(t->stsc, 12);
    if (t->co64.n) { wide = 1; nchunks = entries(t->co64, 8); } else nchunks = entries(t->stco, 4);
    if (t->ctts.n) nctts = entries(t->ctts, 8);
    if (t->stss.n) nstss = entries(t->stss, 4);
    if (nstts <= 0 || nstsc <= 0 || nchunks <= 0 || nctts < 0 || (t->stss.n && nstss < 0)) return TGL_ERR_PROTO;
    s = calloc(count, sizeof *s);
    pts = malloc(count * sizeof *pts);
    if (!s || !pts) { free(s); free(pts); return TGL_ERR_MEM; }
    /* offsets and sizes: stsc says how many samples each chunk has, stco / co64 where it starts */
    cw = wide ? 8 : 4;
    for (c = 0, e = 0; c < nchunks && done < count; c++) {
        const uint8_t *q = (wide ? t->co64.p : t->stco.p) + 8 + (size_t)c * cw;
        uint64_t off = wide ? be64(q) : be32(q);
        while (e < nstsc && be32(t->stsc.p + 8 + (size_t)e * 12) <= (uint64_t)c + 1)
            spc = be32(t->stsc.p + 8 + (size_t)e++ * 12 + 4);
        for (k = 0; k < spc && done < count; k++, done++) {
            uint32_t sz = fixed ? fixed : be32(t->stsz.p + 12 + done * 4);
            if (!sz || sz > max_size || off > file_n || sz > file_n - off || off > UINT32_MAX) goto bad;
            s[done].off = (uint32_t)off; s[done].size = sz;
            off += sz; sum += sz;
        }
        /* more bytes of samples than the file has: the same data listed again and again */
        if (sum > file_n) goto bad;
    }
    if (done < count) goto bad;
    /* times */
    for (i = 0, e = 0, left = 0; i < count; i++) {
        while (!left && e < nstts) {
            left = be32(t->stts.p + 8 + (size_t)e * 8);
            delta = be32(t->stts.p + 8 + (size_t)e * 8 + 4);
            e++;
        }
        if (left) left--;                       /* a table that ends early: the last step goes on */
        pts[i] = dts;
        dts += delta;
        if (dts > (int64_t)1 << 50) goto bad;
    }
    for (i = 0, e = 0, left = 0, delta = 0; i < count; i++) {
        while (!left && e < nctts) {
            left = be32(t->ctts.p + 8 + (size_t)e * 8);
            delta = (int32_t)be32(t->ctts.p + 8 + (size_t)e * 8 + 4);    /* signed in version 1, and in practice in 0 */
            e++;
        }
        if (left) { left--; pts[i] += delta; }
        if (pts[i] < low) low = pts[i];
    }
    for (i = 0; i < count; i++) {
        int64_t v = pts[i] - low, ms;
        if (v / t->timescale > 86400) goto bad;
        ms = v / t->timescale * 1000 + v % t->timescale * 1000 / t->timescale;
        s[i].pts_ms = (int32_t)ms;
        s[i].key = nstss < 0;
    }
    for (e = 0; e < nstss; e++) {
        uint32_t idx = be32(t->stss.p + 8 + (size_t)e * 4);
        if (idx >= 1 && idx <= count) s[idx - 1].key = 1;
    }
    free(pts);
    *out = s; *nout = (int)count;
    if (total) *total = sum;
    return TGL_OK;
bad:
    free(s); free(pts);
    return TGL_ERR_PROTO;
}

/* One MPEG-4 descriptor: tag, expandable length, payload. */
static int descriptor(const uint8_t **p, size_t *n, int *tag, const uint8_t **pay, size_t *len)
{
    size_t l = 0;
    int i;
    if (*n < 2) return 0;
    *tag = *(*p)++; (*n)--;
    for (i = 0; i < 4 && *n; i++) {
        uint8_t b = *(*p)++; (*n)--;
        l = (l << 7) | (b & 0x7f);
        if (!(b & 0x80)) break;
    }
    if (l > *n) return 0;
    *pay = *p; *len = l;
    *p += l; *n -= l;
    return 1;
}

/* AAC only: the sample rate and channel count of the AudioSpecificConfig inside the esds box (past its version and flags). */
static int read_esds(const uint8_t *p, size_t n, int *rate, int *channels)
{
    static const int rates[13] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350 };
    const uint8_t *d, *c, *a;
    size_t dn, cn, an, skip;
    int tag, f, ch;
    if (!descriptor(&p, &n, &tag, &d, &dn) || tag != 0x03 || dn < 3) return 0;
    skip = 3;
    if (d[2] & 0x80) skip += 2;
    if (d[2] & 0x40) { if (dn <= skip) return 0; skip += 1u + d[skip]; }
    if (d[2] & 0x20) skip += 2;
    if (dn < skip) return 0;
    d += skip; dn -= skip;
    if (!descriptor(&d, &dn, &tag, &c, &cn) || tag != 0x04 || cn < 13 || (c[0] != 0x40 && c[0] != 0x67)) return 0;
    c += 13; cn -= 13;
    if (!descriptor(&c, &cn, &tag, &a, &an) || tag != 0x05 || an < 2) return 0;
    if ((a[0] >> 3) == 31) return 0;                                   /* escaped object types: not AAC we know */
    f = ((a[0] & 7) << 1) | (a[1] >> 7);
    if (f >= 13) return 0;
    ch = (a[1] >> 3) & 15;
    if (ch < 1 || ch > 2) return 0;
    *rate = rates[f]; *channels = ch;
    return 1;
}

/* The esds box of an mp4a sample entry, directly inside it or (QuickTime) inside 'wave'. */
static void find_esds(walk_t *w, size_t pos, size_t end, int depth, tgl_mp4_movie *m)
{
    uint32_t type;
    size_t pay, pend;
    while (!w->bad && !m->esds && next_box(w, &pos, end, &type, &pay, &pend)) {
        if (type == TGL_MP4_FOURCC('e', 's', 'd', 's') && pend - pay > 4) {
            if (read_esds(w->base + pay + 4, pend - pay - 4, &m->audio_rate, &m->audio_channels)) {
                m->esds = w->base + pay + 4;
                m->nesds = pend - pay - 4;
            }
        } else if (type == TGL_MP4_FOURCC('w', 'a', 'v', 'e') && depth == 0) {
            find_esds(w, pay, pend, 1, m);
        }
    }
}

/* The first sample entry of a track: its type and payload. */
static int first_entry(walk_t *w, const track_t *t, uint32_t *type, size_t *pay, size_t *pend)
{
    size_t pos, end;
    if (t->stsd.n < 8 || be32(t->stsd.p + 4) == 0) return 0;
    pos = (size_t)(t->stsd.p - w->base) + 8;
    end = (size_t)(t->stsd.p - w->base) + t->stsd.n;
    return next_box(w, &pos, end, type, pay, pend);
}

static int rotation_of(span_t tkhd)
{
    size_t at;
    int32_t a, b;
    if (tkhd.n < 1) return 0;
    at = tkhd.p[0] == 1 ? 52 : 40;               /* the matrix: a b u c d v x y w */
    if (tkhd.n < at + 36) return 0;
    a = (int32_t)be32(tkhd.p + at);
    b = (int32_t)be32(tkhd.p + at + 4);
    if (a == 0 && b > 0) return 90;
    if (a == 0 && b < 0) return 270;
    return a < 0 ? 180 : 0;
}

static void video_track(walk_t *w, const track_t *t, size_t n, tgl_mp4_movie *m)
{
    uint32_t type, bt;
    size_t pay, pend, pos, bp, be;
    if (!first_entry(w, t, &type, &pay, &pend) || !is_avc(type) || pend - pay < 78) return;
    pos = pay + 78;
    while (next_box(w, &pos, pend, &bt, &bp, &be))
        if (bt == TGL_MP4_FOURCC('a', 'v', 'c', 'C') && be - bp >= 7 && w->base[bp] == 1) {
            m->avcc = w->base + bp; m->navcc = be - bp;
            break;
        }
    if (!m->avcc) return;
    m->width = (int)be16(w->base + pay + 24);
    m->height = (int)be16(w->base + pay + 26);
    m->rotation = rotation_of(t->tkhd);
    if (build_samples(t, n, TGL_MP4_MAX_VSAMPLE, &m->v, &m->nv, &m->video_bytes) != TGL_OK) w->bad = 1;
}

static void audio_track(walk_t *w, const track_t *t, size_t n, tgl_mp4_movie *m)
{
    uint32_t type;
    size_t pay, pend, head = 28;
    if (!first_entry(w, t, &type, &pay, &pend) || type != TGL_MP4_FOURCC('m', 'p', '4', 'a') || pend - pay < head) return;
    if (be16(w->base + pay + 8) == 1) head += 16;                       /* QuickTime sound descriptions are longer */
    else if (be16(w->base + pay + 8) == 2) head += 36;
    if (pend - pay < head) return;
    find_esds(w, pay + head, pend, 0, m);
    /* broken sound is no sound: the picture is still worth showing */
    if (m->esds && build_samples(t, n, TGL_MP4_MAX_ASAMPLE, &m->a, &m->na, NULL) != TGL_OK) m->na = 0;
}

int tgl_mp4_movie_open(const uint8_t *p, size_t n, tgl_mp4_movie *m)
{
    walk_t w;
    tgl_mp4_info info;
    size_t pos = 0, pay, pend, mpos, mpay, mend;
    uint32_t type, mtype;
    int i;
    if (!m) return TGL_ERR_PROTO;
    memset(m, 0, sizeof *m);
    if (!p || n < 16 || n > UINT32_MAX) return TGL_ERR_PROTO;
    memset(&w, 0, sizeof w);
    memset(&info, 0, sizeof info);
    w.base = p;
    w.o = &info;
    while (!w.bad && next_box(&w, &pos, n, &type, &pay, &pend)) {
        if (type != TGL_MP4_FOURCC('m', 'o', 'o', 'v')) continue;
        mpos = pay;
        while (!w.bad && next_box(&w, &mpos, pend, &mtype, &mpay, &mend)) {
            track_t t;
            if (mtype != TGL_MP4_FOURCC('t', 'r', 'a', 'k')) continue;
            memset(&t, 0, sizeof t);
            collect(&w, mpay, mend, 3, &t);
            if (w.bad) break;
            if (t.handler == TGL_MP4_FOURCC('v', 'i', 'd', 'e') && !m->v) video_track(&w, &t, n, m);
            else if (t.handler == TGL_MP4_FOURCC('s', 'o', 'u', 'n') && !m->a) audio_track(&w, &t, n, m);
        }
        break;
    }
    if (w.bad || !m->nv || m->width <= 0 || m->height <= 0) {
        tgl_mp4_movie_free(m);
        return TGL_ERR_PROTO;
    }
    if (!m->na) { free(m->a); m->a = NULL; m->esds = NULL; m->nesds = 0; }
    for (i = 0; i < m->nv; i++)
        if (m->v[i].pts_ms > m->duration_ms) m->duration_ms = m->v[i].pts_ms;
    m->duration_ms += m->duration_ms / (m->nv > 1 ? m->nv - 1 : 1);           /* the last picture stays for one more step */
    if (m->na && m->a[m->na - 1].pts_ms > m->duration_ms) m->duration_ms = m->a[m->na - 1].pts_ms;
    return TGL_OK;
}

void tgl_mp4_movie_free(tgl_mp4_movie *m)
{
    if (!m) return;
    free(m->v);
    free(m->a);
    memset(m, 0, sizeof *m);
}

int tgl_mp4_key_before(const tgl_mp4_movie *m, int64_t ms)
{
    int i, best = 0;
    for (i = 0; m && i < m->nv; i++)
        if (m->v[i].key && m->v[i].pts_ms <= ms) best = i;
    return best;
}

int tgl_mp4_audio_at(const tgl_mp4_movie *m, int64_t ms)
{
    int i;
    for (i = 0; m && i + 1 < m->na; i++)
        if (m->a[i + 1].pts_ms > ms) return i;
    if (!m || !m->na) return 0;
    return ms > m->a[m->na - 1].pts_ms + 200 ? m->na : m->na - 1;
}

/* ---- the CPU decoder's limits -------------------------------------------------------------------------- */

/* Estimates, not measurements (no 3GS was at hand). libavcodec with NEON on a Cortex-A8 is commonly taken to decode about
 * 640x480 at 25 to 30 pictures a second at 600 MHz, that is some 20000 cycles a macroblock: 400x400 at 30 (18750 macroblocks a
 * second, the usual round video) takes about two thirds of the one core. The A4 is the same core faster (800 MHz to 1 GHz); the
 * A5 and later get here only for a file their hardware refused, on one thread. */
tgl_soft_limits tgl_soft_caps(tgl_vdev dev)
{
    static const tgl_soft_limits c3gs = { 1200, 21000, 640, 2500 };     /* up to 640x480; 400x400 at 30, 640x480 at 17 */
    static const tgl_soft_limits ca4 = { 1620, 33000, 854, 4000 };      /* 640x480 at 27, 480x480 at 36 */
    static const tgl_soft_limits ca5 = { 3600, 50000, 1280, 6000 };     /* 854x480 at 30, 1280x720 at 13 */
    return dev == TGL_VDEV_3GS ? c3gs : dev == TGL_VDEV_A4 ? ca4 : ca5;
}

int tgl_soft_ok(const tgl_mp4_info *i, tgl_vdev dev, int fps_x100, int kbps)
{
    tgl_soft_limits c = tgl_soft_caps(dev);
    int mbs;
    if (!i || !i->has_moov || !i->has_video || !is_avc(i->video_codec) || !i->has_avcc) return 0;
    if (i->avc_profile != 66 && i->avc_profile != 77 && i->avc_profile != 88 && i->avc_profile != 100) return 0;
    if (i->width <= 0 || i->height <= 0 || i->width > c.max_side || i->height > c.max_side) return 0;
    mbs = ((i->width + 15) / 16) * ((i->height + 15) / 16);
    if (mbs > c.max_mbs) return 0;
    if (fps_x100 <= 0) fps_x100 = 3000;
    if ((int64_t)mbs * fps_x100 > (int64_t)c.max_mbps * 100) return 0;
    return kbps <= c.max_kbps;
}

int tgl_soft_movie_ok(const tgl_mp4_info *i, const tgl_mp4_movie *m, tgl_vdev dev)
{
    int64_t span = 0, fps = 0, kbps = 0;
    int k;
    if (!m || m->nv <= 0) return 0;
    for (k = 0; k < m->nv; k++)
        if (m->v[k].pts_ms > span) span = m->v[k].pts_ms;
    if (span > 0) {
        fps = (int64_t)(m->nv - 1) * 100000 / span;
        span += span / (m->nv > 1 ? m->nv - 1 : 1);
        kbps = (int64_t)(m->video_bytes * 8 / (uint64_t)span);
    }
    /* a rate a hair above a limit (29.97 rounded, a 30.3 camera) is not a reason to refuse */
    fps -= fps / 50;
    return tgl_soft_ok(i, dev, fps > 100000000 ? 100000000 : (int)fps, kbps > 100000000 ? 100000000 : (int)kbps);
}

int tgl_soft_pace(int late_ms, int current)
{
    if (late_ms > 200) return TGL_PACE_NOFILTER;
    if (late_ms > 80) return current > TGL_PACE_NONREF ? current : TGL_PACE_NONREF;
    return late_ms < 20 ? TGL_PACE_ALL : current;
}
