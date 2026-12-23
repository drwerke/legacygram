/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Host tests of H.264 over RTP, under ASan: single NAL units, STAP-A and FU-A both ways, parameter sets, avcC, SPS sizes,
 * reassembly with loss, reordering, duplicates and wrap, and hostile input. */
#include "tgl_h264rtp.h"
#include "tgl_vp8rtp.h"
#include "h264_fake.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check_fail(const char *f, int l, const char *e) { fprintf(stderr, "FAIL %s:%d: %s\n", f, l, e); exit(1); }
#define CHECK(c) do { if (!(c)) check_fail(__FILE__, __LINE__, #c); } while (0)
static unsigned rng = 1;
static unsigned rnd(void) { rng = rng * 1664525u + 1013904223u; return rng >> 8; }
#define MAXP TGL_VP8_MAX_PAYLOAD

static void test_sets(void)
{
    static const int sz[][2] = { { 320, 240 }, { 480, 360 }, { 640, 480 }, { 1280, 720 }, { 720, 1280 }, { 1920, 1080 }, { 176, 144 } };
    size_t i, n, an;
    tgl_h264_params a, b;
    uint8_t avcc[400], frame[600];
    int w, h, changed;
    for (i = 0; i < sizeof sz / sizeof sz[0]; i++) {
        h264_fake_params(&a, sz[i][0], sz[i][1]);
        CHECK(tgl_h264_sps_size(a.sps, (size_t)a.sps_n, &w, &h) && w == sz[i][0] && h == sz[i][1]);
        CHECK(!tgl_h264_sps_size(a.sps, 4, &w, &h));
    }
    an = tgl_h264_avcc_build(&a, avcc, sizeof avcc);
    CHECK(an > 0 && tgl_h264_avcc_parse(avcc, an, &b) == 4 && b.sps_n == a.sps_n && b.pps_n == a.pps_n && !memcmp(a.sps, b.sps, (size_t)a.sps_n));
    CHECK(!tgl_h264_avcc_build(&a, avcc, an - 1));
    for (i = 0; i < an; i++) CHECK(!tgl_h264_avcc_parse(avcc, i, &b));
    /* sets inside a frame are taken out; a change is seen once */
    memset(&b, 0, sizeof b);
    n = 0;
    n = h264_fake_add(frame, n, a.sps, (size_t)a.sps_n);
    n = h264_fake_add(frame, n, a.pps, (size_t)a.pps_n);
    n = h264_fake_add(frame, n, (const uint8_t *)"\x65zz", 3);
    CHECK(tgl_h264_take_sets(frame, n, &b, &changed) == 7 && changed && tgl_h264_is_idr(frame, 7) && b.sps_n == a.sps_n);
    CHECK(tgl_h264_take_sets(frame, 7, &b, &changed) == 7 && !changed);
    CHECK(tgl_h264_take_sets(frame, 6, &b, &changed) == 0);              /* a length past the end */
}

/* A frame of the given unit sizes (the first one an IDR when key), packetized; returns the number of packets. */
typedef struct { uint16_t seq; uint32_t ts; int marker; size_t n; uint8_t d[MAXP]; } wire;
static size_t make(int k, int key, uint8_t *f)
{
    uint8_t u[20000];
    size_t n = 0, len, i;
    int units = 1 + k % 3, j;
    for (j = 0; j < units; j++) {
        len = 2 + (size_t)((k * 977 + j * 3111) % (k % 5 ? 900 : 9000));
        if (k % 7 == 3) len = MAXP + (size_t)(k % 3) - 1;                  /* around the largest single packet */
        u[0] = key ? 0x65 : 0x41;
        for (i = 1; i < len; i++) u[i] = (uint8_t)(k * 31 + j + i);
        n = h264_fake_add(f, n, u, len);
    }
    return n;
}
static int split(const uint8_t *f, size_t n, const tgl_h264_params *ps, uint32_t ts, uint16_t *seq, wire *w, int max)
{
    tgl_h264_pk pk;
    int need = tgl_h264_pk_init(&pk, f, n, 4, ps, MAXP), i = 0, last = 0;
    CHECK(need > 0 && need <= max);
    while (!last) {
        int o = -1;
        CHECK(i < max);
        w[i].n = tgl_h264_pk_next(&pk, w[i].d, MAXP, &last);
        CHECK(w[i].n > 0 && w[i].n <= MAXP && tgl_h264_peek(w[i].d, w[i].n, &o) == 0);
        w[i].seq = (*seq)++; w[i].ts = ts; w[i].marker = last;
        i++;
    }
    CHECK(i == need && !tgl_h264_pk_next(&pk, w[0].n ? (uint8_t[MAXP]){0} : NULL, MAXP, &last));
    return i;
}

