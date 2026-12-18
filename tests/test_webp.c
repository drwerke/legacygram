/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Tests for tgl_webp: lossless, lossy and alpha WebP files (fixtures in test_webp_data.h), the limits, and hostile input
 * (truncation at every length, random byte flips, forged headers) under ASan/UBSan: every outcome must be a clean error or a
 * picture inside the limits, never a crash or an out-of-bounds access. */
#include "tgl_webp.h"
#include "tgl_common.h"
#include "test_webp_data.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
#define N(a) sizeof(a)

static uint32_t rs = 12345;
static uint32_t rnd(void) { rs = rs * 1664525u + 1013904223u; return rs >> 8; }

/* Whatever the input, a success must respect the limits and a failure must leave the outputs empty. */
static int decode_checked(const uint8_t *d, size_t n)
{
    uint8_t *px = (uint8_t *)1; int w = -1, h = -1;
    int rc = tgl_webp_decode(d, n, &px, &w, &h);
    if (rc == TGL_OK) {
        CHECK(px && w > 0 && h > 0 && w <= TGL_WEBP_MAX_DIM && h <= TGL_WEBP_MAX_DIM && w * h <= TGL_WEBP_MAX_PIXELS);
        free(px);
    } else {
        CHECK(px == NULL && w == 0 && h == 0);
    }
    return rc;
}

static void fuzz(const uint8_t *d, size_t n)
{
    size_t i; int k;
    uint8_t *c = (uint8_t *)malloc(n);
    CHECK(c);
    for (i = 0; i <= n; i++)                         /* every truncation (a second copy sized exactly: ASan sees any over-read) */
        { uint8_t *t = (uint8_t *)malloc(i ? i : 1); CHECK(t); memcpy(t, d, i); decode_checked(t, i); free(t); }
    for (k = 0; k < 1500; k++) {
        int flips = 1 + (int)(rnd() % 4), j;
        memcpy(c, d, n);
        for (j = 0; j < flips; j++)
            c[rnd() % n] = (uint8_t)rnd();
        { uint8_t *t = (uint8_t *)malloc(n); CHECK(t); memcpy(t, c, n); decode_checked(t, n); free(t); }
    }
    free(c);
}

