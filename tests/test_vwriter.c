/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The writer backend of the hardware H.264 encoder: the parser of the growing file (core/tgl_h264file), the choice between the
 * backends and the replacing, watching and giving up of writers (core/tgl_vwriter), against a model of the system writer: a
 * picture reaches the file when the next one is appended, and a writer can be told to stall, fail or refuse to start. */
#include "tgl_common.h"
#include "tgl_h264file.h"
#include "tgl_video.h"
#include "tgl_vwriter.h"
#include "vhw_fake.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static void be(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static size_t box(uint8_t *f, size_t at, uint32_t size, const char *type) { be(f + at, size); memcpy(f + at + 4, type, 4); return at + 8; }
static size_t unit(uint8_t *f, size_t at, int header, size_t len)
{
    size_t i;
    be(f + at, (uint32_t)len);
    f[at + 4] = (uint8_t)header;
    for (i = 1; i < len; i++) f[at + 4 + i] = (uint8_t)(0x80 | (i & 63));
    return at + 4 + len;
}
static size_t head(uint8_t *f)
{
    size_t at = box(f, 0, 24, "ftyp");
    memset(f + at, 0, 16); at += 16;
    at = box(f, at, 8, "wide");
    return box(f, at, 0, "mdat");
}

/* Feeds the first `avail` bytes; returns the pictures found, -1 for a refusal. */
static int parse(const uint8_t *f, size_t avail, size_t step, size_t *lens)
{
    static uint8_t buf[1 << 20];
    tgl_mdat m;
    size_t fed = 0, have = 0;
    int n = 0;
    memset(&m, 0, sizeof m);
    for (;;) {
        const uint8_t *u;
        size_t used, len, k;
        int r = tgl_mdat_next(&m, buf, have, &used, &u, &len);
        if (r < 0) return -1;
        if (r) { CHECK(u + len == buf + used && len >= 6); if (lens) lens[n] = len; n++; }
        have -= used; memmove(buf, buf + used, have);
        if (r || used) continue;
        if (fed == avail) return n;
        k = avail - fed < step ? avail - fed : step;
        memcpy(buf + have, f + fed, k); have += k; fed += k;
    }
}

static void test_parser(void)
{
    static uint8_t f[20000];
    size_t end[4], at = head(f), lens[8], cut, full;
    int i, want;
    at = unit(f, at, 0x06, 20);                          /* SEI: not a picture */
    at = unit(f, at, 0x65, 900); end[0] = at;
    at = unit(f, at, 0x41, 7); end[1] = at;
    at = unit(f, at, 0x41, 3000); end[2] = at;
    full = at;
    for (cut = 0; cut <= full; cut++) {                  /* the file cut anywhere: only whole pictures */
        for (want = 0, i = 0; i < 3; i++) if (cut >= end[i]) want++;
        CHECK(parse(f, cut, 4096, NULL) == want);
    }
    for (i = 1; i < 30; i++) CHECK(parse(f, full, (size_t)i, lens) == 3);
    CHECK(lens[0] == 904 && lens[1] == 11 && lens[2] == 3004);
    CHECK(parse(f, sizeof f, 4096, NULL) == 3);          /* zeros after it: room reserved, not written */
    memset(f + end[1], 0, 4);                            /* a length not written yet */
    CHECK(parse(f, full, 100, NULL) == 2);
    /* the 64-bit form of the box, its size not written either */
    at = box(f, 0, 1, "mdat"); memset(f + at, 0, 8); at += 8;
    at = unit(f, at, 0x65, 50);
    for (cut = 0; cut <= at; cut++) CHECK(parse(f, cut, 3, NULL) == (cut >= at));
    /* what is not such a file */
    at = head(f); box(f, unit(f, at, 0x65, 40), 500, "moov"); CHECK(parse(f, 200, 9, NULL) == -1);
    at = head(f); be(f + at, TGL_H264FILE_MAX_NAL + 1); CHECK(parse(f, at + 16, 9, NULL) == -1);
    at = head(f); unit(f, at, 0xE5, 40); CHECK(parse(f, at + 44, 9, NULL) == -1);
    at = head(f); unit(f, at, 0x65, 40); f[at + 5] = 0x10; CHECK(parse(f, at + 44, 9, NULL) == -1);    /* a second slice */
    at = box(f, 0, 40, "junk"); CHECK(parse(f, 40, 9, NULL) == -1);
    at = box(f, 0, 3, "ftyp"); CHECK(parse(f, 40, 9, NULL) == -1);
}

