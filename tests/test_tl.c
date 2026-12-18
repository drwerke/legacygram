/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Test di tgl_tl: scrittura/lettura TL, padding, troncamento, fuzz, gunzip. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
#include "tgl_tl.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static uint64_t rng_s = 0x9e3779b97f4a7c15ull;
static uint32_t rnd(void)
{
    rng_s ^= rng_s << 13; rng_s ^= rng_s >> 7; rng_s ^= rng_s << 17;
    return (uint32_t)(rng_s >> 16);
}

/* exact heap copy: ASan catches every read past n */
static uint8_t *exact(const void *p, size_t n)
{
    uint8_t *q = (uint8_t *)malloc(n ? n : 1);
    CHECK(q);
    if (n) memcpy(q, p, n);
    return q;
}

static void test_writer_expected(void)
{
    tgl_wbuf w;
    static const uint8_t e1[] = {0x03, 'a', 'b', 'c'};
    static const uint8_t e0[] = {0x00, 0, 0, 0};
    static const uint8_t e4[] = {0x04, 1, 2, 3, 4, 0, 0, 0};
    uint8_t d[300], *p;
    size_t i;
    tgl_w_init(&w);
    tgl_w_u32(&w, 0x01020304u);
    tgl_w_u64(&w, 0x1122334455667788ull);
    {
        static const uint8_t e[] = {4, 3, 2, 1, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11};
        CHECK(w.len == sizeof e && memcmp(w.data, e, sizeof e) == 0);
    }
    tgl_w_free(&w);
    tgl_w_init(&w);
    tgl_w_bytes(&w, "abc", 3);
    CHECK(w.len == 4 && memcmp(w.data, e1, 4) == 0);
    tgl_w_bytes(&w, "", 0);
    CHECK(w.len == 8 && memcmp(w.data + 4, e0, 4) == 0);
    tgl_w_bytes(&w, "\1\2\3\4", 4);
    CHECK(w.len == 16 && memcmp(w.data + 8, e4, 8) == 0);
    tgl_w_str(&w, "hi");
    CHECK(w.len == 20 && w.data[16] == 2 && w.data[17] == 'h' && w.data[18] == 'i' && w.data[19] == 0);
    CHECK(w.err == 0);
    tgl_w_free(&w);
    /* 253 -> 1 length byte, total 254+pad = 256; 254 -> 0xfe + 3 bytes */
    for (i = 0; i < sizeof d; i++) d[i] = (uint8_t)(i + 1);
    tgl_w_init(&w);
    tgl_w_bytes(&w, d, 253);
    CHECK(w.len == 256 && w.data[0] == 253 && w.data[254] == 0 && w.data[255] == 0);
    tgl_w_free(&w);
    tgl_w_init(&w);
    tgl_w_bytes(&w, d, 254);
    CHECK(w.len == 260 && w.data[0] == 0xfe && w.data[1] == 254 && w.data[2] == 0 && w.data[3] == 0);
    CHECK(w.data[4] == 1 && w.data[257] == 254 && w.data[258] == 0 && w.data[259] == 0);
    tgl_w_free(&w);
    tgl_w_init(&w);
    tgl_w_bytes(&w, d, 255);
    CHECK(w.len == 260 && w.data[1] == 255 && w.data[259] == 0);
    tgl_w_free(&w);
    tgl_w_init(&w);
    tgl_w_bytes(&w, d, 256);
    CHECK(w.len == 260 && w.data[1] == 0 && w.data[2] == 1);   /* 256 = 0x000100 LE */
    tgl_w_free(&w);
    /* limit 0xffffff: accepted; 0x1000000 refused, nothing written */
    p = (uint8_t *)calloc(0x1000000u, 1);
    CHECK(p);
    tgl_w_init(&w);
    tgl_w_bytes(&w, p, 0xffffff);
    CHECK(w.err == 0 && w.len == 0x1000004u);
    CHECK(w.data[0] == 0xfe && w.data[1] == 0xff && w.data[2] == 0xff && w.data[3] == 0xff);
    tgl_w_free(&w);
    tgl_w_init(&w);
    tgl_w_u32(&w, 7);
    tgl_w_bytes(&w, p, 0x1000000u);
    CHECK(w.err == TGL_ERR_ARG && w.len == 4);
    tgl_w_u32(&w, 8);               /* sticky error: no writes */
    CHECK(w.len == 4);
    tgl_w_free(&w);
    CHECK(w.data == NULL && w.err == 0);
    free(p);
    /* argomenti nulli */
    tgl_w_init(&w);
    tgl_w_bytes(&w, NULL, 3);
    CHECK(w.err != 0);
    tgl_w_free(&w);
    tgl_w_init(&w);
    tgl_w_raw(&w, NULL, 0);
    CHECK(w.err == 0 && w.len == 0);
    tgl_w_str(&w, NULL);
    CHECK(w.err != 0);
    tgl_w_free(&w);
}

