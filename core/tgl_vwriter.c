/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_vwriter.h"
#include "tgl_h264file.h"
#include <stdlib.h>
#include <string.h>

#define BUF (TGL_H264FILE_MAX_NAL + 4096)
#define WAIT_MS 30                   /* for a picture that is due: it follows the next one within a few milliseconds */
#define BACKLOG 3                    /* pictures held back that no healthy writer has */
#define GOOD_RUN 150                 /* pictures after which earlier faults are forgotten */
#define TIMES 16

/* One running writer and how far its file has been read. */
typedef struct {
    void *w;
    tgl_mdat m;
    uint64_t off;
    uint8_t *buf;
    size_t have, used;               /* used: to drop before the next read, the last picture points into them */
    unsigned put, got, offered;      /* offered: pictures since the last one that came out */
    int64_t born, progress, times[TIMES];
} lane;

typedef struct {
    tgl_vwriter *v;
    int w, h, fps, want_kbps, kbps;
    unsigned frames;                 /* given to the current writer */
    int64_t restart_ms, no_overlap_until;
    int key_wanted;
    lane cur, next;
} wenc;

struct tgl_vwriter {
    tgl_vhw ops;
    const tgl_wr_io *io;
    const tgl_vhw *direct, *pics;
    int backend, faults, broken;
    unsigned good;
    tgl_vhw_stats st;
};

static int64_t now_ms(const tgl_vwriter *v) { return v->io->clock_ms(v->io->ctx); }

static void lane_close(tgl_vwriter *v, lane *l)
{
    if (l->w) v->io->close(l->w);
    free(l->buf);
    memset(l, 0, sizeof *l);
}

static int lane_open(wenc *e, lane *l, int64_t now)
{
    tgl_vwriter *v = e->v;
    memset(l, 0, sizeof *l);
    l->buf = (uint8_t *)malloc(BUF);
    if (!l->buf) return 0;
    l->w = v->io->open(v->io->ctx, e->w, e->h, e->fps, e->want_kbps);
    if (!l->w) { free(l->buf); l->buf = NULL; return 0; }
    l->born = l->progress = now;
    return 1;
}

/* The next picture in the lane's file: 1 (points into the buffer, valid until the next call), 0 none yet, -1 broken. */
static int lane_pull(tgl_vwriter *v, lane *l, const uint8_t **unit, size_t *n)
{
    for (;;) {
        size_t used = 0;
        long r;
        int got;
        if (l->used) { l->have -= l->used; memmove(l->buf, l->buf + l->used, l->have); l->used = 0; }
        got = tgl_mdat_next(&l->m, l->buf, l->have, &used, unit, n);
        if (got < 0) return -1;
        l->used = used;
        if (got) return 1;
        if (l->used) continue;
        if (l->have == BUF) return -1;
        r = v->io->read(l->w, l->off, l->buf + l->have, BUF - l->have);
        if (r < 0) return -1;
        if (!r) return 0;
        l->off += (uint64_t)r; l->have += (size_t)r;
    }
}

static void fault(tgl_vwriter *v)
{
    v->st.stalls++;
    v->good = 0;
    if (++v->faults >= TGL_VWRITER_FAULTS) v->broken = 1;
}

static void lane_feed(tgl_vwriter *v, lane *l, void *picture, int64_t now)
{
    if (!l->w) return;
    l->offered++;
    if (v->io->state(l->w) == 1 && v->io->put(l->w, picture, now)) l->times[l->put++ % TIMES] = now;
}

static int lane_dead(tgl_vwriter *v, const lane *l, int64_t now)
{
    if (v->io->state(l->w) < 0) return 1;
    if (!l->got) return now - l->born > TGL_VWRITER_START_MS && l->offered > 4;
    return now - l->progress > TGL_VWRITER_STALL_MS && l->offered > 4;          /* offered: a paused camera is not a stall */
}

/* Gives a picture of the lane to the caller. */
static int lane_take(wenc *e, lane *l, const uint8_t *unit, size_t len, int64_t now, uint8_t *out, size_t cap, size_t *n, tgl_h264_params *ps)
{
    tgl_vwriter *v = e->v;
    int ms;
    if (len > cap) return -1;
    memcpy(out, unit, len);
    if (tgl_h264_is_idr(out, len)) {
        if (!v->io->params(l->w, ps)) return -1;
        e->key_wanted = 0;                       /* whatever asked for one has it now */
    }
    *n = len;
    ms = l->put > l->got && l->put - l->got <= TIMES ? (int)(now_ms(v) - l->times[l->got % TIMES]) : 0;
    if (ms > 0) v->st.delay_ms = v->st.delay_ms ? v->st.delay_ms + (ms - v->st.delay_ms) / 8 : ms;
    l->got++; l->progress = now; l->offered = 0;
    if (++v->good >= GOOD_RUN) v->faults = 0;
    return 0;
}

