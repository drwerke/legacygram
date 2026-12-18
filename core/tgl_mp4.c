/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_mp4.h"
#include "tgl_common.h"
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
