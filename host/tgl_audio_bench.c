/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* CPU cost of the voice path of a call on the host: microseconds per 20 ms frame to encode (complexity 0, 1, 2 at 16 kHz wideband and
 * 8 kHz narrowband) and to decode (16 kHz and 48 kHz output, a 16 kHz wideband packet and a 48 kHz fullband one, plain and with PLC / FEC),
 * the resampler, and the whole send + receive pipeline of two call stacks. Build with `make bench` (optimised, NO sanitizer: a sanitizer
 * build says nothing about speed). The numbers are for the host; docs/CALLS.md explains how they are scaled to a 600 MHz Cortex-A8
 * (the fixed-point libopus of ios/tools/build_opus.sh is the same C code, without assembly or NEON, on both). */
#include "tgl_resample.h"
#include <math.h>
#include <opus/opus.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e6 + t.tv_nsec / 1e3; }

static void voice(int16_t *o, int n, int rate, int start)
{
    int i;
    for (i = 0; i < n; i++) {
        double t = (double)(start + i) / rate, env = 0.55 + 0.45 * sin(2 * M_PI * 3.1 * t), f0 = 120 + 25 * sin(2 * M_PI * 0.7 * t), s = 0;
        int h;
        for (h = 1; h <= 30 && f0 * h < rate / 2 - 500; h++) s += sin(2 * M_PI * f0 * h * t) / (1 + 0.15 * h * h / 6.0) * (1.0 + 0.5 * sin(2 * M_PI * h * 0.13));
        o[i] = (int16_t)(env * 4500 * s + 60 * ((rand() & 255) - 128) / 128.0);
    }
}

static void bench_enc(int rate, int cplx, int bw, int bitrate)
{
    int err, frame = rate / 50, f, n = 1500;
    OpusEncoder *e = opus_encoder_create(rate, 1, OPUS_APPLICATION_VOIP, &err);
    int16_t *pcm = (int16_t *)malloc((size_t)(n + 1) * frame * 2);
    unsigned char pkt[1275];
    double t0, t1, bytes = 0;
    opus_encoder_ctl(e, OPUS_SET_BITRATE(bitrate)); opus_encoder_ctl(e, OPUS_SET_VBR(1)); opus_encoder_ctl(e, OPUS_SET_COMPLEXITY(cplx));
    opus_encoder_ctl(e, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE)); opus_encoder_ctl(e, OPUS_SET_INBAND_FEC(1)); opus_encoder_ctl(e, OPUS_SET_PACKET_LOSS_PERC(5));
    opus_encoder_ctl(e, OPUS_SET_MAX_BANDWIDTH(bw));
    voice(pcm, (n + 1) * frame, rate, 0);
    for (f = 0; f < 50; f++) (void)!opus_encode(e, pcm + f * frame, frame, pkt, sizeof pkt);
    t0 = now_us();
    for (f = 50; f < n; f++) { int k = opus_encode(e, pcm + f * frame, frame, pkt, sizeof pkt); bytes += k; }
    t1 = now_us();
    printf("encode %5d Hz  complexity %d  %s  %5d bit/s target: %7.1f us / frame (%5.2f %% of 20 ms), real %5.1f kbit/s\n", rate, cplx,
           bw == OPUS_BANDWIDTH_NARROWBAND ? "NB" : bw == OPUS_BANDWIDTH_WIDEBAND ? "WB" : "FB", bitrate, (t1 - t0) / (n - 50), (t1 - t0) / (n - 50) / 200.0, bytes * 8 / ((n - 50) * 0.02) / 1000);
    free(pcm); opus_encoder_destroy(e);
}