static void test_packets(void)
{
    static wire w[64];
    static uint8_t f[40000], out[40000];
    tgl_h264_params ps;
    uint16_t seq = 0;
    int k, i, c;
    h264_fake_params(&ps, 640, 480);
    for (k = 0; k < 200; k++) {
        int key = k % 10 == 0, changed;
        size_t n = make(k, key, f), len = 0, fu = (size_t)-1, plain;
        tgl_h264_params got;
        c = split(f, n, &ps, (uint32_t)k, &seq, w, 64);
        if (key) CHECK((w[0].d[0] & 0x1f) == 24);                        /* STAP-A with the sets goes first */
        else CHECK((w[0].d[0] & 0x1f) != 24);
        for (i = 0; i < c; i++) CHECK(tgl_h264_append(w[i].d, w[i].n, out, sizeof out, &len, &fu) == 0);
        CHECK(fu == (size_t)-1);
        memset(&got, 0, sizeof got);
        plain = tgl_h264_take_sets(out, len, &got, &changed);
        CHECK(plain == n && !memcmp(out, f, n) && changed == key);
    }
    /* a fragment without its start, and one without room */
    {
        size_t len = 0, fu = (size_t)-1;
        uint8_t mid[] = { 0x7c, 0x05, 1, 2 }, st[] = { 0x7c, 0x85, 1, 2 };
        CHECK(tgl_h264_append(mid, sizeof mid, out, sizeof out, &len, &fu) != 0);
        CHECK(tgl_h264_append(st, sizeof st, out, 6, &len, &fu) != 0);
    }
}

/* The stream through loss, delay and duplication, reassembled by the shared window: every frame that comes out is one that went
 * in, in order, and a gap is only bridged by a key frame. */