/* Same policy as for sessions: a new rate is worth a key frame only when it differs much, and not often. */
static int rate_due(const wenc *e)
{
    if (e->want_kbps * 4 < e->kbps * 3) return e->frames >= (unsigned)e->fps * 3;
    if (e->want_kbps * 2 > e->kbps * 3) return e->frames >= (unsigned)e->fps * 10;
    return 0;
}

static int w_encode(void *enc, void *picture, int force_key, uint8_t *out, size_t cap, size_t *n, tgl_h264_params *ps)
{
    wenc *e = (wenc *)enc;
    tgl_vwriter *v = e->v;
    int64_t now = now_ms(v), start;
    const uint8_t *unit;
    size_t len;
    int r;
    *n = 0;
    if (v->broken) return -1;
    if (!e->cur.w) {
        if (e->next.w) { e->cur = e->next; memset(&e->next, 0, sizeof e->next); e->cur.progress = now; }
        else {
            if (!lane_open(e, &e->cur, now)) { fault(v); return v->broken ? -1 : 0; }
            e->kbps = e->want_kbps; e->frames = 0; e->restart_ms = now; e->key_wanted = 0;
        }
    }
    lane_feed(v, &e->cur, picture, now);
    lane_feed(v, &e->next, picture, now);
    e->frames++;
    /* a new writer is the only way to a key frame or another rate; it also starts a new, empty file */
    if (force_key && e->cur.got) e->key_wanted = 1;
    if (!e->next.w && e->cur.got && now - e->restart_ms >= TGL_VWRITER_MIN_RESTART_MS &&
        (e->key_wanted || rate_due(e) || now - e->cur.born >= TGL_VWRITER_ROTATE_MS || e->cur.put - e->cur.got > BACKLOG)) {
        e->restart_ms = now; e->key_wanted = 0; e->frames = 0; e->kbps = e->want_kbps;
        v->st.restarts++;
        if (now < e->no_overlap_until) { lane_close(v, &e->cur); return w_encode(enc, picture, 0, out, cap, n, ps); }
        if (!lane_open(e, &e->next, now)) e->no_overlap_until = now + 10000;
    }
    if (e->next.w) {
        r = v->io->state(e->next.w) == 1 ? lane_pull(v, &e->next, &unit, &len) : 0;
        if (r > 0) {                                     /* it delivers: from here on it is the writer */
            lane_close(v, &e->cur);
            e->cur = e->next; memset(&e->next, 0, sizeof e->next);
            return lane_take(e, &e->cur, unit, len, now, out, cap, n, ps);
        }
        if (r < 0 || lane_dead(v, &e->next, now)) {      /* perhaps only one encoder at a time: next time one after the other */
            lane_close(v, &e->next);
            e->no_overlap_until = now + 10000;
        }
    }
    start = now;
    for (;;) {
        r = v->io->state(e->cur.w) == 1 ? lane_pull(v, &e->cur, &unit, &len) : 0;
        if (r > 0) return lane_take(e, &e->cur, unit, len, now, out, cap, n, ps);
        if (r < 0 || e->cur.put < e->cur.got + 2 || now_ms(v) - start >= WAIT_MS) break;
        v->io->sleep_ms(v->io->ctx, 2);
    }
    if (r < 0 || lane_dead(v, &e->cur, now)) {
        lane_close(v, &e->cur);                          /* abandoned: the platform lets go of it when it can */
        fault(v);
        if (v->broken) { lane_close(v, &e->next); return -1; }
    }
    return 0;
}

static void *w_new(tgl_vwriter *v, int w, int h, int fps, int kbps)
{
    wenc *e;
    if (v->broken || !(e = (wenc *)calloc(1, sizeof *e))) return NULL;
    e->v = v; e->w = w; e->h = h; e->fps = fps > 0 ? fps : 15; e->want_kbps = e->kbps = kbps;
    return e;
}

/* ---- the engine's view: whichever backend was chosen at the start of the call ---- */

typedef struct { tgl_vwriter *v; int writer; void *h; } handle;