/* ---- a model of the system writer ---- */

typedef struct mw {
    struct mnet *net;
    int state, kbps, puts, pending_len, closed;
    int64_t ready_at;
    uint8_t file[1 << 18];
    size_t size;
    uint8_t pending[4096];
    int stalled;
} mw;
typedef struct mnet {
    int usable, fail_open, fail_start, stall_new, max_alive;       /* max_alive: encoders at a time */
    int opened, alive, key_units, last_kbps;
    mw *last;
    int64_t now;
    tgl_wr_io io;
} mnet;

static int m_usable(void *c) { return ((mnet *)c)->usable; }
static void *m_open(void *c, int w, int h, int fps, int kbps)
{
    mnet *n = (mnet *)c;
    mw *m;
    (void)w; (void)h; (void)fps;
    if (n->fail_open) { n->fail_open--; return NULL; }
    m = (mw *)calloc(1, sizeof *m);
    m->net = n; m->kbps = kbps; m->ready_at = n->now + 100; m->size = head(m->file); m->stalled = n->stall_new;
    if (n->fail_start || (n->max_alive && n->alive >= n->max_alive)) { if (n->fail_start) n->fail_start--; m->state = -1; }
    n->opened++; n->alive++; n->last = m; n->last_kbps = kbps;
    return m;
}
static int m_state(void *p) { mw *m = (mw *)p; return m->state < 0 ? -1 : m->net->now >= m->ready_at; }
static int m_put(void *p, void *picture, int64_t ms)
{
    mw *m = (mw *)p;
    int key = !m->puts;
    (void)picture; (void)ms;
    if (m->stalled) return 0;
    if (m->pending_len) { memcpy(m->file + m->size, m->pending, (size_t)m->pending_len); m->size += (size_t)m->pending_len; }
    m->pending_len = (int)unit(m->pending, 0, key ? 0x65 : 0x41, key ? 1500 : 300);
    m->puts++;
    return 1;
}
static int m_params(void *p, tgl_h264_params *ps) { (void)p; h264_fake_params(ps, 320, 240); return 1; }
static long m_read(void *p, uint64_t off, uint8_t *buf, size_t cap)
{
    mw *m = (mw *)p;
    size_t k = off < m->size ? m->size - (size_t)off : 0;
    if (k > cap) k = cap;
    if (k > 700) k = 700;                               /* in pieces */
    memcpy(buf, m->file + off, k);
    return (long)k;
}
static void m_close(void *p) { mw *m = (mw *)p; m->net->alive--; if (m->net->last == m) m->net->last = NULL; free(m); }
static int64_t m_clock(void *c) { return ((mnet *)c)->now; }
static void m_sleep(void *c, int ms) { ((mnet *)c)->now += ms; }
static void mnet_init(mnet *n)
{
    memset(n, 0, sizeof *n);
    n->usable = 1; n->now = 1000;
    n->io.ctx = n; n->io.usable = m_usable; n->io.open = m_open; n->io.state = m_state; n->io.put = m_put; n->io.params = m_params;
    n->io.read = m_read; n->io.close = m_close; n->io.clock_ms = m_clock; n->io.sleep_ms = m_sleep;
}

/* ---- the policy ---- */

typedef struct { mnet n; fhw direct; tgl_vwriter *v; const tgl_vhw *o; void *enc, *pic; int out, keys, keys_at; tgl_h264_params ps; } rig;

