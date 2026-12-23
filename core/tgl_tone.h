/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The tone the caller hears while the other phone rings (European cadence: 425 Hz, 1 s on, 4 s off). Computed, no sound file.
 * Integer arithmetic after init, no allocation, no lock: fit for an audio callback. */
#ifndef TGL_TONE_H
#define TGL_TONE_H
#include <stdint.h>
typedef struct { int rate; uint32_t phase, step; int pos, on, period, ramp; int16_t wave[257]; } tgl_tone;
void tgl_tone_init(tgl_tone *t, int rate);               /* at the start of the tone; rate 8000 to 48000 */
void tgl_tone_render(tgl_tone *t, int16_t *pcm, int n);  /* n mono samples */
#endif
