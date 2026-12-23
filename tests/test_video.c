/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Host tests of the picture's plumbing, all under ASan: VP8 payload and reassembly with loss, reordering and duplicates; hostile
 * packets; the RTCP feedback builders and parser; the scaler; and the codec engine fed with hostile bit streams. The call end to end
 * is in test_callaudio. */
#include "tgl_rtcp.h"
#include "tgl_video.h"
#include "tgl_vp8rtp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check_fail(const char *f, int l, const char *e) { fprintf(stderr, "FAIL %s:%d: %s\n", f, l, e); exit(1); }
#define CHECK(c) do { if (!(c)) check_fail(__FILE__, __LINE__, #c); } while (0)
static unsigned rng = 1;
static unsigned rnd(void) { rng = rng * 1664525u + 1013904223u; return rng >> 8; }

typedef struct { uint16_t seq; uint32_t ts; int marker; size_t n; uint8_t d[TGL_VP8_MAX_PAYLOAD]; } wire;

/* A fake encoded frame: a real-looking header (so that key frames are recognised), then bytes that depend on the frame number. */
static size_t make_frame(int k, int key, uint8_t *f)
{
    size_t n = 200 + (size_t)(k * 977 % 5000), i;
    for (i = 0; i < n; i++) f[i] = (uint8_t)(k * 31 + i);
    f[0] = key ? 0x10 : 0x11;
    if (key) { f[3] = 0x9d; f[4] = 0x01; f[5] = 0x2a; f[6] = 240; f[7] = 0; f[8] = 180; f[9] = 0; }
    return n;
}

static int split(const uint8_t *f, size_t n, unsigned pid, uint32_t ts, uint16_t *seq, wire *w, int max)
{
    int i, last = 0;
    for (i = 0; i < max && !last; i++) {
        w[i].n = tgl_vp8_packetize(f, n, pid, i, w[i].d, sizeof w[i].d, &last);
        CHECK(w[i].n > TGL_VP8_DESC && w[i].n <= TGL_VP8_MAX_PAYLOAD);
        w[i].seq = (*seq)++; w[i].ts = ts; w[i].marker = last;
    }
    CHECK(last);
    return i;
}

/* A stream of 600 frames through a network that loses, delays and doubles packets, with retransmission on request. Every frame that
 * comes out must be exactly one that went in, in order; without loss all of them do. */
static void run_stream(int loss, int jitter, int dup, int answer_nacks, int *delivered, int *plis)
{
    static wire hist[65536];
    static struct { int64_t due; int idx; } q[4096];
    tgl_vp8rx *r = tgl_vp8rx_new();
    uint8_t *f = malloc(TGL_VP8_MAX_FRAME), *out = malloc(TGL_VP8_MAX_FRAME);
    uint16_t seq = 65000;                              /* wraps on the way */
    int nq = 0, k = 0, last_frame = -1, want_key = 1, i;
    int64_t now, last_pli = -1000;
    CHECK(r && f && out);
    *delivered = 0; *plis = 0;
    for (now = 0; now < 600 * 66 + 3000; now += 2) {
        if (now % 66 == 0 && k < 600) {
            wire w[16];
            size_t n = make_frame(k, want_key, f);
            int c = split(f, n, (unsigned)k, (uint32_t)k * 6000u + (want_key ? 1 : 0), &seq, w, 16);
            want_key = 0;
            for (i = 0; i < c; i++) {
                hist[w[i].seq] = w[i];
                if ((int)(rnd() % 100) < loss) continue;
                CHECK(nq + 2 < 4096);
                q[nq].due = now + 20 + (jitter ? (int)(rnd() % (unsigned)jitter) : 0); q[nq].idx = w[i].seq; nq++;
                if ((int)(rnd() % 100) < dup) { q[nq].due = now + 40; q[nq].idx = w[i].seq; nq++; }
            }
            k++;
        }
        for (i = 0; i < nq; i++) if (q[i].due <= now) {
            wire *w = &hist[q[i].idx];
            tgl_vp8rx_put(r, w->seq, w->ts, w->marker, w->d, w->n, now);
            q[i] = q[--nq]; i--;
        }
        for (;;) {
            size_t n = 0, want;
            uint32_t ts;
            uint16_t ls;
            int key, frame;
            if (!tgl_vp8rx_pop(r, now, 60, out, TGL_VP8_MAX_FRAME, &n, &key, &ts, &ls)) break;
            frame = (int)(ts / 6000u);
            want = make_frame(frame, (int)(ts % 6000u), f);
            CHECK(n == want && memcmp(out, f, n) == 0);
            CHECK(frame > last_frame && (key || frame == last_frame + 1));   /* a gap is only ever bridged by a key frame */
            last_frame = frame; (*delivered)++;
        }
        {
            uint16_t s[32];
            int c = tgl_vp8rx_nacks(r, now, 60, s, 32);
            for (i = 0; i < c && answer_nacks; i++) if ((int)(rnd() % 100) >= loss && nq < 4090) { q[nq].due = now + 60; q[nq].idx = s[i]; nq++; }
        }
        if (tgl_vp8rx_need_key(r) && now - last_pli >= 500) { last_pli = now; want_key = 1; (*plis)++; }
    }
    tgl_vp8rx_free(r); free(f); free(out);
}