static void test_roundtrip_all_lengths(void)
{
    size_t n, i;
    uint8_t *src = (uint8_t *)malloc(70000);
    CHECK(src);
    for (i = 0; i < 70000; i++) src[i] = (uint8_t)rnd();
    for (n = 0; n < 700; n++) {
        tgl_wbuf w;
        tgl_rbuf r;
        size_t got = 99, cut;
        const uint8_t *q;
        uint8_t *ex;
        tgl_w_init(&w);
        tgl_w_bytes(&w, src, n);
        tgl_w_u32(&w, 0xdeadbeefu);
        CHECK(!w.err && (w.len & 3) == 0);
        for (i = 0; i < w.len - 4; i++) if (i >= (n < 254 ? 1 : 4) + n) CHECK(w.data[i] == 0);
        ex = exact(w.data, w.len);
        tgl_r_init(&r, ex, w.len);
        q = tgl_r_bytes(&r, &got);
        CHECK(q && got == n && memcmp(q, src, n) == 0 && !r.err);
        CHECK(tgl_r_u32(&r) == 0xdeadbeefu && tgl_r_left(&r) == 0 && !r.err);
        /* every truncation fails (also the one in the padding) */
        for (cut = 0; cut < w.len - 4; cut++) {
            uint8_t *t = exact(w.data, cut);
            tgl_r_init(&r, t, cut);
            got = 5;
            q = tgl_r_bytes(&r, &got);
            CHECK(q == NULL && r.err != 0 && got == 0);
            CHECK(tgl_r_u32(&r) == 0 && tgl_r_u64(&r) == 0 && tgl_r_raw(&r, 1) == NULL);  /* appiccicoso */
            free(t);
        }
        free(ex);
        tgl_w_free(&w);
    }
    /* lunghezze grandi */
    {
        static const size_t big[] = {65535, 65536, 65537, 69999};
        for (i = 0; i < sizeof big / sizeof big[0]; i++) {
            tgl_wbuf w;
            tgl_rbuf r;
            size_t got;
            tgl_w_init(&w);
            tgl_w_bytes(&w, src, big[i]);
            tgl_r_init(&r, w.data, w.len);
            CHECK(tgl_r_bytes(&r, &got) && got == big[i] && tgl_r_left(&r) == 0);
            tgl_w_free(&w);
        }
    }
    free(src);
}

static void test_reader_edges(void)
{
    tgl_rbuf r;
    uint8_t b[8];
    size_t n = 1;
    static const uint8_t u[] = {0xff, 0xff, 0xff, 0xff, 0xfe, 0xff, 0xff, 0xff};
    tgl_r_init(&r, u, 8);
    CHECK(tgl_r_u32(&r) == 0xffffffffu);
    CHECK(tgl_r_u32(&r) == 0xfffffffeu);
    CHECK(!r.err && tgl_r_left(&r) == 0);
    CHECK(tgl_r_u32(&r) == 0 && r.err);
    /* 0xff as first byte is reserved */
    b[0] = 255; b[1] = b[2] = b[3] = 0;
    tgl_r_init(&r, b, 4);
    CHECK(tgl_r_bytes(&r, &n) == NULL && r.err && n == 0);
    /* 0xfe with a huge length on a short buffer: no overflow */
    b[0] = 0xfe; b[1] = b[2] = b[3] = 0xff;
    tgl_r_init(&r, b, 4);
    CHECK(tgl_r_bytes(&r, &n) == NULL && r.err);
    /* 0xfe with only 3 bytes */
    tgl_r_init(&r, b, 3);
    CHECK(tgl_r_bytes(&r, &n) == NULL && r.err);
    /* raw: a huge n (even SIZE_MAX) must not overflow */
    tgl_r_init(&r, b, 4);
    CHECK(tgl_r_raw(&r, (size_t)-1) == NULL && r.err);
    tgl_r_init(&r, b, 4);
    CHECK(tgl_r_raw(&r, 4) != NULL && tgl_r_raw(&r, 0) != NULL && !r.err);
    CHECK(tgl_r_raw(&r, 1) == NULL && r.err);
    /* empty/NULL buffer */
    tgl_r_init(&r, NULL, 0);
    CHECK(!r.err && tgl_r_left(&r) == 0 && tgl_r_u32(&r) == 0 && r.err);
    tgl_r_init(&r, NULL, 5);
    CHECK(r.err);
    /* no unaligned access: reads at odd offsets */
    {
        uint8_t buf[16];
        size_t i;
        for (i = 0; i < 16; i++) buf[i] = (uint8_t)(i * 17);
        tgl_r_init(&r, buf + 1, 12);
        CHECK(tgl_r_u32(&r) == (0x44332211u));
        CHECK(tgl_r_u64(&r) == 0xccbbaa9988776655ull);
    }
}

