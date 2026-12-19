/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_resample.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#define PHASES 256
#define ZEROS 6                    /* zero crossings of the low-rate sinc on each side of the centre */

struct tgl_resampler {
    int in_rate, out_rate, taps, half;
    uint64_t step, pos;            /* 32.32 fixed point, in input samples, relative to buf[0] */
    int16_t *coef;                 /* [PHASES][taps], Q14 */
    int16_t *buf; int fill, cap;
};

static double sinc(double x) { return fabs(x) < 1e-9 ? 1.0 : sin(M_PI * x) / (M_PI * x); }

tgl_resampler *tgl_resampler_new(int in_rate, int out_rate)
{
    tgl_resampler *r;
    double fc, ratio_down, *h;
    int p, k;
    if (in_rate < 4000 || in_rate > 96000 || out_rate < 4000 || out_rate > 96000) return NULL;
    r = (tgl_resampler *)calloc(1, sizeof *r);
    if (!r) return NULL;
    r->in_rate = in_rate; r->out_rate = out_rate;
    fc = out_rate < in_rate ? 0.94 * (double)out_rate / in_rate : 0.94;            /* cut-off relative to the input Nyquist */
    ratio_down = out_rate < in_rate ? (double)in_rate / out_rate : 1.0;
    r->half = (int)ceil(ZEROS * ratio_down) + 1;
    r->taps = 2 * r->half;
    r->step = (uint64_t)(((double)in_rate / out_rate) * 4294967296.0);
    h = (double *)malloc((size_t)r->taps * sizeof(double));
    r->coef = (int16_t *)malloc((size_t)PHASES * r->taps * sizeof(int16_t));
    r->cap = TGL_RESAMPLE_MAX_IN + r->taps + 8;
    r->buf = (int16_t *)calloc((size_t)r->cap, sizeof(int16_t));
    if (!h || !r->coef || !r->buf) { free(h); tgl_resampler_free(r); return NULL; }
    for (p = 0; p < PHASES; p++) {
        double f = (double)p / PHASES, sum = 0;
        for (k = 0; k < r->taps; k++) {
            double t = (double)(k - r->half + 1) - f;            /* distance of the tap from the output instant, in input samples */
            double x = t / r->half, w = fabs(x) >= 1 ? 0 : 0.42 + 0.5 * cos(M_PI * x) + 0.08 * cos(2 * M_PI * x);
            h[k] = fc * sinc(fc * t) * w;
            sum += h[k];
        }
        for (k = 0; k < r->taps; k++) {
            long v = lround(h[k] / sum * 16384.0);
            r->coef[p * r->taps + k] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        }
    }
    free(h);
    tgl_resampler_reset(r);
    return r;
}

void tgl_resampler_free(tgl_resampler *r)
{
    if (!r) return;
    free(r->coef); free(r->buf); free(r);
}

void tgl_resampler_reset(tgl_resampler *r)
{
    memset(r->buf, 0, (size_t)r->cap * sizeof(int16_t));
    r->fill = r->half - 1;                                       /* silence before the first sample */
    r->pos = (uint64_t)(r->half - 1) << 32;
}

int tgl_resampler_max_out(const tgl_resampler *r, int n) { return (int)(((int64_t)n * r->out_rate) / r->in_rate) + 4; }

int tgl_resampler_process(tgl_resampler *r, const int16_t *in, int n, int16_t *out, int max_out)
{
    int produced = 0, drop;
    if (!r || n < 0 || n > TGL_RESAMPLE_MAX_IN || (n && !in) || max_out < 0) return -1;
    if (r->fill + n > r->cap) return -1;
    if (n) memcpy(r->buf + r->fill, in, (size_t)n * sizeof(int16_t));
    r->fill += n;
    while (produced < max_out) {
        uint32_t i0 = (uint32_t)(r->pos >> 32);
        const int16_t *c, *s;
        int32_t acc = 0;
        int k;
        if ((int)i0 + r->half >= r->fill) break;                 /* the last tap would be beyond the data */
        c = r->coef + (size_t)((r->pos >> 24) & (PHASES - 1)) * r->taps;
        s = r->buf + i0 - r->half + 1;
        for (k = 0; k < r->taps; k++) acc += (int32_t)s[k] * c[k];
        acc = (acc + 8192) >> 14;
        out[produced++] = (int16_t)(acc > 32767 ? 32767 : acc < -32768 ? -32768 : acc);
        r->pos += r->step;
    }
    drop = (int)(r->pos >> 32) - r->half + 1;
    if (drop > 0) {
        if (drop > r->fill) drop = r->fill;
        memmove(r->buf, r->buf + drop, (size_t)(r->fill - drop) * sizeof(int16_t));
        r->fill -= drop;
        r->pos -= (uint64_t)drop << 32;
    }
    return produced;
}
