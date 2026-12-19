/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Streaming sample-rate converter for mono int16: a polyphase windowed-sinc FIR (Blackman window, 256 phases, Q14 coefficients,
 * cut-off at 0.94 of the lower Nyquist). Used by the audio layer when the hardware refuses the rate the call engine works at
 * (16 kHz): 44.1 / 48 / 8 kHz to and from it. Any rate pair between 4 kHz and 96 kHz. Cost: about taps multiply-adds per output
 * sample (16 to 40 here), so a few million per second on the audio thread. No allocation after _new, no clock, no logging; one
 * converter belongs to one thread. */
#ifndef TGL_RESAMPLE_H
#define TGL_RESAMPLE_H
#include <stdint.h>

#define TGL_RESAMPLE_MAX_IN 4096          /* most input samples per tgl_resampler_process call */

typedef struct tgl_resampler tgl_resampler;
tgl_resampler *tgl_resampler_new(int in_rate, int out_rate);          /* NULL on bad rates or memory */
void tgl_resampler_free(tgl_resampler *r);
void tgl_resampler_reset(tgl_resampler *r);                            /* forgets the history */
/* Converts n input samples (n <= TGL_RESAMPLE_MAX_IN) and writes up to max_out samples; returns how many were produced (-1 on bad
 * arguments). Pass max_out >= n * out_rate / in_rate + 4 so that nothing stays queued. */
int tgl_resampler_process(tgl_resampler *r, const int16_t *in, int n, int16_t *out, int max_out);
/* Output samples a call with n inputs produces at most (for sizing buffers). */
int tgl_resampler_max_out(const tgl_resampler *r, int n);
#endif