static int o_ready(void *ctx)
{
    tgl_vwriter *v = (tgl_vwriter *)ctx;
    int caps = v->direct && v->direct->ready ? v->direct->ready(v->direct->ctx) : 0;
    v->faults = v->broken = 0; v->good = 0;
    memset(&v->st, 0, sizeof v->st);
    if (caps & TGL_VHW_ENC) v->backend = TGL_VHW_SESSIONS;
    else if (v->io && v->io->usable(v->io->ctx)) { v->backend = TGL_VHW_WRITER; caps = TGL_VHW_ENC; }
    else { v->backend = TGL_VHW_NONE; caps = 0; }
    return caps;
}

static void *o_enc_new(void *ctx, int w, int h, int fps, int kbps)
{
    tgl_vwriter *v = (tgl_vwriter *)ctx;
    handle *x = (handle *)calloc(1, sizeof *x);
    if (!x) return NULL;
    x->v = v; x->writer = v->backend == TGL_VHW_WRITER;
    x->h = x->writer ? w_new(v, w, h, fps, kbps) : v->backend == TGL_VHW_SESSIONS ? v->direct->enc_new(v->direct->ctx, w, h, fps, kbps) : NULL;
    if (!x->h) { free(x); return NULL; }
    return x;
}

static int o_encode(void *enc, void *picture, int force_key, uint8_t *out, size_t cap, size_t *n, tgl_h264_params *ps)
{
    handle *x = (handle *)enc;
    if (x->writer) return w_encode(x->h, picture, force_key, out, cap, n, ps);
    return x->v->direct->enc_encode(x->h, picture, force_key, out, cap, n, ps);
}

static void o_rate(void *enc, int kbps)
{
    handle *x = (handle *)enc;
    if (x->writer) ((wenc *)x->h)->want_kbps = kbps;
    else x->v->direct->enc_rate(x->h, kbps);
}

static void o_enc_free(void *enc)
{
    handle *x = (handle *)enc;
    if (!x) return;
    if (x->writer) {
        wenc *e = (wenc *)x->h;
        lane_close(e->v, &e->cur); lane_close(e->v, &e->next);
        free(e);
    } else x->v->direct->enc_free(x->h);
    free(x);
}

static void *o_dec_new(void *ctx, const uint8_t *avcc, size_t n, int w, int h)
{
    tgl_vwriter *v = (tgl_vwriter *)ctx;
    handle *x;
    if (v->backend != TGL_VHW_SESSIONS || !(x = (handle *)calloc(1, sizeof *x))) return NULL;
    x->v = v; x->h = v->direct->dec_new(v->direct->ctx, avcc, n, w, h);
    if (!x->h) { free(x); return NULL; }
    return x;
}
static int o_decode(void *dec, const uint8_t *unit, size_t n, void **picture)
{
    handle *x = (handle *)dec;
    return x->v->direct->dec_decode(x->h, unit, n, picture);
}
static void o_dec_free(void *dec)
{
    handle *x = (handle *)dec;
    if (!x) return;
    x->v->direct->dec_free(x->h);
    free(x);
}
static void *o_pic_new(void *ctx, int w, int h)
{
    tgl_vwriter *v = (tgl_vwriter *)ctx;
    return v->pics->pic_new(v->pics->ctx, w, h);
}

static void o_stats(void *ctx, tgl_vhw_stats *s)
{
    tgl_vwriter *v = (tgl_vwriter *)ctx;
    *s = v->st;                                  /* numbers only; a torn read of one of them does no harm */
    s->backend = v->backend;
}

tgl_vwriter *tgl_vwriter_new(const tgl_wr_io *io, const tgl_vhw *direct, const tgl_vhw *pictures)
{
    tgl_vwriter *v = (tgl_vwriter *)calloc(1, sizeof *v);
    if (!v || !pictures) { free(v); return NULL; }
    v->io = io; v->direct = direct; v->pics = pictures;
    v->ops = *pictures;                          /* pic_map and the others take only the picture */
    v->ops.ctx = v;
    v->ops.ready = o_ready; v->ops.enc_new = o_enc_new; v->ops.enc_encode = o_encode; v->ops.enc_rate = o_rate; v->ops.enc_free = o_enc_free;
    v->ops.pic_new = o_pic_new;
    v->ops.dec_new = o_dec_new; v->ops.dec_decode = o_decode; v->ops.dec_free = o_dec_free; v->ops.stats = o_stats;
    return v;
}
void tgl_vwriter_free(tgl_vwriter *v) { free(v); }
const tgl_vhw *tgl_vwriter_ops(tgl_vwriter *v) { return &v->ops; }