static void rig_new(rig *r, int direct)
{
    memset(r, 0, sizeof *r);
    mnet_init(&r->n);
    fhw_init(&r->direct, direct);
    r->v = tgl_vwriter_new(&r->n.io, &r->direct.ops, &r->direct.ops);
    r->o = tgl_vwriter_ops(r->v);
}
static void rig_start(rig *r)
{
    CHECK(r->o->ready(r->o->ctx) == TGL_VHW_ENC);
    r->enc = r->o->enc_new(r->o->ctx, 320, 240, 15, 300);
    r->pic = r->o->pic_new(r->o->ctx, 320, 240);
    CHECK(r->enc && r->pic);
}
/* One camera picture; returns what enc_encode did, counts pictures and key pictures that came out. */
static int tick(rig *r, int force)
{
    static uint8_t out[300 * 1024];
    size_t n = 0;
    int ret;
    r->n.now += 66;
    ret = r->o->enc_encode(r->enc, r->pic, force, out, sizeof out, &n, &r->ps);
    if (!ret && n) { r->out++; if (tgl_h264_is_idr(out, n)) { r->keys++; r->keys_at = r->out; CHECK(r->ps.sps_n > 0); } }
    return ret;
}
static tgl_vhw_stats stats(rig *r) { tgl_vhw_stats s; r->o->stats(r->o->ctx, &s); return s; }
static void rig_free(rig *r)
{
    if (r->enc) r->o->enc_free(r->enc);
    if (r->pic) r->o->pic_release(r->pic);
    CHECK(r->n.alive == 0 && r->direct.pictures == 0 && r->direct.encoders == 0);
    tgl_vwriter_free(r->v);
}

static void test_choice(void)
{
    rig r;
    void *e, *d, *pic, *back = NULL;
    static uint8_t out[8192], avcc[512];
    size_t n = 0, an;
    tgl_h264_params ps;
    /* sessions work: they are used for both ways and no writer is made */
    rig_new(&r, 1);
    CHECK(r.o->ready(r.o->ctx) == (TGL_VHW_ENC | TGL_VHW_DEC) && stats(&r).backend == TGL_VHW_SESSIONS);
    e = r.o->enc_new(r.o->ctx, 320, 240, 15, 300);
    pic = r.o->pic_new(r.o->ctx, 320, 240);
    CHECK(e && r.o->enc_encode(e, pic, 1, out, sizeof out, &n, &ps) == 0 && n && r.n.opened == 0);
    r.o->enc_rate(e, 100);
    an = tgl_h264_avcc_build(&ps, avcc, sizeof avcc);
    d = r.o->dec_new(r.o->ctx, avcc, an, 320, 240);
    CHECK(d && r.o->dec_decode(d, out, n, &back) == 0 && back);
    r.o->pic_release(back); r.o->pic_release(pic); r.o->dec_free(d); r.o->enc_free(e);
    rig_free(&r);
    /* they do not: the writer, encoding only */
    rig_new(&r, 0);
    CHECK(r.o->ready(r.o->ctx) == TGL_VHW_ENC && stats(&r).backend == TGL_VHW_WRITER);
    CHECK(!r.o->dec_new(r.o->ctx, avcc, an, 320, 240));
    rig_free(&r);
    /* neither */
    rig_new(&r, 0);
    r.n.usable = 0;
    CHECK(r.o->ready(r.o->ctx) == 0 && stats(&r).backend == TGL_VHW_NONE && !r.o->enc_new(r.o->ctx, 320, 240, 15, 300));
    rig_free(&r);
}