static void run_stream(int loss, int jitter, int dup, int nacks, int no_marker, int *delivered, int *plis)
{
    static wire hist[65536];
    static struct { int64_t due; int idx; } q[4096];
    static uint8_t f[40000], out[TGL_VP8_MAX_FRAME];
    tgl_vp8rx *r = tgl_vp8rx_new();
    tgl_h264_params ps;
    uint16_t seq = 65000;
    int nq = 0, k = 0, last_frame = -1, want_key = 1, i;
    int64_t now, last_pli = -1000;
    CHECK(r);
    tgl_vp8rx_set_h264(r, 1);
    h264_fake_params(&ps, 1280, 720);
    *delivered = 0; *plis = 0;
    for (now = 0; now < 600 * 66 + 3000; now += 2) {
        if (now % 66 == 0 && k < 600) {
            static wire w[64];
            size_t n = make(k, want_key, f);
            int c = split(f, n, &ps, (uint32_t)k * 6000u + (want_key ? 1 : 0), &seq, w, 64);
            want_key = 0;
            for (i = 0; i < c; i++) {
                if (no_marker) w[i].marker = 0;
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
            int key, frame, changed;
            tgl_h264_params got;
            if (!tgl_vp8rx_pop(r, now, 60, out, sizeof out, &n, &key, &ts, &ls)) break;
            frame = (int)(ts / 6000u);
            want = make(frame, (int)(ts % 6000u), f);
            memset(&got, 0, sizeof got);
            n = tgl_h264_take_sets(out, n, &got, &changed);
            CHECK(n == want && !memcmp(out, f, n) && key == (int)(ts % 6000u));
            CHECK(frame > last_frame && (key || frame == last_frame + 1));
            last_frame = frame; (*delivered)++;
        }
        {
            uint16_t s[32];
            int c = tgl_vp8rx_nacks(r, now, 60, s, 32);
            for (i = 0; i < c && nacks; i++) if ((int)(rnd() % 100) >= loss && nq < 4090) { q[nq].due = now + 60; q[nq].idx = s[i]; nq++; }
        }
        if (tgl_vp8rx_need_key(r) && now - last_pli >= 500) { last_pli = now; want_key = 1; (*plis)++; }
    }
    tgl_vp8rx_free(r);
}

static void test_reassembly(void)
{
    int d, p;
    rng = 7;
    run_stream(0, 0, 0, 1, 0, &d, &p);
    CHECK(d == 600);
    run_stream(0, 100, 10, 1, 0, &d, &p); 
    CHECK(d == 600);
    run_stream(0, 0, 0, 1, 1, &d, &p);            /* no marker: the next time stamp closes the frame */
    CHECK(d == 599);
    run_stream(10, 30, 0, 1, 0, &d, &p);
    printf("  H.264, 10%% loss with NACK: %d of 600 frames, %d key requests\n", d, p);
    CHECK(d > 500);
    run_stream(5, 30, 0, 0, 0, &d, &p);
    printf("  H.264, 5%% loss without NACK: %d of 600 frames, %d key requests\n", d, p);
    CHECK(d > 40 && p > 5);
}

static void test_hostile(void)
{
    tgl_vp8rx *r = tgl_vp8rx_new();
    static uint8_t out[TGL_VP8_MAX_FRAME];
    uint8_t p[1800];
    int it;
    size_t i, n;
    uint32_t ts;
    uint16_t ls, s[64];
    int key;
    CHECK(r);
    tgl_vp8rx_set_h264(r, 1);
    rng = 99;
    for (it = 0; it < 300000; it++) {
        size_t len = rnd() % (it % 3 ? 40 : sizeof p + 1), len2 = 0, fu = (size_t)-1;
        uint8_t *x = (uint8_t *)malloc(len ? len : 1), small[64];
        tgl_h264_params ps;
        tgl_h264_pk pk;
        int changed, w, h, last, o;
        for (i = 0; i < len && i < 40; i++) p[i] = (uint8_t)rnd();
        if (len > 8 && rnd() % 2) { static const uint8_t t[] = { 24, 28, 5, 7, 1 }; p[0] = t[rnd() % 5]; if (p[0] == 24) p[1] = 0; }
        if (len > 8 && rnd() % 4 == 0) { p[0] = 0; p[1] = 0; p[2] = 0; p[3] = (uint8_t)(rnd() % 8); p[4] = 0x67; }
        memcpy(x, p, len);                                   /* exact size: a read past the end is an ASan error */
        (void)tgl_h264_peek(x, len, &o);
        (void)tgl_h264_append(x, len, small, rnd() % sizeof small, &len2, &fu);
        (void)tgl_h264_avcc_parse(x, len, &ps);
        memset(&ps, 0, sizeof ps);
        (void)tgl_h264_sps_size(x, len, &w, &h);
        if (len >= 5) { x[4] = 0x67; (void)tgl_h264_sps_size(x + 4, len - 4, &w, &h); }
        if (tgl_h264_pk_init(&pk, x, len, rnd() % 2 ? 4 : 2, NULL, 8 + rnd() % 40) > 0) {
            uint8_t pay[64];
            int guard = 0;
            last = 0;
            while (!last && guard++ < 4000 && tgl_h264_pk_next(&pk, pay, 48, &last)) if (pk.len > 100000) break;
        }
        tgl_vp8rx_put(r, (uint16_t)(rnd() % (it % 7 ? 400 : 65536)), rnd() % 5, rnd() % 4 == 0, x, len, it);
        (void)tgl_h264_take_sets(x, len, &ps, &changed);
        free(x);
        while (tgl_vp8rx_pop(r, it, (int)(rnd() % 500), out, rnd() % 7 ? sizeof out : 100, &n, &key, &ts, &ls)) { }
        if (it % 100 == 0) (void)tgl_vp8rx_nacks(r, it, 50, s, 64);
    }
    tgl_vp8rx_free(r);
}

int main(void)
{
    test_sets();
    test_packets();
    test_reassembly();
    test_hostile();
    puts("test_h264rtp: OK");
    return 0;
}