static void bench_dec(int enc_rate, int bitrate, int bw, int dec_rate, int mode)   /* mode 0 normal, 1 PLC, 2 FEC */
{
    int err, ef = enc_rate / 50, df = dec_rate / 50, f, n = 1500;
    OpusEncoder *e = opus_encoder_create(enc_rate, 1, OPUS_APPLICATION_VOIP, &err);
    OpusDecoder *d = opus_decoder_create(dec_rate, 1, &err);
    int16_t *pcm = (int16_t *)malloc((size_t)(n + 1) * ef * 2), *out = (int16_t *)malloc((size_t)df * 2);
    unsigned char (*pk)[400] = (unsigned char (*)[400])malloc((size_t)n * 400);
    int *len = (int *)malloc((size_t)n * sizeof(int));
    double t0, t1;
    opus_encoder_ctl(e, OPUS_SET_BITRATE(bitrate)); opus_encoder_ctl(e, OPUS_SET_COMPLEXITY(5)); opus_encoder_ctl(e, OPUS_SET_INBAND_FEC(1));
    opus_encoder_ctl(e, OPUS_SET_PACKET_LOSS_PERC(10)); opus_encoder_ctl(e, OPUS_SET_MAX_BANDWIDTH(bw)); opus_encoder_ctl(e, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
    voice(pcm, (n + 1) * ef, enc_rate, 0);
    for (f = 0; f < n; f++) len[f] = opus_encode(e, pcm + f * ef, ef, pk[f], 400);
    for (f = 0; f < 50; f++) (void)!opus_decode(d, pk[f], len[f], out, df, 0);
    t0 = now_us();
    for (f = 50; f < n; f++) {
        if (mode == 1) (void)!opus_decode(d, NULL, 0, out, df, 0);
        else if (mode == 2) (void)!opus_decode(d, pk[f], len[f], out, df, 1);
        else (void)!opus_decode(d, pk[f], len[f], out, df, 0);
    }
    t1 = now_us();
    printf("decode %5d Hz out  from %2d kHz %d bit/s  %-6s: %7.1f us / frame (%5.2f %% of 20 ms)\n", dec_rate, enc_rate / 1000, bitrate, mode == 0 ? "normal" : mode == 1 ? "PLC" : "FEC", (t1 - t0) / (n - 50), (t1 - t0) / (n - 50) / 200.0);
    free(pcm); free(out); free(pk); free(len); opus_encoder_destroy(e); opus_decoder_destroy(d);
}

static void bench_resample(int in, int out)
{
    tgl_resampler *r = tgl_resampler_new(in, out);
    int16_t *a = (int16_t *)malloc((size_t)in * 2), *b = (int16_t *)malloc((size_t)(out + 64) * 2);
    double t0, t1;
    int i;
    voice(a, in, in, 0);
    t0 = now_us();
    for (i = 0; i < 20; i++) { int off; for (off = 0; off + in / 50 <= in; off += in / 50) tgl_resampler_process(r, a + off, in / 50, b, out / 50 + 8); }
    t1 = now_us();
    printf("resample %5d -> %5d Hz: %7.1f us per second of audio (%5.2f %% of real time)\n", in, out, (t1 - t0) / 20, (t1 - t0) / 20 / 10000.0);
    free(a); free(b); tgl_resampler_free(r);
}

int main(void)
{
    int c;
    for (c = 0; c <= 2; c++) bench_enc(16000, c, OPUS_BANDWIDTH_WIDEBAND, 20000);
    bench_enc(16000, 0, OPUS_BANDWIDTH_WIDEBAND, 16000);
    bench_enc(8000, 0, OPUS_BANDWIDTH_NARROWBAND, 12000);
    bench_enc(48000, 2, OPUS_BANDWIDTH_WIDEBAND, 20000);
    bench_dec(16000, 20000, OPUS_BANDWIDTH_WIDEBAND, 16000, 0);
    bench_dec(16000, 20000, OPUS_BANDWIDTH_WIDEBAND, 16000, 1);
    bench_dec(16000, 20000, OPUS_BANDWIDTH_WIDEBAND, 16000, 2);
    bench_dec(48000, 32000, OPUS_BANDWIDTH_FULLBAND, 16000, 0);                      /* what a libwebrtc peer typically sends: fullband, about 32 kbit/s */
    bench_dec(48000, 32000, OPUS_BANDWIDTH_FULLBAND, 48000, 0);
    bench_dec(48000, 32000, OPUS_BANDWIDTH_SUPERWIDEBAND, 16000, 0);
    bench_resample(16000, 48000); bench_resample(48000, 16000); bench_resample(44100, 16000); bench_resample(16000, 44100);
    return 0;
}
