/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Host tests of tgl_voice: waveform packing, OGG/Opus round trip, seek, hostile input, limits, stereo and cross-page packets
 * built by an independent test muxer (so the demuxer is not only tested against our own muxer). Runs under ASan/UBSan. */
#include "tgl_voice.h"
#include <opus/opus.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

/* reference Ogg CRC, bit by bit: deliberately different code from the library's nibble table */
static uint32_t ref_crc(const uint8_t *p, size_t n) {
    uint32_t c = 0;
    for (size_t i = 0; i < n; i++) {
        c ^= (uint32_t)p[i] << 24;
        for (int k = 0; k < 8; k++) c = (c & 0x80000000u) ? (c << 1) ^ 0x04c11db7u : c << 1;
    }
    return c;
}
static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

/* walks the pages and recomputes every CRC; returns the number of pages, or -1 if the layout is broken */
static int fix_crcs(uint8_t *d, size_t len, int only_check) {
    size_t p = 0; int pages = 0;
    while (p + 27 <= len) {
        if (memcmp(d + p, "OggS", 4)) return -1;
        size_t nseg = d[p + 26], blen = 0;
        if (p + 27 + nseg > len) return -1;
        for (size_t i = 0; i < nseg; i++) blen += d[p + 27 + i];
        size_t tot = 27 + nseg + blen;
        if (p + tot > len) return -1;
        uint32_t old = le32(d + p + 22);
        put32(d + p + 22, 0);
        uint32_t c = ref_crc(d + p, tot);
        if (only_check) { put32(d + p + 22, old); if (c != old) return -1; } else put32(d + p + 22, c);
        p += tot; pages++;
    }
    return p == len ? pages : -1;
}

static uint32_t rng = 12345;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }

/* speech-like test signal: two tones with a slow envelope plus a little noise */
static void make_pcm(int16_t *o, size_t n, size_t start) {
    for (size_t i = 0; i < n; i++) {
        double t = (double)(start + i) / 16000.0;
        double env = 0.5 + 0.5 * sin(2 * M_PI * 1.7 * t);
        double v = env * (9000 * sin(2 * M_PI * 220 * t) + 5000 * sin(2 * M_PI * 1330 * t)) + (int)(rnd() % 400) - 200;
        o[i] = (int16_t)v;
    }
}

static uint8_t *encode(size_t samples, size_t chunk, int max_ms, tgl_voice_info *info, size_t *len) {
    tgl_voice_enc *e = tgl_voice_enc_new(max_ms, 0);
    CHECK(e != NULL);
    int16_t *buf = malloc(chunk * sizeof *buf);
    size_t done = 0;
    while (done < samples) {
        size_t n = samples - done < chunk ? samples - done : chunk;
        make_pcm(buf, n, done);
        int rc = tgl_voice_enc_feed(e, buf, n);
        CHECK(rc == TGL_OK || rc == TGL_VOICE_ERR_LIMIT);
        done += n;
    }
    free(buf);
    CHECK(tgl_voice_enc_finish(e, info) == TGL_OK);
    uint8_t *out = NULL;
    CHECK(tgl_voice_enc_take(e, &out, len) == TGL_OK);
    CHECK(tgl_voice_enc_take(e, &out, len) == TGL_VOICE_ERR_STATE);
    tgl_voice_enc_free(e);
    return out;
}

static int16_t *decode_all(const uint8_t *f, size_t len, int rate, int *frames, int *dur) {
    tgl_voice_dec *d = NULL;
    int rc = tgl_voice_dec_open(f, len, rate, &d);
    CHECK(rc == TGL_OK);
    if (rc) { *frames = -1; return NULL; }
    if (dur) *dur = tgl_voice_dec_duration_ms(d);
    size_t cap = (size_t)tgl_voice_dec_duration_ms(d) * rate / 1000 + 100000;
    int16_t *pcm = malloc(cap * sizeof *pcm);
    int total = 0, r;
    while ((r = tgl_voice_dec_read(d, pcm + total, 777)) > 0) total += r;
    CHECK(r == 0);
    *frames = total;
    tgl_voice_dec_free(d);
    return pcm;
}

static double corr(const int16_t *a, const int16_t *b, size_t n) {
    double ab = 0, aa = 0, bb = 0;
    for (size_t i = 0; i < n; i++) { ab += (double)a[i] * b[i]; aa += (double)a[i] * a[i]; bb += (double)b[i] * b[i]; }
    return ab / (sqrt(aa * bb) + 1e-9);
}

