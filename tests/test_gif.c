/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Host tests of the GIF bounds and timing arithmetic (core/tgl_gif.c): the block walker on well formed and hostile files, the delay
 * rule, the downsampled size, the frame window and the automatic download limit. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tgl_common.h"
#include "tgl_gif.h"

static int failures;

#define CHECK(x) do { if (!(x)) { failures++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)

typedef struct { uint8_t b[30000]; size_t n; } buf;

static void put(buf *g, unsigned v) { if (g->n < sizeof g->b) g->b[g->n++] = (uint8_t)v; }
static void put16(buf *g, unsigned v) { put(g, v & 255); put(g, v >> 8); }

static void header(buf *g, int w, int h, int gct)
{
    int i;
    g->n = 0;
    for (i = 0; i < 6; i++) put(g, (unsigned char)"GIF89a"[i]);
    put16(g, (unsigned)w); put16(g, (unsigned)h);
    put(g, gct ? 0x80 : 0); put(g, 0); put(g, 0);
    if (gct) for (i = 0; i < 6; i++) put(g, i);
}

static void frame(buf *g, int left, int top, int w, int h, int local)
{
    int i;
    put(g, 0x21); put(g, 0xF9); put(g, 4); put(g, 0); put16(g, 5); put(g, 0); put(g, 0);      /* graphic control */
    put(g, 0x2C); put16(g, (unsigned)left); put16(g, (unsigned)top); put16(g, (unsigned)w); put16(g, (unsigned)h);
    put(g, local ? 0x81 : 0);
    if (local) for (i = 0; i < 12; i++) put(g, i);
    put(g, 2); put(g, 2); put(g, 0x44); put(g, 0x01); put(g, 0);
}

/* The file in a buffer of exactly its size, so that the sanitizer sees any read past it. */
static int scan(const uint8_t *p, size_t n, tgl_gif_info *out)
{
    uint8_t *copy = malloc(n ? n : 1);
    int rc;
    if (n) memcpy(copy, p, n);
    rc = tgl_gif_scan(copy, n, out);
    free(copy);
    return rc;
}

static void walker(void)
{
    static buf g;
    tgl_gif_info info;
    size_t cut, whole;
    int i;
    header(&g, 320, 240, 1);
    frame(&g, 0, 0, 320, 240, 0);
    frame(&g, 10, 10, 16, 16, 1);
    put(&g, 0x3B);
    CHECK(scan(g.b, g.n, &info) == TGL_OK && info.width == 320 && info.height == 240 && info.frames == 2);
    CHECK(scan(g.b, g.n - 1, &info) == TGL_OK);                       /* no trailer */
    whole = g.n;
    for (cut = 0; cut < whole - 1; cut++) {                             /* every truncation is refused or is a whole frame */
        int rc = scan(g.b, cut, &info);
        CHECK(rc == TGL_ERR_PROTO || info.frames == 1);
    }
    header(&g, 320, 240, 0);
    put(&g, 0x3B);
    CHECK(scan(g.b, g.n, &info) == TGL_ERR_PROTO && info.frames == 0);   /* no picture */
    header(&g, 0, 240, 0); frame(&g, 0, 0, 1, 1, 0);
    CHECK(scan(g.b, g.n, &info) == TGL_ERR_PROTO);
    header(&g, 65535, 65535, 0); frame(&g, 0, 0, 1, 1, 0);
    CHECK(scan(g.b, g.n, &info) == TGL_ERR_PROTO);
    header(&g, 2048, 2048, 0); frame(&g, 0, 0, 1, 1, 0);              /* sides fine, area not */
    CHECK(scan(g.b, g.n, &info) == TGL_ERR_PROTO);
    header(&g, 10, 10, 0); frame(&g, 0, 0, 60000, 60000, 0);          /* a small canvas hiding a huge frame */
    CHECK(scan(g.b, g.n, &info) == TGL_ERR_PROTO);
    header(&g, 10, 10, 0); frame(&g, 65000, 0, 5, 5, 0);
    CHECK(scan(g.b, g.n, &info) == TGL_ERR_PROTO);
    header(&g, 10, 10, 0); frame(&g, 8, 8, 5, 5, 0);                  /* sticking out a little is common */
    CHECK(scan(g.b, g.n, &info) == TGL_OK);
    header(&g, 4, 4, 0);
    for (i = 0; i < TGL_GIF_MAX_FRAMES; i++) frame(&g, 0, 0, 4, 4, 0);
    CHECK(g.n < sizeof g.b);
    CHECK(scan(g.b, g.n, &info) == TGL_OK && info.frames == TGL_GIF_MAX_FRAMES);
    frame(&g, 0, 0, 4, 4, 0);
    CHECK(scan(g.b, g.n, &info) == TGL_ERR_PROTO);
    CHECK(tgl_gif_scan(g.b, (size_t)TGL_GIF_MAX_BYTES + 1, &info) == TGL_ERR_PROTO);    /* refused before any read */
    CHECK(scan((const uint8_t *)"not a gif at all", 16, &info) == TGL_ERR_PROTO);
    CHECK(tgl_gif_scan(NULL, 100, &info) == TGL_ERR_PROTO);
    header(&g, 4, 4, 0); put(&g, 0x55);
    CHECK(scan(g.b, g.n, &info) == TGL_ERR_PROTO);
}