static void test_reassembly(void)
{
    int d, p;
    rng = 7;
    run_stream(0, 0, 0, 1, &d, &p);
    CHECK(d == 600);
    run_stream(0, 100, 10, 1, &d, &p);             /* reordering and duplicates */
    CHECK(d == 600);
    run_stream(10, 30, 0, 1, &d, &p);              /* 10 % loss, repaired by NACK */
    printf("  10%% loss with NACK: %d of 600 frames, %d key requests\n", d, p);
    CHECK(d > 540);
    run_stream(10, 30, 0, 0, &d, &p);              /* and only key frames to recover with */
    printf("  10%% loss without NACK: %d of 600 frames, %d key requests\n", d, p);
    CHECK(d > 60 && p > 5);
}

static void test_hostile_packets(void)
{
    tgl_vp8rx *r = tgl_vp8rx_new();
    uint8_t *out = malloc(TGL_VP8_MAX_FRAME), p[1800];
    int it;
    size_t n, i;
    uint32_t ts;
    uint16_t ls, s[64];
    int key;
    CHECK(r && out);
    rng = 99;
    for (it = 0; it < 300000; it++) {
        size_t len = rnd() % (sizeof p + 1);
        for (i = 0; i < len && i < 24; i++) p[i] = (uint8_t)rnd();
        if (len > 16 && rnd() % 3 == 0) { p[0] = 0x10; p[1] = 0x10; p[2] = 0; p[3] = 0; p[4] = 0x9d; p[5] = 1; p[6] = 0x2a; }
        /* exact-size copy: any read past the packet is an ASan error */
        {
            uint8_t *x = malloc(len ? len : 1);
            memcpy(x, p, len);
            tgl_vp8rx_put(r, (uint16_t)(rnd() % (it % 7 ? 400 : 65536)), rnd() % 5, rnd() % 4 == 0, x, len, it);
            free(x);
        }
        while (tgl_vp8rx_pop(r, it, (int)(rnd() % 500), out, rnd() % 7 ? TGL_VP8_MAX_FRAME : 100, &n, &key, &ts, &ls)) { }
        if (it % 100 == 0) (void)tgl_vp8rx_nacks(r, it, 50, s, 64);
    }
    tgl_vp8rx_free(r); free(out);
}