static void test_waveform(void) {
    uint8_t v[8] = {1, 2, 3, 4, 5, 6, 7, 8}, out[63];
    static const uint8_t exp8[5] = {0x41, 0x0c, 0x52, 0xcc, 0x41};     /* worked out by hand, LSB first */
    CHECK(tgl_voice_waveform_pack(v, 8, out, sizeof out) == 5);
    CHECK(memcmp(out, exp8, 5) == 0);
    uint8_t ones[100]; memset(ones, 31, sizeof ones);
    CHECK(tgl_voice_waveform_pack(ones, 100, out, sizeof out) == 63);
    int ok = 1; for (int i = 0; i < 62; i++) ok &= out[i] == 0xff;
    CHECK(ok && out[62] == 0x0f);                                     /* 500 bits: the last byte holds 4 */
    CHECK(tgl_voice_waveform_pack(ones, 100, out, 62) == TGL_ERR_ARG);
    uint8_t vals[100], back[100];
    for (int i = 0; i < 100; i++) vals[i] = (uint8_t)((i * 7 + 3) & 31);
    CHECK(tgl_voice_waveform_pack(vals, 100, out, sizeof out) == 63);
    CHECK(tgl_voice_waveform_unpack(out, 63, back, 100) == 100 && memcmp(vals, back, 100) == 0);
    CHECK(tgl_voice_waveform_unpack(out, 63, back, 10) == 10);
    CHECK(tgl_voice_waveform_unpack(out, 5, back, 100) == 8);          /* 40 bits = 8 values */
    CHECK(tgl_voice_waveform_unpack(out, 0, back, 100) == 0);
    uint8_t fit[4]; uint8_t src[8] = {1, 9, 2, 3, 4, 31, 0, 0};
    tgl_voice_waveform_fit(src, 8, fit, 4);
    CHECK(fit[0] == 9 && fit[1] == 3 && fit[2] == 31 && fit[3] == 0);
    tgl_voice_waveform_fit(src, 2, fit, 4);                            /* upsampling repeats */
    CHECK(fit[0] == 1 && fit[3] == 9);
}

