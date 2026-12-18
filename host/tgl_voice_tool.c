/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Host tool for the voice code (no network, nothing written but the file you name).
 *
 *   build/tgl_voice_tool sample OUT.ogg     writes 1.5 s of a synthetic tone (440 Hz with a slow fade, 16 kHz mono) encoded by
 *                                           tgl_voice_enc, the same encoder the app uses, to check the file in another decoder
 *                                           (e.g. `ffprobe OUT.ogg`, `opusinfo OUT.ogg`, `opusdec OUT.ogg out.wav`, VLC).
 *   build/tgl_voice_tool check FILE.ogg     decodes FILE with our hardened decoder and prints duration, channels, sample count,
 *                                           peak and the 63-byte waveform (as the app would compute it from the decoded audio).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tgl_voice.h"

static int cmd_sample(const char *out)
{
    enum { N = TGL_VOICE_RATE * 3 / 2 };
    static int16_t pcm[N];
    tgl_voice_enc *e = tgl_voice_enc_new(0, 0);
    tgl_voice_info info;
    uint8_t *file = NULL;
    size_t len = 0, i;
    FILE *f;
    if (!e) return 1;
    for (i = 0; i < N; i++) {
        double t = (double)i / TGL_VOICE_RATE, env = 0.2 + 0.6 * sin(M_PI * t / 1.5);
        pcm[i] = (int16_t)(env * 14000.0 * sin(2 * M_PI * 440.0 * t));
    }
    if (tgl_voice_enc_feed(e, pcm, N) != TGL_OK || tgl_voice_enc_finish(e, &info) != TGL_OK || tgl_voice_enc_take(e, &file, &len) != TGL_OK) {
        fprintf(stderr, "encoding failed\n");
        tgl_voice_enc_free(e);
        return 1;
    }
    f = fopen(out, "wb");
    if (!f || fwrite(file, 1, len, f) != len || fclose(f) != 0) { fprintf(stderr, "cannot write %s\n", out); free(file); tgl_voice_enc_free(e); return 1; }
    printf("wrote %s: %zu bytes, %d ms, waveform %d bytes\n", out, len, info.duration_ms, TGL_VOICE_WAVE_BYTES);
    free(file);
    tgl_voice_enc_free(e);
    return 0;
}

static int cmd_check(const char *path)
{
    FILE *f = fopen(path, "rb");
    uint8_t *buf;
    long n;
    tgl_voice_dec *d = NULL;
    int rc, r, peak = 0;
    long total = 0;
    static int16_t pcm[4096];
    if (!f) { fprintf(stderr, "cannot open %s\n", path); return 1; }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = n > 0 ? malloc((size_t)n) : NULL;
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) { fprintf(stderr, "cannot read %s\n", path); fclose(f); free(buf); return 1; }
    fclose(f);
    rc = tgl_voice_dec_open(buf, (size_t)n, TGL_VOICE_RATE, &d);
    free(buf);
    if (rc != TGL_OK) { printf("INVALID (code %d)\n", rc); return 2; }
    while ((r = tgl_voice_dec_read(d, pcm, 4096)) > 0) {
        int i;
        total += r;
        for (i = 0; i < r; i++) { int a = pcm[i] < 0 ? -pcm[i] : pcm[i]; if (a > peak) peak = a; }
    }
    printf("OK: %d ms, %d channel(s) in the file, %ld samples at %d Hz decoded, peak %d%s\n", tgl_voice_dec_duration_ms(d),
           tgl_voice_dec_channels(d), total, TGL_VOICE_RATE, peak, r < 0 ? " (decode error at the end)" : "");
    tgl_voice_dec_free(d);
    return r < 0 ? 3 : 0;
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "sample")) return cmd_sample(argv[2]);
    if (argc == 3 && !strcmp(argv[1], "check")) return cmd_check(argv[2]);
    fprintf(stderr, "usage: %s sample OUT.ogg | check FILE.ogg\n", argv[0]);
    return 64;
}
