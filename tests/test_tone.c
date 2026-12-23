/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The ringing tone: frequency, cadence, level, no clicks, the same whatever the size of the pieces. */
#include "tgl_tone.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); return 1; } } while (0)

int main(void)
{
    static const int rates[] = { 8000, 16000, 44100, 48000 };
    static int16_t a[48000 * 6], b[48000 * 6];
    size_t r;
    for (r = 0; r < 4; r++) {
        int rate = rates[r], n = rate * 6, i, up = 0, peak = 0, jump = 0, at;
        tgl_tone t;
        tgl_tone_init(&t, rate);
        tgl_tone_render(&t, a, n);
        tgl_tone_init(&t, rate);
        for (at = 0, i = 1; at < n; at += i, i = i % 700 + 37) tgl_tone_render(&t, b + at, i < n - at ? i : n - at);
        CHECK(memcmp(a, b, (size_t)n * 2) == 0);
        for (i = 1; i < rate; i++) {
            if (a[i - 1] < 0 && a[i] >= 0) up++;
            if (abs(a[i]) > peak) peak = abs(a[i]);
            if (abs(a[i] - a[i - 1]) > jump) jump = abs(a[i] - a[i - 1]);
        }
        CHECK(up >= 422 && up <= 427);
        CHECK(peak > 4800 && peak <= 5000);
        CHECK(jump <= 5000 * 2 * 3.1416 * 425 / rate + 40);
        for (i = rate; i < rate * 5; i++) CHECK(a[i] == 0);
        for (peak = 0, i = rate * 5; i < n; i++) if (abs(a[i]) > peak) peak = abs(a[i]);
        CHECK(peak > 4800);                                  /* and again after 5 s */
    }
    { tgl_tone t; tgl_tone_init(&t, 0); a[0] = 7; tgl_tone_render(&t, a, 1); CHECK(a[0] == 0); }
    printf("test_tone: all passed\n");
    return 0;
}