/* ---- reader fuzz: random sequences of operations on random buffers, always in an exact heap copy ---- */
static void test_fuzz_reader(void)
{
    int it;
    for (it = 0; it < 120000; it++) {
        size_t n = rnd() % 40, i;
        uint8_t *b = (uint8_t *)malloc(n ? n : 1);
        tgl_rbuf r;
        int ops = (int)(rnd() % 8) + 1;
        CHECK(b);
        for (i = 0; i < n; i++) b[i] = (rnd() % 3 == 0) ? (uint8_t)(0xfd + rnd() % 3) : (uint8_t)rnd();
        tgl_r_init(&r, b, n);
        while (ops--) {
            size_t got = 0, left = tgl_r_left(&r);
            switch (rnd() % 4) {
            case 0: (void)tgl_r_u32(&r); break;
            case 1: (void)tgl_r_u64(&r); break;
            case 2: {
                const uint8_t *q = tgl_r_bytes(&r, &got);
                if (q) { CHECK(got <= left); if (got) CHECK(q[got - 1] == q[got - 1]); }
                break;
            }
            default: {
                size_t k = rnd() % 3 == 0 ? (size_t)rnd() * 0x10001u : rnd() % 20;
                const uint8_t *q = tgl_r_raw(&r, k);
                if (q && k) CHECK(q[k - 1] == q[k - 1]);
                break;
            }
            }
            CHECK(tgl_r_left(&r) <= n);
        }
        free(b);
    }
}

/* ---- gunzip ---- */

static uint8_t *zcompress(const uint8_t *in, size_t n, int gzip, size_t *outn)
{
    z_stream zs;
    size_t cap = deflateBound(NULL, (uLong)n) + 64;
    uint8_t *o = (uint8_t *)malloc(cap);
    CHECK(o);
    memset(&zs, 0, sizeof zs);
    CHECK(deflateInit2(&zs, 6, Z_DEFLATED, gzip ? 31 : 15, 8, Z_DEFAULT_STRATEGY) == Z_OK);
    zs.next_in = (Bytef *)(uintptr_t)in; zs.avail_in = (uInt)n;
    zs.next_out = o; zs.avail_out = (uInt)cap;
    CHECK(deflate(&zs, Z_FINISH) == Z_STREAM_END);
    *outn = zs.total_out;
    deflateEnd(&zs);
    return o;
}