static void test_flow(void)
{
    rig r;
    int i;
    rig_new(&r, 0); rig_start(&r);
    for (i = 0; i < 60; i++) CHECK(tick(&r, i == 0) == 0);
    CHECK(r.out >= 55 && r.keys == 1 && r.n.opened == 1 && stats(&r).delay_ms > 40 && stats(&r).delay_ms < 100);
    /* a key frame: a second writer beside the first, and no picture missing at the change */
    i = r.out;
    CHECK(tick(&r, 1) == 0 && r.n.opened == 2 && r.n.alive == 2);
    CHECK(tick(&r, 1) == 0 && tick(&r, 1) == 0 && tick(&r, 1) == 0 && tick(&r, 1) == 0);
    CHECK(r.keys == 2 && r.n.alive == 1 && r.out >= i + 4 && r.n.opened == 2);
    /* asked again at once: not before two seconds are over, and then once */
    for (i = 0; i < 20; i++) tick(&r, 1);
    CHECK(r.n.opened == 2);
    for (i = 0; i < 15; i++) tick(&r, r.keys == 2);
    CHECK(r.n.opened == 3 && r.keys == 3 && r.n.alive == 1);
    /* a much lower rate: after three seconds; a small change: never */
    r.o->enc_rate(r.enc, 280);
    for (i = 0; i < 100; i++) tick(&r, 0);
    CHECK(r.n.opened == 3);
    r.o->enc_rate(r.enc, 100);
    for (i = 0; i < 10; i++) tick(&r, 0);
    CHECK(r.n.opened == 4 && r.n.last_kbps == 100);
    /* files are replaced now and then */
    for (i = 0; i < TGL_VWRITER_ROTATE_MS / 66 + 10; i++) tick(&r, 0);
    CHECK(r.n.opened == 5 && r.n.alive == 1 && stats(&r).stalls == 0 && stats(&r).restarts == 4);
    /* a camera that pauses is not a stall */
    r.n.now += 60000;
    CHECK(tick(&r, 0) == 0 && stats(&r).stalls == 0);
    rig_free(&r);
}

static void test_one_encoder(void)
{
    rig r;
    int i;
    rig_new(&r, 0); r.n.max_alive = 1; rig_start(&r);
    for (i = 0; i < 40; i++) tick(&r, 0);
    for (i = 0; i < 8; i++) CHECK(tick(&r, r.keys == 1) == 0);        /* the second writer is refused */
    CHECK(r.n.opened == 2 && r.n.alive == 1 && r.keys == 1);
    for (i = 0; i < 40; i++) CHECK(tick(&r, r.keys == 1) == 0);       /* the next time one after the other */
    CHECK(r.keys == 2 && r.n.opened == 3 && r.n.alive == 1 && stats(&r).stalls == 0);
    rig_free(&r);
}

static void test_stalls(void)
{
    rig r;
    int i, rounds;
    rig_new(&r, 0); rig_start(&r);
    for (i = 0; i < 30; i++) tick(&r, 0);
    r.n.last->stalled = 1;
    for (i = 0; i < 40; i++) CHECK(tick(&r, 0) == 0);
    CHECK(stats(&r).stalls == 1 && r.n.opened == 2 && r.n.alive == 1 && r.out > 45);
    /* every writer stalls: after the third the backend gives up, and stays given up */
    r.n.stall_new = 1; r.n.last->stalled = 1;
    for (rounds = 0, i = 0; i < 400 && !(rounds = tick(&r, 0)); i++) ;
    CHECK(rounds == -1 && stats(&r).stalls == 3 && r.n.alive == 0 && tick(&r, 0) == -1);
    CHECK(!r.o->enc_new(r.o->ctx, 320, 240, 15, 300));
    /* the next call tries again */
    r.o->enc_free(r.enc); r.enc = NULL; r.o->pic_release(r.pic);
    r.n.stall_new = 0; rig_start(&r);
    for (i = 0; i < 20; i++) CHECK(tick(&r, 0) == 0);
    CHECK(r.out > 60);
    rig_free(&r);
    /* a writer that cannot be opened, or fails while starting */
    rig_new(&r, 0); r.n.fail_open = 1; r.n.fail_start = 1; rig_start(&r);
    for (i = 0; i < 20; i++) CHECK(tick(&r, 0) == 0);
    CHECK(r.out > 10 && stats(&r).stalls == 2);
    rig_free(&r);
}

/* ---- through the video engine: H.264 out by the writer, in by the CPU ---- */

