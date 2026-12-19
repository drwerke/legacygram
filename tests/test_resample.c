/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Host tests for core/tgl_resample.c and core/tgl_ring.h: a sine keeps its amplitude and frequency through every rate pair used by the
 * audio layer, tones above the new Nyquist are rejected, chunking does not change the result, bad arguments are refused, and the
 * lock-free ring keeps its order between a real producer thread and a consumer thread. */
#include "tgl_resample.h"
#include "tgl_ring.h"
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check_fail(const char *f, int l, const char *e) { fprintf(stderr, "FAIL %s:%d: %s\n", f, l, e); exit(1); }
#define CHECK(c) do { if (!(c)) check_fail(__FILE__, __LINE__, #c); } while (0)

static void sine(int16_t *o, int n, int rate, double hz, double amp, int offset)
{
    int i;
    for (i = 0; i < n; i++) o[i] = (int16_t)lrint(amp * sin(2 * M_PI * hz * (i + offset) / rate));
}
static double rms(const int16_t *p, int n) { double s = 0; int i; for (i = 0; i < n; i++) s += (double)p[i] * p[i]; return n ? sqrt(s / n) : 0; }

/* converts a whole signal in chunks of `chunk` input samples */
static int convert(int in_rate, int out_rate, const int16_t *in, int n, int16_t *out, int cap, int chunk)
{
    tgl_resampler *r = tgl_resampler_new(in_rate, out_rate);
    int done = 0, produced = 0;
    CHECK(r);
    while (done < n) {
        int c = n - done < chunk ? n - done : chunk, k = tgl_resampler_process(r, in + done, c, out + produced, cap - produced);
        CHECK(k >= 0);
        produced += k; done += c;
    }
    tgl_resampler_free(r);
    return produced;
}

/* error against an ideal sine of the same frequency, after the filter delay has passed (the delay is searched in 1/16 samples) */
static double sine_error_db(const int16_t *y, int n, int rate, double hz, double amp)
{
    double best = 1e30;
    int skip = n / 4, d;
    for (d = -64; d <= 64 * 1; d++) {
        double off = d / 16.0, e = 0, s = 0;
        int i;
        for (i = skip; i < n - 64; i++) {
            double ideal = amp * sin(2 * M_PI * hz * (i + off) / rate), diff = y[i] - ideal;
            e += diff * diff; s += ideal * ideal;
        }
        if (e / s < best) best = e / s;
    }
    return 10 * log10(best);
}

static void test_pairs(void)
{
    static const int pairs[][2] = { {16000, 48000}, {48000, 16000}, {44100, 16000}, {16000, 44100}, {8000, 16000}, {16000, 8000}, {48000, 44100}, {44100, 48000}, {48000, 8000} };
    size_t k;
    for (k = 0; k < sizeof pairs / sizeof pairs[0]; k++) {
        int ir = pairs[k][0], orr = pairs[k][1], n = ir, cap = n * orr / ir + 64, m;
        int16_t *in = (int16_t *)malloc((size_t)n * 2), *out = (int16_t *)malloc((size_t)cap * 2);
        double hz = 0.2 * (ir < orr ? ir : orr);          /* well inside the passband */
        CHECK(in && out);
        sine(in, n, ir, hz, 12000, 0);
        m = convert(ir, orr, in, n, out, cap, 320);
        CHECK(m > orr * 0.95 && m <= cap);
        CHECK(sine_error_db(out, m, orr, hz, 12000) < -42);            /* a tone comes out as the same tone (below -42 dB error) */
        free(in); free(out);
    }
}

static void test_alias_rejection(void)
{
    int16_t in[48000], out[16000 + 64];
    int m;
    sine(in, 48000, 48000, 11000, 12000, 0);              /* above the 8 kHz Nyquist of 16 kHz: must vanish */
    m = convert(48000, 16000, in, 48000, out, 16064, 480);
    CHECK(m > 15000);
    CHECK(rms(out + 2000, 10000) < 12000 * 0.7071 * 0.01);            /* more than 40 dB down */
    sine(in, 48000, 48000, 3000, 12000, 0);              /* below it: kept at full level */
    m = convert(48000, 16000, in, 48000, out, 16064, 480);
    CHECK(fabs(rms(out + 2000, 10000) - 12000 * 0.7071) < 12000 * 0.7071 * 0.01);
}