static void test_roundtrip(void) {
    tgl_voice_info info; size_t len;
    size_t samples = 16000 * 5 + 123;          /* 5.007 s, not a multiple of a frame */
    uint8_t *f = encode(samples, 997, 0, &info, &len);
    CHECK(info.duration_ms == (int)(samples / 16) && info.bytes == len);
    CHECK(len > 3000 && len < 40000);
    CHECK(memcmp(f, "OggS", 4) == 0 && memcmp(f + 28, "OpusHead", 8) == 0);
    CHECK(fix_crcs(f, len, 1) >= 4);          /* every page CRC agrees with the independent bitwise implementation */
    /* last page has EOS, the second page is OpusTags, header page has BOS */
    CHECK(f[5] == 2);
    size_t p = 0, last = 0; int pages = 0;
    while (p < len) { last = p; p += 27 + f[p + 26]; for (int i = 0; i < f[last + 26]; i++) p += f[last + 27 + i]; pages++; }
    CHECK(f[last + 5] == 4);
    /* granule of the last page = pre-skip + samples*3 (trimmed) */
    int pre = f[28 + 10] | f[28 + 11] << 8;
    uint64_t g = le32(f + last + 6) | (uint64_t)le32(f + last + 10) << 32;
    CHECK(g == (uint64_t)pre + samples * 3);
    CHECK(pre > 0 && pre < 1000 && f[28 + 9] == 1 && le32(f + 28 + 12) == 16000);
    /* waveform: 100 values, loudest bar reaches the top, the envelope is not flat */
    int mx = 0, mn = 31; for (int i = 0; i < 100; i++) { if (info.wave_values[i] > mx) mx = info.wave_values[i]; if (info.wave_values[i] < mn) mn = info.wave_values[i]; }
    CHECK(mx >= 30 && mn < mx - 5);
    uint8_t un[100]; CHECK(tgl_voice_waveform_unpack(info.waveform, 63, un, 100) == 100 && !memcmp(un, info.wave_values, 100));
    /* decode at 16 kHz: exact length, signal matches the input */
    int frames = 0, dur = 0;
    int16_t *pcm = decode_all(f, len, 16000, &frames, &dur);
    CHECK(frames == (int)samples && dur == info.duration_ms);
    int16_t *ref = malloc(samples * sizeof *ref); make_pcm(ref, samples, 0);
    // skip the very first frames (codec start-up) and compare the rest
    { double cc = corr(ref + 800, pcm + 800, samples - 1600); if (cc <= 0.8) printf("corr=%f\n", cc); if (getenv("VDBG")) for (int sh = -8; sh <= 8; sh++) printf("sh %d %f\n", sh, corr(ref + 1000, pcm + 1000 + sh, 20000)); CHECK(cc > 0.8); }
    free(ref);
    /* other rates give the right number of frames */
    int f48 = 0; int16_t *p48 = decode_all(f, len, 48000, &f48, NULL);
    CHECK(f48 == (int)samples * 3); free(p48);
    int f8 = 0; int16_t *p8 = decode_all(f, len, 8000, &f8, NULL);
    CHECK(abs(f8 - (int)samples / 2) <= 1); free(p8);
    /* seek: reading from the middle equals the same stretch of the full decode (pre-roll makes it converge) */
    tgl_voice_dec *d = NULL; CHECK(tgl_voice_dec_open(f, len, 16000, &d) == TGL_OK);
    CHECK(tgl_voice_dec_seek_ms(d, 2000) == TGL_OK && tgl_voice_dec_position_ms(d) == 2000);
    int16_t *seg = malloc(16000 * sizeof *seg); int got = 0, r;
    while (got < 16000 && (r = tgl_voice_dec_read(d, seg + got, 16000 - got)) > 0) got += r;
    CHECK(got == 16000);
    CHECK(corr(seg, pcm + 32000, 16000) > 0.98);
    CHECK(tgl_voice_dec_position_ms(d) == 3000);
    CHECK(tgl_voice_dec_seek_ms(d, 0) == TGL_OK);
    got = 0; while (got < 16000 && (r = tgl_voice_dec_read(d, seg + got, 16000 - got)) > 0) got += r;
    CHECK(got == 16000 && memcmp(seg, pcm, 16000 * sizeof *seg) == 0);          /* seek(0) = a fresh decode, bit exact */
    CHECK(tgl_voice_dec_seek_ms(d, 4900) == TGL_OK);
    got = 0; while ((r = tgl_voice_dec_read(d, seg, 16000)) > 0) got += r;
    CHECK(got == (int)samples - 4900 * 16 && r == 0);
    CHECK(tgl_voice_dec_seek_ms(d, 999999) == TGL_OK && tgl_voice_dec_read(d, seg, 100) == 0);
    CHECK(tgl_voice_dec_seek_ms(d, -5) == TGL_OK && tgl_voice_dec_position_ms(d) == 0);
    CHECK(tgl_voice_dec_read(d, seg, 0) == 0);
    tgl_voice_dec_free(d); free(seg); free(pcm);

    /* the open copies the input: scribbling over it afterwards changes nothing */
    uint8_t *cp = malloc(len); memcpy(cp, f, len);
    CHECK(tgl_voice_dec_open(cp, len, 16000, &d) == TGL_OK);
    memset(cp, 0, len); free(cp);
    int16_t tmp[1000]; CHECK(tgl_voice_dec_read(d, tmp, 1000) == 1000);
    tgl_voice_dec_free(d);

    /* corruption: every truncation, and a deterministic set of bit flips (CRC catches them) */
    for (size_t n = 0; n < len; n += (n < 200 ? 1 : 7)) {
        /* a cut exactly at a page boundary is a valid stream without EOS (accepted since other encoders omit it); every other
         * cut, inside a page, must fail */
        int boundary = 0; size_t pp = 0;
        while (pp < len) { size_t t = 27 + f[pp + 26]; for (int k = 0; k < f[pp + 26]; k++) t += f[pp + 27 + k]; pp += t; if (pp == n) boundary = 1; }
        tgl_voice_dec *x = NULL; int rc = tgl_voice_dec_open(f, n, 16000, &x);
        if (boundary && rc == TGL_OK) { CHECK(x != NULL); tgl_voice_dec_free(x); }
        else CHECK(rc < 0 && x == NULL);
    }
    /* every page boundary strictly inside the file, tried exactly */
    for (size_t pp = 0, nb = 0; pp < len; nb++) {
        size_t t = 27 + f[pp + 26]; for (int k = 0; k < f[pp + 26]; k++) t += f[pp + 27 + k];
        pp += t;
        if (pp < len && nb >= 2) { tgl_voice_dec *x = NULL; CHECK(tgl_voice_dec_open(f, pp, 16000, &x) == TGL_OK); tgl_voice_dec_free(x); }
    }
    uint8_t *m = malloc(len);
    for (int i = 0; i < 400; i++) {
        memcpy(m, f, len); m[rnd() % len] ^= (uint8_t)(1u << (rnd() & 7));
        tgl_voice_dec *x = NULL; int rc = tgl_voice_dec_open(m, len, 16000, &x);
        CHECK(rc < 0 && x == NULL);
    }
    /* mutations with the CRCs fixed afterwards reach the packet parser and the codec: must not crash, may fail or succeed */
    int accepted = 0;
    for (int i = 0; i < 600; i++) {
        memcpy(m, f, len);
        int k = 1 + (int)(rnd() % 4);
        while (k--) m[rnd() % len] = (uint8_t)rnd();
        if (fix_crcs(m, len, 0) < 0) continue;       /* the mutation broke the page layout itself: already covered above */
        tgl_voice_dec *x = NULL; int rc = tgl_voice_dec_open(m, len, 16000, &x);
        if (rc == TGL_OK) {
            accepted++;
            int16_t t2[4000]; int guard = 0, rr;
            while ((rr = tgl_voice_dec_read(x, t2, 4000)) > 0 && guard++ < 100000) {}
            CHECK(rr <= 0);
            tgl_voice_dec_seek_ms(x, (int)(rnd() % 6000));
            tgl_voice_dec_read(x, t2, 4000);
        } else CHECK(x == NULL);
        tgl_voice_dec_free(x);
    }
    CHECK(accepted >= 0);
    free(m);
    /* a page with the continuation flag set where none is allowed, or a wrong sequence number */
    uint8_t *q = malloc(len); memcpy(q, f, len);
    q[5] |= 1; fix_crcs(q, len, 0);
    CHECK(tgl_voice_dec_open(q, len, 16000, &d) == TGL_VOICE_ERR_FORMAT);
    memcpy(q, f, len); size_t p2 = 27 + f[26]; for (int i = 0; i < f[26]; i++) p2 += f[27 + i];
    put32(q + p2 + 18, 7); fix_crcs(q, len, 0);
    CHECK(tgl_voice_dec_open(q, len, 16000, &d) == TGL_VOICE_ERR_FORMAT);
    free(q);
    free(f);
}