/* What is lost on a bad link is asked for a few times with growing pauses, then given up; a long gap is not asked for at all. */
static void test_nack_limits(void)
{
    tgl_vp8rx *r = tgl_vp8rx_new();
    uint8_t first[14] = { 0x10, 0x10, 0x02, 0x00, 0x9d, 0x01, 0x2a, 0x40, 0x01, 0xf0, 0x00, 0, 0, 0 }, more[4] = { 0, 1, 2, 3 };
    uint16_t s[64];
    int64_t t;
    int total = 0, i, n;
    CHECK(r);
    tgl_vp8rx_put(r, 100, 1, 1, first, sizeof first, 0);
    tgl_vp8rx_put(r, 103, 2, 0, more, sizeof more, 0);                     /* 101 and 102 never arrive */
    for (t = 0; t < 5000; t += 5) total += tgl_vp8rx_nacks(r, t, 100, s, 64);
    CHECK(total == 2 * 4);
    tgl_vp8rx_put(r, 500, 3, 0, more, sizeof more, 5000);                  /* a blackout: hundreds are missing */
    for (t = 5000, total = 0; t < 8000; t += 5) total += tgl_vp8rx_nacks(r, t, 100, s, 64);
    CHECK(total == 0 && tgl_vp8rx_need_key(r));
    tgl_vp8rx_reset(r);                                                    /* many small gaps: a ceiling each second */
    tgl_vp8rx_put(r, 100, 1, 1, first, sizeof first, 0);
    for (i = 1; i <= 100; i++) tgl_vp8rx_put(r, (uint16_t)(100 + 2 * i), 2, 0, more, sizeof more, 0);
    for (t = 0, total = 0; t < 990; t += 5) { n = tgl_vp8rx_nacks(r, t, 100, s, 16); total += n; }
    CHECK(total <= 75);                                                    /* 60, plus the last call's overshoot */
    tgl_vp8rx_free(r);
}

static void test_rtcp_feedback(void)
{
    uint8_t b[256];
    tgl_rtcp_fb fb;
    uint16_t seqs[5] = { 65534, 65535, 3, 200, 201 };
    size_t n;
    int i, it;
    n = tgl_rtcp_build_nack(b, sizeof b, 1, 42, seqs, 5);
    CHECK(n && tgl_rtcp_parse_fb(b, n, 42, &fb) == TGL_OK && fb.nnack == 5);
    for (i = 0; i < 5; i++) CHECK(fb.nack[i] == seqs[i]);
    CHECK(tgl_rtcp_parse_fb(b, n, 43, &fb) == TGL_OK && fb.nnack == 0);
    n = tgl_rtcp_build_pli(b, sizeof b, 1, 42);
    CHECK(n == 12 && tgl_rtcp_parse_fb(b, n, 42, &fb) == TGL_OK && fb.key_request);
    n = tgl_rtcp_build_remb(b, sizeof b, 1, 42, 160000);
    CHECK(n == 24 && tgl_rtcp_parse_fb(b, n, 42, &fb) == TGL_OK && fb.remb_bps == 160000);
    rng = 3;
    for (it = 0; it < 200000; it++) {
        size_t len = rnd() % 80, k;
        uint8_t *x = malloc(len ? len : 1);
        for (k = 0; k < len; k++) x[k] = (uint8_t)rnd();
        if (len >= 4) { x[0] = (uint8_t)(0x80 | (rnd() & 31)); x[1] = (uint8_t)(200 + rnd() % 8); x[2] = 0; x[3] = (uint8_t)(rnd() % 16); }
        if (len >= 16 && rnd() % 2) { memset(x + 8, 0, 4); x[11] = 42; memcpy(x + 12, "REMB", 4); }
        (void)tgl_rtcp_parse_fb(x, len, 42, &fb);
        free(x);
    }
}

