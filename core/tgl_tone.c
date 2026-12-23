/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_tone.h"
#include <math.h>
#include <string.h>

#define TONE_HZ 425
#define TONE_PEAK 5000.0          /* about -16 dB: clear at the ear, not painful on the loudspeaker */

void tgl_tone_init(tgl_tone *t, int rate)
{
    int i;
    memset(t, 0, sizeof *t);
    if (rate < 8000 || rate > 48000) return;             /* renders silence */
    t->rate = rate;
    for (i = 0; i <= 256; i++) t->wave[i] = (int16_t)lrint(TONE_PEAK * sin(i * (2 * 3.14159265358979323846 / 256)));
    t->step = (uint32_t)(((uint64_t)TONE_HZ << 32) / (uint32_t)rate);
    t->on = rate; t->period = rate * 5; t->ramp = rate / 100;
}

void tgl_tone_render(tgl_tone *t, int16_t *pcm, int n)
{
    int i;
    if (n <= 0) return;
    if (!t->rate) { memset(pcm, 0, (size_t)n * sizeof *pcm); return; }
    for (i = 0; i < n; i++) {
        int v = 0, edge;
        if (t->pos < t->on) {
            uint32_t k = t->phase >> 24;
            int f = (int)(t->phase >> 16 & 255);
            v = t->wave[k] + (t->wave[k + 1] - t->wave[k]) * f / 256;
            edge = t->pos < t->on - t->pos ? t->pos : t->on - t->pos;
            if (edge < t->ramp) v = v * edge / t->ramp;      /* 10 ms in and out: no click */
            t->phase += t->step;
        } else t->phase = 0;
        pcm[i] = (int16_t)v;
        if (++t->pos >= t->period) t->pos = 0;
    }
}