/* --- independent muxer: arbitrary packets, serial, channels, at most `maxseg` lacing values per page --- */
typedef struct { uint8_t *b; size_t n, cap; uint32_t seq; } wbuf;
static void wput(wbuf *w, const void *p, size_t n) { if (w->n + n > w->cap) { w->cap = (w->n + n) * 2; w->b = realloc(w->b, w->cap); } memcpy(w->b + w->n, p, n); w->n += n; }
static void wpage(wbuf *w, int flags, int64_t gran, uint32_t serial, const uint8_t *seg, int nseg, const uint8_t *body, size_t bl) {
    uint8_t h[27 + 255]; memcpy(h, "OggS", 4); h[4] = 0; h[5] = flags;
    put32(h + 6, (uint32_t)gran); put32(h + 10, (uint32_t)((uint64_t)gran >> 32)); put32(h + 14, serial); put32(h + 18, w->seq++); put32(h + 22, 0);
    h[26] = nseg; memcpy(h + 27, seg, nseg);
    size_t at = w->n; wput(w, h, 27 + nseg); wput(w, body, bl);
    put32(w->b + at + 22, ref_crc(w->b + at, 27 + nseg + bl));
}
/* writes one packet stream: header packets then audio packets, splitting lacing values over pages (packets cross pages) */
static void write_stream(wbuf *w, uint32_t serial, int channels, int preskip, uint8_t pk[][1500], int *pl, int np, int maxseg, int64_t final_gran) {
    uint8_t head[19] = {'O','p','u','s','H','e','a','d',1,0,0,0,0x80,0x3e,0,0,0,0,0};
    head[9] = channels; head[10] = preskip; head[11] = preskip >> 8;
    uint8_t seg1 = 19; wpage(w, 2, 0, serial, &seg1, 1, head, 19);
    uint8_t tags[16] = {'O','p','u','s','T','a','g','s',0,0,0,0,0,0,0,0};
    seg1 = 16; wpage(w, 0, 0, serial, &seg1, 1, tags, 16);
    uint8_t seg[255], body[255 * 255]; int ns = 0; size_t bl = 0; int cont = 0; int64_t gran = 0; int ended = 0;
    for (int i = 0; i < np; i++) {
        int l = pl[i], off = 0;
        for (;;) {
            int chunk = l - off >= 255 ? 255 : l - off;
            if (ns == maxseg) { wpage(w, cont ? 1 : 0, ended ? gran : -1, serial, seg, ns, body, bl); ns = 0; bl = 0; ended = 0; cont = (seg[maxseg - 1] == 255); }
            seg[ns++] = chunk; memcpy(body + bl, pk[i] + off, chunk); bl += chunk; off += chunk;
            if (chunk < 255) { gran += 960; ended = 1; break; }
        }
    }
    wpage(w, (cont ? 1 : 0) | 4, final_gran >= 0 ? final_gran : gran, serial, seg, ns, body, bl);
}