static void test_scaler(void)
{
    uint8_t *y = malloc(480 * 360), *uv = malloc(480 * 180), *d = malloc(480 * 360 * 2);
    int w, h, r, x;
    CHECK(y && uv && d);
    for (h = 0; h < 360; h++) for (w = 0; w < 480; w++) y[h * 480 + w] = (uint8_t)(w < 240 ? (h < 180 ? 10 : 20) : (h < 180 ? 30 : 40));
    memset(uv, 128, 480 * 180);
    for (r = 0; r < 360; r += 90) {                   /* the four turns move the four quadrants round */
        int dw = r % 180 ? 180 : 240, dh = r % 180 ? 240 : 180;
        static const int tl[4] = { 10, 20, 40, 30 };
        tgl_video_scale_nv12(y, 480, uv, 480, 480, 360, r, d, dw, dh);
        CHECK(d[dw * 10 + 10] == tl[r / 90]);
        for (x = dw * dh; x < dw * dh * 3 / 2; x++) CHECK(d[x] == 128);
    }
    /* the upright path is a loop of its own: the same picture as the general one gives, turned back */
    for (x = 0; x < 300; x++) {
        int sw = 16 + (int)(rnd() % 200) * 2, sh = 16 + (int)(rnd() % 150) * 2, dw = 2 + (int)(rnd() % 120) * 2, dh = 2 + (int)(rnd() % 120) * 2, k, a, b;
        uint8_t *sy = malloc((size_t)sw * sh), *suv = malloc((size_t)sw * sh / 2), *up = malloc((size_t)dw * dh * 3 / 2), *side = malloc((size_t)dw * dh * 3 / 2);
        for (k = 0; k < sw * sh; k++) sy[k] = (uint8_t)rnd();
        for (k = 0; k < sw * sh / 2; k++) suv[k] = (uint8_t)rnd();
        tgl_video_scale_nv12(sy, sw, suv, sw, sw, sh, 0, up, dw, dh);
        tgl_video_scale_nv12(sy, sw, suv, sw, sw, sh, 90, side, dh, dw);
        for (k = 0; k < 3; k++) {
            int w = k ? dw / 2 : dw, h = k ? dh / 2 : dh;
            size_t at = k ? (size_t)dw * dh + (size_t)(k - 1) * w * h : 0;
            for (b = 0; b < w; b++) for (a = 0; a < h; a++) CHECK(side[at + (size_t)b * h + a] == up[at + (size_t)(h - 1 - a) * w + b]);
        }
        free(sy); free(suv); free(up); free(side);
    }
    /* odd shapes and tiny sources stay in bounds (ASan) */
    for (x = 0; x < 2000; x++) {
        int sw = 16 + (int)(rnd() % 200) * 2, sh = 16 + (int)(rnd() % 100) * 2, dw = 2 + (int)(rnd() % 160) * 2, dh = 2 + (int)(rnd() % 120) * 2;
        uint8_t *sy = malloc((size_t)sw * sh), *suv = malloc((size_t)sw * sh / 2), *out = malloc((size_t)dw * dh * 3 / 2);
        memset(sy, 1, (size_t)sw * sh); memset(suv, 2, (size_t)sw * sh / 2);
        tgl_video_scale_nv12(sy, sw, suv, sw, sw, sh, (int)(rnd() % 4) * 90, out, dw, dh);
        free(sy); free(suv); free(out);
    }
    free(y); free(uv); free(d);
}