typedef struct { uint8_t b[4096]; size_t n; int bit; } bits;
static void u(bits *x, int k, uint32_t v)
{
    while (k--) {
        if (!x->bit) x->b[x->n++] = 0;
        x->b[x->n - 1] |= (uint8_t)(((v >> k) & 1) << (7 - x->bit));
        x->bit = (x->bit + 1) & 7;
    }
}
static void ue(bits *x, uint32_t v) { int k = 0; while ((v + 1) >> (k + 1)) k++; u(x, k, 0); u(x, k + 1, v + 1); }
static int rbsp(uint8_t *out, int header, const bits *r)
{
    size_t i;
    int n = 0, z = 0;
    out[n++] = (uint8_t)header;
    for (i = 0; i < r->n; i++) {
        if (z >= 2 && r->b[i] <= 3) { out[n++] = 3; z = 0; }
        z = r->b[i] ? 0 : z + 1;
        out[n++] = r->b[i];
    }
    return n;
}
static uint8_t pix(int p, int x, int y) { return (uint8_t)(16 + (x * 3 + y * 5 + p * 40) % 200); }

/* A real stream any decoder takes: one 32 x 32 picture sent verbatim (I_PCM). Returns the length of the sample. */
static size_t real_picture(uint8_t *out, tgl_h264_params *ps)
{
    static bits x;
    static uint8_t nal[4096];
    int mbx, mby, p, i, j, n;
    memset(ps, 0, sizeof *ps);
    memset(&x, 0, sizeof x);
    u(&x, 8, 66); u(&x, 8, 0xC0); u(&x, 8, 30); ue(&x, 0); ue(&x, 0); ue(&x, 2); ue(&x, 1); u(&x, 1, 0);
    ue(&x, 1); ue(&x, 1); u(&x, 1, 1); u(&x, 1, 1); u(&x, 1, 0); u(&x, 1, 0); u(&x, 1, 1);
    ps->sps_n = rbsp(ps->sps, 0x67, &x);
    memset(&x, 0, sizeof x);
    ue(&x, 0); ue(&x, 0); u(&x, 1, 0); u(&x, 1, 0); ue(&x, 0); ue(&x, 0); ue(&x, 0); u(&x, 3, 0);
    ue(&x, 0); ue(&x, 0); ue(&x, 0); u(&x, 1, 1); u(&x, 2, 0); u(&x, 1, 1);
    ps->pps_n = rbsp(ps->pps, 0x68, &x);
    memset(&x, 0, sizeof x);
    ue(&x, 0); ue(&x, 7); ue(&x, 0); u(&x, 4, 0); ue(&x, 0); u(&x, 2, 0); ue(&x, 0); ue(&x, 1);
    for (mby = 0; mby < 2; mby++)
        for (mbx = 0; mbx < 2; mbx++) {
            ue(&x, 25);
            while (x.bit) u(&x, 1, 0);
            for (p = 0; p < 3; p++) {
                int s = p ? 8 : 16;
                for (j = 0; j < s; j++) for (i = 0; i < s; i++) u(&x, 8, pix(p, mbx * s + i, mby * s + j));
            }
        }
    u(&x, 1, 1);
    n = rbsp(nal, 0x65, &x);
    be(out, (uint32_t)n);
    memcpy(out + 4, nal, (size_t)n);
    return (size_t)n + 4;
}

static void deliver(tgl_video *v, const uint8_t *unit, size_t n, const tgl_h264_params *ps, uint16_t *seq, uint32_t ts, int64_t now)
{
    tgl_h264_pk pk;
    int last = 0;
    CHECK(tgl_h264_pk_init(&pk, unit, n, 4, ps, 1100) > 0);
    while (!last) {
        uint8_t q[1100];
        tgl_rtp_packet r;
        memset(&r, 0, sizeof r);
        r.payload_n = tgl_h264_pk_next(&pk, q, sizeof q, &last);
        CHECK(r.payload_n);
        r.payload = q; r.pt = 102; r.ssrc = 7; r.seq = (*seq)++; r.ts = ts; r.marker = last;
        CHECK(tgl_video_rtp(v, &r, now) == 1);
    }
    tgl_video_pump(v, NULL, 1, now, 0, 50);
    tgl_video_work(v);
}