static void test_foreign_streams(void) {
    /* stereo, 48 kHz source, big packets, 2 lacing values per page: packets span pages */
    int err; OpusEncoder *oe = opus_encoder_create(48000, 2, OPUS_APPLICATION_AUDIO, &err);
    CHECK(oe && err == OPUS_OK);
    opus_encoder_ctl(oe, OPUS_SET_BITRATE(256000)); opus_encoder_ctl(oe, OPUS_SET_VBR(0));
    int pre = 312, np = 60;
    static uint8_t pk[60][1500]; int pl[60];
    int16_t pcm[960 * 2];
    for (int i = 0; i < np; i++) {
        for (int k = 0; k < 960; k++) { double t = (double)(i * 960 + k) / 48000; pcm[2*k] = 8000 * sin(2*M_PI*440*t); pcm[2*k+1] = 8000 * sin(2*M_PI*660*t); }
        pl[i] = opus_encode(oe, pcm, 960, pk[i], 1500);
        CHECK(pl[i] > 255);
    }
    opus_encoder_destroy(oe);
    wbuf w = {0};
    write_stream(&w, 0xabcdef01, 2, pre, pk, pl, np, 2, (int64_t)np * 960 - 100);
    CHECK(fix_crcs(w.b, w.n, 1) > 20);
    tgl_voice_dec *d = NULL;
    CHECK(tgl_voice_dec_open(w.b, w.n, 48000, &d) == TGL_OK);
    CHECK(tgl_voice_dec_channels(d) == 2);
    int expect = np * 960 - 100 - pre;
    CHECK(tgl_voice_dec_duration_ms(d) == expect / 48);
    static int16_t out[60 * 960 + 5000]; int got = 0, r;
    while ((r = tgl_voice_dec_read(d, out + got, 1000)) > 0) got += r;
    CHECK(got == expect);
    tgl_voice_dec_seek_ms(d, 500);
    got = 0; while ((r = tgl_voice_dec_read(d, out + got, 1000)) > 0) got += r;
    CHECK(got == expect - 500 * 48);
    double e = 0; for (int i = 5000; i < 20000; i++) e += (double)out[i] * out[i];
    CHECK(sqrt(e / 15000) > 2000);                       /* the mono downmix carries the tones */
    tgl_voice_dec_free(d);
    /* a second, unrelated logical stream interleaved before ours is skipped; a chained stream after EOS is ignored */
    wbuf w2 = {0}; uint8_t sg = 5; uint8_t junk[5] = {1,2,3,4,5};
    wpage(&w2, 2, 0, 0x1111, &sg, 1, junk, 5);                 /* foreign BOS page (seq 0 of its own stream) */
    uint32_t s0 = w2.seq; (void)s0;
    wbuf w3 = {0}; write_stream(&w3, 0x2222, 2, pre, pk, pl, 10, 255, -1);
    /* foreign page first would be a different "first page": our parser treats the first BOS as the stream, so craft the other order */
    wbuf w4 = {0}; write_stream(&w4, 0x2222, 2, pre, pk, pl, 10, 255, -1);
    wbuf w5 = {0}; w5.seq = 0; wpage(&w5, 2, 0, 0x3333, &sg, 1, junk, 5);
    /* insert foreign page between OpusTags page and the audio page of w4 */
    size_t split = 0; { size_t p = 0; for (int i = 0; i < 2; i++) { size_t t = 27 + w4.b[p + 26]; for (int k = 0; k < w4.b[p + 26]; k++) t += w4.b[p + 27 + k]; p += t; } split = p; }
    uint8_t *mix = malloc(w4.n + w5.n * 2 + w4.n);
    memcpy(mix, w4.b, split); memcpy(mix + split, w5.b, w5.n);
    memcpy(mix + split + w5.n, w4.b + split, w4.n - split);
    size_t mixn = w4.n + w5.n;
    memcpy(mix + mixn, w3.b, w3.n);                            /* chained second stream (BOS again) after EOS */
    CHECK(tgl_voice_dec_open(mix, w4.n + w5.n, 48000, &d) == TGL_OK && tgl_voice_dec_duration_ms(d) == (10 * 960 - pre) / 48);
    tgl_voice_dec_free(d);
    CHECK(tgl_voice_dec_open(mix, mixn + w3.n, 48000, &d) == TGL_OK);
    tgl_voice_dec_free(d);
    free(mix); free(w2.b); free(w3.b); free(w4.b); free(w5.b);
    /* header problems */
    wbuf w6 = {0}; write_stream(&w6, 7, 3, pre, pk, pl, 10, 255, -1);       /* 3 channels */
    CHECK(tgl_voice_dec_open(w6.b, w6.n, 48000, &d) == TGL_VOICE_ERR_UNSUPPORTED);
    w6.b[28 + 9] = 0; fix_crcs(w6.b, w6.n, 0);
    CHECK(tgl_voice_dec_open(w6.b, w6.n, 48000, &d) == TGL_VOICE_ERR_FORMAT);
    w6.b[28 + 9] = 1; w6.b[28 + 8] = 0x10; fix_crcs(w6.b, w6.n, 0);        /* version 1.x of the header is not ours */
    CHECK(tgl_voice_dec_open(w6.b, w6.n, 48000, &d) == TGL_VOICE_ERR_UNSUPPORTED);
    free(w6.b);
    /* a packet longer than 120 ms (code 3, 49 frames) and an empty packet are rejected, and a missing EOS is a truncation */
    wbuf w7 = {0}; static uint8_t bad[2][1500]; int bl[2];
    memcpy(bad[0], pk[0], pl[0]); bl[0] = pl[0];
    bad[1][0] = 0x03; bad[1][1] = 49; bl[1] = 2;      /* TOC code 3 with 49 frames */
    write_stream(&w7, 9, 2, pre, bad, bl, 2, 255, -1);
    CHECK(tgl_voice_dec_open(w7.b, w7.n, 48000, &d) == TGL_VOICE_ERR_FORMAT);
    free(w7.b);
    wbuf w8 = {0}; write_stream(&w8, 9, 2, pre, pk, pl, 10, 255, -1);
    w8.b[w8.n - 1 - 0] ^= 0;                           /* keep */
    size_t lastp = 0; { size_t p = 0; while (p < w8.n) { lastp = p; size_t t = 27 + w8.b[p + 26]; for (int k = 0; k < w8.b[lastp + 26]; k++) t += w8.b[lastp + 27 + k]; p += t; } }
    w8.b[lastp + 5] &= ~4; fix_crcs(w8.b, w8.n, 0);
    /* no EOS flag but the data ends exactly on a page boundary: accepted (other encoders, bots) */
    CHECK(tgl_voice_dec_open(w8.b, w8.n, 48000, &d) == TGL_OK && d && tgl_voice_dec_duration_ms(d) > 0);
    tgl_voice_dec_free(d); d = NULL;
    /* a page cut in the middle (header, segment table or body) is still a truncation */
    CHECK(tgl_voice_dec_open(w8.b, w8.n - 1, 48000, &d) == TGL_VOICE_ERR_TRUNCATED && d == NULL);
    CHECK(tgl_voice_dec_open(w8.b, lastp + 20, 48000, &d) == TGL_VOICE_ERR_TRUNCATED && d == NULL);
    CHECK(tgl_voice_dec_open(w8.b, lastp + 27 + w8.b[lastp + 26] - 1, 48000, &d) == TGL_VOICE_ERR_TRUNCATED && d == NULL);
    free(w8.b); free(w.b);
}