static void test_gunzip(void)
{
    /* gzip generato da python3 gzip.compress(b"hello hello hello hello\n", mtime=0) */
    static const uint8_t pygz[] = {
        0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0xff, 0xcb, 0x48, 0xcd, 0xc9, 0xc9, 0x57,
        0xc8, 0x40, 0x27, 0xb9, 0x00, 0x00, 0x88, 0x59, 0x0b, 0x18, 0x00, 0x00, 0x00 };
    uint8_t *o = NULL, *src, *z, *t;
    size_t on = 0, zn, i;
    int rc;
    rc = tgl_gunzip(pygz, sizeof pygz, 1000, &o, &on);
    CHECK(rc == TGL_OK && on == 24 && memcmp(o, "hello hello hello hello\n", 24) == 0);
    free(o);
    /* limite esatto e limite - 1 */
    o = NULL;
    CHECK(tgl_gunzip(pygz, sizeof pygz, 24, &o, &on) == TGL_OK && on == 24);
    free(o);
    o = (uint8_t *)1;
    CHECK(tgl_gunzip(pygz, sizeof pygz, 23, &o, &on) == TGL_ERR_PROTO && o == NULL);
    CHECK(tgl_gunzip(pygz, sizeof pygz, 0, &o, &on) == TGL_ERR_PROTO && o == NULL);
    /* zlib and gzip formats from the local zlib, with random and compressible data */
    src = (uint8_t *)malloc(200000);
    CHECK(src);
    for (i = 0; i < 200000; i++) src[i] = (i < 100000) ? (uint8_t)(i / 100) : (uint8_t)rnd();
    for (i = 0; i < 2; i++) {
        z = zcompress(src, 200000, (int)i, &zn);
        CHECK(tgl_gunzip(z, zn, 200000, &o, &on) == TGL_OK && on == 200000 && memcmp(o, src, on) == 0);
        free(o);
        CHECK(tgl_gunzip(z, zn, 199999, &o, &on) == TGL_ERR_PROTO && !o);
        /* trailing bytes */
        t = (uint8_t *)malloc(zn + 1);
        CHECK(t);
        memcpy(t, z, zn); t[zn] = 0;
        CHECK(tgl_gunzip(t, zn + 1, 300000, &o, &on) == TGL_ERR_PROTO && !o);
        free(t);
        /* every truncation (stepwise) fails */
        {
            size_t cut;
            for (cut = 0; cut < zn; cut += (cut < 64 ? 1 : 97)) {
                t = exact(z, cut);
                CHECK(tgl_gunzip(t, cut, 300000, &o, &on) != TGL_OK && !o);
                free(t);
            }
        }
        /* corruzione */
        t = exact(z, zn);
        t[zn / 2] ^= 0x55;
        rc = tgl_gunzip(t, zn, 300000, &o, &on);
        if (rc == TGL_OK) free(o);   /* rare: is there no checksum in raw zlib? there is adler: must not pass */
        CHECK(rc != TGL_OK);
        free(t);
        free(z);
    }
    free(src);
    /* bomba: 64 MiB di zeri (~64 KiB compressi), limite 16 MiB */
    src = (uint8_t *)calloc(64u << 20, 1);
    CHECK(src);
    z = zcompress(src, 64u << 20, 1, &zn);
    free(src);
    CHECK(zn < (1u << 20));
    CHECK(tgl_gunzip(z, zn, 16u << 20, &o, &on) == TGL_ERR_PROTO && o == NULL && on == 0);
    CHECK(tgl_gunzip(z, zn, 64u << 20, &o, &on) == TGL_OK && on == (64u << 20));
    free(o);
    CHECK(tgl_gunzip(z, zn, (64u << 20) - 1, &o, &on) == TGL_ERR_PROTO);
    free(z);
    /* argomenti e input degeneri */
    CHECK(tgl_gunzip(pygz, sizeof pygz, 100, NULL, &on) == TGL_ERR_ARG);
    CHECK(tgl_gunzip(NULL, 5, 100, &o, &on) == TGL_ERR_ARG);
    CHECK(tgl_gunzip(pygz, 0, 100, &o, &on) == TGL_ERR_PROTO && !o);
    t = exact("garbage!garbage!", 16);
    CHECK(tgl_gunzip(t, 16, 100, &o, &on) == TGL_ERR_PROTO);
    free(t);
    /* empty content */
    z = zcompress((const uint8_t *)"", 0, 1, &zn);
    CHECK(tgl_gunzip(z, zn, 0, &o, &on) == TGL_OK && on == 0 && o != NULL);
    free(o);
    free(z);
    /* a maximum limit of SIZE_MAX must not overflow */
    CHECK(tgl_gunzip(pygz, sizeof pygz, (size_t)-1, &o, &on) == TGL_OK && on == 24);
    free(o);
}

static void test_writer_growth(void)
{
    tgl_wbuf w;
    size_t i;
    tgl_w_init(&w);
    for (i = 0; i < 100000; i++) tgl_w_u32(&w, (uint32_t)i);
    CHECK(!w.err && w.len == 400000 && w.cap >= w.len);
    for (i = 0; i < 100000; i += 997) {
        tgl_rbuf r;
        tgl_r_init(&r, w.data + i * 4, 4);
        CHECK(tgl_r_u32(&r) == (uint32_t)i);
    }
    tgl_w_free(&w);
}

int main(void)
{
    test_writer_expected();
    test_roundtrip_all_lengths();
    test_reader_edges();
    test_writer_growth();
    test_fuzz_reader();
    test_gunzip();
    printf("test_tl: OK\n");
    return 0;
}