static void test_engine(int soft)
{
    static rig r;
    tgl_video_opts o;
    tgl_video *v;
    tgl_video_tx_cfg tx;
    tgl_video_rx_cfg rx;
    tgl_video_stats st;
    tgl_video_frame f;
    tgl_h264_params ps;
    static uint8_t unit_[4096], y[320 * 240], uv[320 * 120];
    size_t n;
    unsigned serial = 0;
    uint16_t seq = 100;
    int64_t now;
    int i;
    rig_new(&r, 0);
    memset(&o, 0, sizeof o);
    o.hw = r.o; o.soft_h264 = soft; o.device_class = 0;
    v = tgl_video_new(&o);
    tgl_video_start(v, r.n.now);
    CHECK(tgl_video_hw_usable(v, 0) && tgl_video_hw_usable(v, 1) == soft);
    memset(&tx, 0, sizeof tx);
    tx.ssrc = 5; tx.pt = 102; tx.h264 = 1; tx.vp8_pt = 100;
    tgl_video_set_tx(v, &tx);
    for (i = 0; i < 30; i++) {
        r.n.now += 90;
        tgl_video_capture(v, y, 320, uv, 320, 320, 240, 0, r.n.now);
        tgl_video_work(v);
    }
    tgl_video_stats_get(v, &st);
    CHECK(st.codec_tx == TGL_VIDEO_H264 && st.hw && st.hw_backend == TGL_VHW_WRITER && st.frames_out > 20 && st.keys_tx >= 1 && !st.hw_errors);
    if (!soft) {
        /* every writer stops: VP8 takes over, and nothing is left running */
        r.n.stall_new = 1;
        if (r.n.last) r.n.last->stalled = 1;
        for (i = 0; i < 200 && st.codec_tx == TGL_VIDEO_H264; i++) {
            if (r.n.last) r.n.last->stalled = 1;
            r.n.now += 90;
            tgl_video_capture(v, y, 320, uv, 320, 320, 240, 0, r.n.now);
            tgl_video_work(v);
            tgl_video_stats_get(v, &st);
        }
        CHECK(st.codec_tx == TGL_VIDEO_VP8 && st.fallbacks == 1 && st.hw_stalls == TGL_VWRITER_FAULTS && r.n.alive == 0);
        CHECK(!tgl_video_hw_usable(v, 0));
    } else {
        memset(&rx, 0, sizeof rx);
        rx.ssrc = 7; rx.pt = 100; rx.h264_pt = 102;
        tgl_video_set_rx(v, &rx);
        now = r.n.now;
        n = real_picture(unit_, &ps);
        for (i = 0; i < 3; i++) deliver(v, unit_, n, &ps, &seq, 3000u * (uint32_t)i, now + 66 * i);
        CHECK(tgl_video_frame_get(v, &serial, &f) && !f.picture && f.w == 32 && f.h == 32);
        CHECK(f.y[0] == pix(0, 0, 0) && f.y[5 * f.w + 9] == pix(0, 9, 5) && f.u[3] == pix(1, 3, 0) && f.v[3] == pix(2, 3, 0));
        tgl_video_stats_get(v, &st);
        CHECK(st.codec_rx == TGL_VIDEO_H264 && st.frames_in == 3 && !st.hw_errors);
        /* pictures the decoder cannot take: after a few, H.264 is no longer accepted */
        for (i = 3; i < 20 && tgl_video_hw_usable(v, 1); i++) {
            static const uint8_t bad[] = { 0, 0, 0, 6, 0x65, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
            deliver(v, bad, sizeof bad, &ps, &seq, 3000u * (uint32_t)i, now + 66 * i);
        }
        CHECK(!tgl_video_hw_usable(v, 1));
    }
    tgl_video_free(v);
    CHECK(r.n.alive == 0 && r.direct.pictures == 0);
    tgl_vwriter_free(r.v);
}

int main(void)
{
    test_parser();
    test_choice();
    test_flow();
    test_one_encoder();
    test_stalls();
    test_engine(0);
    test_engine(1);
    puts("test_vwriter: ok");
    return 0;
}