/* Whatever bytes claim to be a picture, the decoder must survive them; several calls on the same object. */
static void test_hostile_stream(void)
{
    tgl_video_opts o;
    tgl_video *v;
    tgl_video_rx_cfg rx;
    int call, it;
    unsigned serial = 0;
    tgl_video_frame fr;
    memset(&o, 0, sizeof o);
    v = tgl_video_new(&o);
    CHECK(v);
    memset(&rx, 0, sizeof rx);
    rx.ssrc = 5; rx.pt = 100; rx.rtx_pt = 101; rx.rtx_ssrc = 6; rx.cvo_id = 13;
    rng = 11;
    for (call = 0; call < 3; call++) {
        uint16_t seq = 0;
        tgl_video_start(v, 1000);
        tgl_video_set_rx(v, &rx);
        for (it = 0; it < 20000; it++) {
            tgl_rtp_packet p;
            uint8_t pay[1200], ext[8], *x, *e;
            size_t len = 16 + rnd() % 900, k;
            memset(&p, 0, sizeof p);
            for (k = 0; k < len; k++) pay[k] = (uint8_t)rnd();
            pay[0] = 0x10; if (it % 3 == 0) { pay[1] &= (uint8_t)~1; pay[4] = 0x9d; pay[5] = 1; pay[6] = 0x2a; pay[7] = (uint8_t)rnd(); pay[8] = (uint8_t)(rnd() % 8); }
            for (k = 0; k < sizeof ext; k++) ext[k] = (uint8_t)rnd();
            if (it % 2) ext[0] = 0xD0;
            x = malloc(len); memcpy(x, pay, len);
            e = malloc(sizeof ext); memcpy(e, ext, sizeof ext);
            p.ssrc = it % 11 ? 5 : 6; p.pt = it % 11 ? 100 : 101; p.seq = seq++; p.ts = (uint32_t)it; p.marker = rnd() % 3 != 0;
            p.payload = x; p.payload_n = len; p.ext = e; p.ext_n = sizeof ext; p.ext_profile = it % 5 ? 0xBEDE : 0x1000;
            CHECK(tgl_video_rtp(v, &p, 1000 + it) == 1);
            free(x); free(e);
            tgl_video_pump(v, NULL, 1, 1000 + it, 0, 50);
            tgl_video_work(v);
            (void)tgl_video_frame_get(v, &serial, &fr);
        }
        tgl_video_stop(v);
    }
    tgl_video_free(v);
}

static int fake_ready(void *ctx) { (void)ctx; return TGL_VHW_DEC; }

/* Ten H.264 pictures at once after a hold-up are kept; ten of VP8, which this phone would never work off, are not. */
static void test_burst(void)
{
    static tgl_vhw hw;
    tgl_video_opts o;
    tgl_video *v;
    tgl_video_rx_cfg rx;
    tgl_video_stats st;
    int h264, i;
    hw.ready = fake_ready;
    memset(&o, 0, sizeof o);
    o.hw = &hw;
    for (h264 = 0; h264 < 2; h264++) {
        v = tgl_video_new(&o);
        CHECK(v);
        memset(&rx, 0, sizeof rx);
        rx.ssrc = 5; rx.pt = 100; rx.h264_pt = 102;
        tgl_video_start(v, 1000);
        tgl_video_set_rx(v, &rx);
        for (i = 0; i < 10; i++) {
            uint8_t vp8[16] = { 0x10, 0x10, 0, 0, 0x9d, 1, 0x2a, 64, 0, 64, 0 }, nal[16] = { 0x65, 0x88, 1, 2, 3 };
            tgl_rtp_packet p;
            memset(&p, 0, sizeof p);
            p.ssrc = 5; p.pt = h264 ? 102 : 100; p.seq = (uint16_t)i; p.ts = (uint32_t)i * 6000; p.marker = 1; p.payload = h264 ? nal : vp8; p.payload_n = 16;
            CHECK(tgl_video_rtp(v, &p, 1000) == 1);
        }
        tgl_video_pump(v, NULL, 1, 1001, 0, 50);
        tgl_video_stats_get(v, &st);
        CHECK(st.keys_rx == (h264 ? 9u : 10u));                  /* an IDR without parameter sets needs a picture before it */
        CHECK(h264 ? st.frames_dropped == 0 : st.frames_dropped > 0);
        tgl_video_free(v);
    }
}

int main(void)
{
    test_burst();
    test_reassembly();
    test_hostile_packets();
    test_rtcp_feedback();
    test_nack_limits();
    test_scaler();
    test_hostile_stream();
    printf("test_video: ok\n");
    return 0;
}