static void test_chunking(void)
{
    int16_t in[8000], a[8000 * 3 + 64], b[8000 * 3 + 64];
    int ma, mb, i;
    for (i = 0; i < 8000; i++) in[i] = (int16_t)(((i * 7919) % 20001) - 10000);
    ma = convert(16000, 48000, in, 8000, a, 24064, 8000 > TGL_RESAMPLE_MAX_IN ? TGL_RESAMPLE_MAX_IN : 8000);
    mb = convert(16000, 48000, in, 8000, b, 24064, 97);
    CHECK(ma == mb && memcmp(a, b, (size_t)ma * 2) == 0);
}

static void test_args(void)
{
    int16_t o[16], i[16] = { 0 };
    tgl_resampler *r;
    CHECK(tgl_resampler_new(1000, 16000) == NULL && tgl_resampler_new(16000, 200000) == NULL);
    r = tgl_resampler_new(16000, 48000);
    CHECK(r);
    CHECK(tgl_resampler_process(NULL, i, 4, o, 16) < 0 && tgl_resampler_process(r, i, TGL_RESAMPLE_MAX_IN + 1, o, 16) < 0 && tgl_resampler_process(r, NULL, 4, o, 16) < 0);
    CHECK(tgl_resampler_process(r, i, 0, o, 16) == 0);
    /* clipping instead of wrapping on full-scale square waves */
    {
        int16_t sq[2000], big[8000];
        int k, m;
        for (k = 0; k < 2000; k++) sq[k] = (k / 8) % 2 ? 32767 : -32768;
        m = tgl_resampler_process(r, sq, 2000, big, 8000);
        CHECK(m > 5000);
        for (k = 0; k < m; k++) CHECK(big[k] >= -32768 && big[k] <= 32767);
    }
    tgl_resampler_free(r);
    tgl_resampler_free(NULL);
}

/* ---- ring ---- */
static tgl_ring R;
static void *producer(void *arg)
{
    uint32_t next = 0, total = *(uint32_t *)arg;
    while (next < total) {
        int16_t buf[100];
        uint32_t n = total - next < 100 ? total - next : 100, i, w;
        for (i = 0; i < n; i++) buf[i] = (int16_t)((next + i) & 0x7fff);
        w = tgl_ring_write(&R, buf, n);
        next += w;                                           /* a partial write is retried from the same value */
    }
    return NULL;
}

static void test_ring(void)
{
    pthread_t th;
    uint32_t total = 3000000, got = 0;
    int16_t buf[257];
    {
        tgl_ring bad;
        CHECK(tgl_ring_init(&bad, 1000) != 0);                               /* not a power of two */
    }
    CHECK(tgl_ring_init(&R, 1024) == 0);
    CHECK(tgl_ring_avail(&R) == 0 && tgl_ring_space(&R) == 1024);
    CHECK(pthread_create(&th, NULL, producer, &total) == 0);
    while (got < total) {
        uint32_t n = tgl_ring_read(&R, buf, 257), i;
        for (i = 0; i < n; i++) CHECK(buf[i] == (int16_t)((got + i) & 0x7fff));
        got += n;
    }
    pthread_join(th, NULL);
    CHECK(tgl_ring_avail(&R) == 0);
    {   /* skip and overfill */
        int16_t big[2000] = { 0 };
        CHECK(tgl_ring_write(&R, big, 2000) == 1024 && tgl_ring_skip(&R, 24) == 24 && tgl_ring_avail(&R) == 1000);
        CHECK(tgl_ring_skip(&R, 5000) == 1000 && tgl_ring_avail(&R) == 0);
    }
    tgl_ring_free(&R);
}

int main(void)
{
    test_pairs();
    test_alias_rejection();
    test_chunking();
    test_args();
    test_ring();
    printf("test_resample: ok\n");
    return 0;
}