static void test_limits_and_misc(void) {
    tgl_voice_dec *d = NULL;
    CHECK(tgl_voice_dec_open(NULL, 10, 16000, &d) == TGL_ERR_ARG);
    uint8_t junk[64]; memset(junk, 'x', sizeof junk);
    CHECK(tgl_voice_dec_open(junk, sizeof junk, 16000, &d) == TGL_VOICE_ERR_FORMAT && d == NULL);
    CHECK(tgl_voice_dec_open(junk, 5, 16000, &d) == TGL_VOICE_ERR_FORMAT);
    CHECK(tgl_voice_dec_open(junk, sizeof junk, 44100, &d) == TGL_ERR_ARG);
    CHECK(tgl_voice_dec_open(junk, (size_t)TGL_VOICE_MAX_FILE + 1, 16000, &d) == TGL_VOICE_ERR_LIMIT);
    for (int i = 0; i < 300; i++) { uint8_t r[200]; for (int k = 0; k < 200; k++) r[k] = (uint8_t)rnd(); if (i & 1) memcpy(r, "OggS", 4); CHECK(tgl_voice_dec_open(r, 200, 16000, &d) < 0); }
    /* encoder limits */
    tgl_voice_info info; size_t len;
    uint8_t *f = encode(16000 * 6, 1600, 2000, &info, &len);       /* 2 s limit, 6 s fed: the rest is dropped */
    CHECK(info.duration_ms == 2000);
    int fr, du; int16_t *p = decode_all(f, len, 16000, &fr, &du); CHECK(fr == 32000 && du == 2000); free(p); free(f);
    tgl_voice_enc *e = tgl_voice_enc_new(0, 0);
    int16_t z[1600] = {0};
    CHECK(tgl_voice_enc_finish(e, &info) == TGL_VOICE_ERR_EMPTY);
    tgl_voice_enc_feed(e, z, 800);
    CHECK(tgl_voice_enc_finish(e, &info) == TGL_VOICE_ERR_EMPTY);   /* 50 ms */
    int16_t loud[1600]; for (int i = 0; i < 1600; i++) loud[i] = (i & 8) ? 20000 : -20000;
    CHECK(tgl_voice_enc_feed(e, loud, 1600) == TGL_OK && tgl_voice_enc_peak(e) == 20000 && tgl_voice_enc_peak(e) == 0);
    CHECK(tgl_voice_enc_ms(e) == 150);
    size_t gl; const uint8_t *g = tgl_voice_enc_data(e, &gl); CHECK(g && gl >= 58 && memcmp(g, "OggS", 4) == 0);
    CHECK(tgl_voice_enc_take(e, &f, &len) == TGL_VOICE_ERR_STATE);       /* not finished */
    CHECK(tgl_voice_enc_finish(e, &info) == TGL_OK && info.duration_ms == 150);
    CHECK(tgl_voice_enc_feed(e, z, 10) == TGL_VOICE_ERR_STATE && tgl_voice_enc_finish(e, &info) == TGL_VOICE_ERR_STATE);
    tgl_voice_enc_free(e);
    tgl_voice_enc_free(NULL); tgl_voice_dec_free(NULL);
    /* digital silence round trips (all waveform bars 0) and the waveform of silence does not blow noise up */
    e = tgl_voice_enc_new(0, 0); for (int i = 0; i < 10; i++) tgl_voice_enc_feed(e, z, 1600);
    CHECK(tgl_voice_enc_finish(e, &info) == TGL_OK); int allz = 1; for (int i = 0; i < 100; i++) allz &= info.wave_values[i] == 0; CHECK(allz);
    tgl_voice_enc_take(e, &f, &len); p = decode_all(f, len, 16000, &fr, &du); CHECK(fr == 16000); free(p); free(f); tgl_voice_enc_free(e);
    /* ~1 minute is quick and the file is small: 24 kbit/s */
    f = encode(16000 * 60, 3200, 0, &info, &len);
    CHECK(len < 24000 / 8 * 60 * 3 / 2 && len > 24000 / 8 * 60 / 3);
    free(f);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    test_waveform();
    test_roundtrip();
    test_foreign_streams();
    test_limits_and_misc();
    if (failures) { printf("%d failure(s)\n", failures); return 1; }
    printf("test_voice: ok\n");
    return 0;
}