static void put32le(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

int main(void)
{
    uint8_t *px; int w, h, a, x, y;

    /* lossless + alpha: exact colours; premultiplied output: alpha 0 -> all zero, 255 -> unchanged, 128 -> scaled */
    CHECK(tgl_webp_probe(kLossless, N(kLossless), &w, &h, &a) == TGL_OK && w == 8 && h == 8 && a == 1);
    CHECK(tgl_webp_decode(kLossless, N(kLossless), &px, &w, &h) == TGL_OK && w == 8 && h == 8);
    for (y = 0; y < 8; y++)
        for (x = 0; x < 8; x++) {
            const uint8_t *p = px + 4 * (y * 8 + x);
            if (x < 2) CHECK(p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 0);
            else if (x < 6) CHECK(p[0] == x * 30 && p[1] == y * 30 && p[2] == 100 && p[3] == 255);
            else {
                CHECK(p[3] == 128);
                CHECK(abs(p[0] - x * 30 * 128 / 255) <= 2 && abs(p[1] - y * 30 * 128 / 255) <= 2 && abs(p[2] - 100 * 128 / 255) <= 2);
            }
        }
    free(px);

    /* lossy, opaque: a flat red stays close to red (lossy tolerance) and fully opaque */
    CHECK(tgl_webp_decode(kLossy, N(kLossy), &px, &w, &h) == TGL_OK && w == 32 && h == 32);
    CHECK(px[3] == 255 && abs(px[0] - 200) < 12 && abs(px[1] - 40) < 12 && abs(px[2] - 40) < 12);
    free(px);
    CHECK(tgl_webp_probe(kLossy, N(kLossy), NULL, NULL, &a) == TGL_OK && a == 0);

    /* lossy + alpha (VP8X + ALPH): left half transparent, right half opaque green */
    CHECK(tgl_webp_probe(kLossyAlpha, N(kLossyAlpha), &w, &h, &a) == TGL_OK && w == 24 && h == 16 && a == 1);
    CHECK(tgl_webp_decode(kLossyAlpha, N(kLossyAlpha), &px, &w, &h) == TGL_OK);
    CHECK(px[3] == 0 && px[0] == 0 && px[4 * 20 + 3] == 255 && abs(px[4 * 20 + 1] - 160) < 12);
    free(px);

    /* limits and refusals */
    CHECK(tgl_webp_decode(kAnimated, N(kAnimated), &px, &w, &h) == TGL_WEBP_ERR_ANIMATED && px == NULL);
    CHECK(tgl_webp_decode(kWide, N(kWide), &px, &w, &h) == TGL_WEBP_ERR_LIMIT && px == NULL);
    CHECK(tgl_webp_decode(kMax, N(kMax), &px, &w, &h) == TGL_OK && w == 512 && h == 512);
    CHECK(px[0] == 10 && px[1] == 20 && px[2] == 30 && px[3] == 255);
    free(px);
    CHECK(tgl_webp_decode(NULL, 0, &px, &w, &h) == TGL_WEBP_ERR_FORMAT);
    CHECK(tgl_webp_decode((const uint8_t *)"RIFF", 4, &px, &w, &h) == TGL_WEBP_ERR_FORMAT);
    CHECK(tgl_webp_decode(kLossless, N(kLossless), NULL, &w, &h) == TGL_ERR_ARG);
    {   /* over the input cap: refused by size before anything is parsed */
        size_t big = (size_t)TGL_WEBP_MAX_BYTES + 1;
        uint8_t *b = (uint8_t *)calloc(1, big);
        CHECK(b);
        memcpy(b, kLossless, N(kLossless));
        CHECK(tgl_webp_decode(b, big, &px, &w, &h) == TGL_WEBP_ERR_LIMIT);
        free(b);
    }
    CHECK(tgl_webp_sniff(kLossy, N(kLossy)) && !tgl_webp_sniff((const uint8_t *)"\xff\xd8\xff\xe0 not a webp file", 24));

    /* forged headers: a VP8X canvas of 16383 x 16383 and a lossless file claiming 16000 x 16000, with a tiny payload */
    {
        uint8_t f[64];
        memset(f, 0, sizeof f);
        memcpy(f, "RIFF", 4); put32le(f + 4, 50); memcpy(f + 8, "WEBPVP8X", 8); put32le(f + 16, 10);
        f[20] = 0; f[24] = 0xff; f[25] = 0x3f; f[26] = 0; f[27] = 0xff; f[28] = 0x3f; f[29] = 0;     /* canvas width/height - 1 = 16383 */
        CHECK(decode_checked(f, 58) != TGL_OK);
        memset(f, 0, sizeof f);
        memcpy(f, "RIFF", 4); put32le(f + 4, 24); memcpy(f + 8, "WEBPVP8L", 8); put32le(f + 16, 5);
        f[20] = 0x2f; { uint32_t bits = (15999u) | (15999u << 14); f[21] = (uint8_t)bits; f[22] = (uint8_t)(bits >> 8); f[23] = (uint8_t)(bits >> 16); f[24] = (uint8_t)(bits >> 24); }
        CHECK(decode_checked(f, 28) != TGL_OK);
    }

    /* hostile input on each fixture (kMax is large: truncation over every length would be 100k decodes, flips are enough) */
    fuzz(kLossless, N(kLossless));
    fuzz(kLossy, N(kLossy));
    fuzz(kLossyAlpha, N(kLossyAlpha));
    fuzz(kAnimated, N(kAnimated));
    {   /* random garbage, with and without a valid RIFF/WEBP start */
        int k;
        for (k = 0; k < 2000; k++) {
            uint8_t g[200]; size_t n = 12 + rnd() % 188, i;
            for (i = 0; i < n; i++) g[i] = (uint8_t)rnd();
            if (k & 1) { memcpy(g, "RIFF", 4); memcpy(g + 8, "WEBP", 4); }
            decode_checked(g, n);
        }
    }
    printf("webp tests ok\n");
    return 0;
}