static void fuzz(void)
{
    static buf g;
    static uint8_t m[30000];
    tgl_gif_info info;
    unsigned seed = 12345;
    long it, ok = 0;
    header(&g, 64, 64, 1);
    frame(&g, 0, 0, 64, 64, 1);
    frame(&g, 1, 1, 8, 8, 0);
    put(&g, 0x3B);
    for (it = 0; it < 100000; it++) {
        size_t n;
        int k, changes = 1 + (int)(it % 4);
        memcpy(m, g.b, g.n);
        for (k = 0; k < changes; k++) {
            seed = seed * 1103515245u + 12345u;
            m[(seed >> 8) % g.n] = (uint8_t)(seed >> 16);
        }
        seed = seed * 1103515245u + 12345u;
        n = it % 3 ? g.n : (seed >> 8) % (g.n + 1);
        if (scan(m, n, &info) == TGL_OK) {
            ok++;
            CHECK(info.width > 0 && (long)info.width * info.height <= TGL_GIF_MAX_PIXELS && info.frames > 0);
        }
    }
    printf("gif fuzz: %ld mutations, %ld accepted\n", it, ok);
}

static void arithmetic(void)
{
    int w, h;
    CHECK(tgl_gif_delay_ms(0) == 100);
    CHECK(tgl_gif_delay_ms(0.01) == 100);
    CHECK(tgl_gif_delay_ms(-1) == 100);
    CHECK(tgl_gif_delay_ms(0.0 / 0.0) == 100);
    CHECK(tgl_gif_delay_ms(0.02) == 20);
    CHECK(tgl_gif_delay_ms((double)0.02f) == 20);
    CHECK(tgl_gif_delay_ms(0.1) == 100);
    CHECK(tgl_gif_delay_ms(1.5) == 1500);
    CHECK(tgl_gif_delay_ms(655.35) == 10000);
    tgl_gif_fit(640, 320, 256, &w, &h);
    CHECK(w == 256 && h == 128);
    tgl_gif_fit(100, 50, 256, &w, &h);
    CHECK(w == 100 && h == 50);
    tgl_gif_fit(2048, 1, 256, &w, &h);
    CHECK(w == 256 && h == 1);
    tgl_gif_fit(0, -5, 0, &w, &h);
    CHECK(w == 1 && h == 1);
    CHECK(tgl_gif_window(256, 256, 2 << 20) == 8);
    CHECK(tgl_gif_window(480, 480, 6 << 20) == 6);
    CHECK(tgl_gif_window(1024, 1024, 2 << 20) == 1);
    CHECK(tgl_gif_window(0, 10, 2 << 20) == 1);
    CHECK(tgl_gif_window(100000, 100000, 2 << 20) == 1);
    CHECK(tgl_gif_auto_download(1) && tgl_gif_auto_download(2 << 20));
    CHECK(!tgl_gif_auto_download(0) && !tgl_gif_auto_download(-1) && !tgl_gif_auto_download((2 << 20) + 1));
}

int main(void)
{
    walker();
    fuzz();
    arithmetic();
    if (failures) { printf("test_gif: %d failures\n", failures); return 1; }
    printf("test_gif: ok\n");
    return 0;
}
