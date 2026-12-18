/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Tests for core/tgl_cache.c: AES-256-GCM box. The raw primitive is checked with a published vector (NIST/McGrew-Viega GCM
 * test case 16), the box format and every kind of tampering through the public functions. */
#include "tgl_cache.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const uint8_t *tgl_cache_test_nonce;
int tgl_cache_gcm_raw(int enc, const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t aadn,
                      const uint8_t *in, size_t n, uint8_t *out, uint8_t tag[16]);

static void fail(const char *file, int line, const char *expr)
{
    fprintf(stderr, "FAIL %s:%d: %s\n", file, line, expr);
    exit(1);
}
#define CHECK(c) do { if (!(c)) fail(__FILE__, __LINE__, #c); } while (0)

static size_t unhex(const char *h, uint8_t *out)
{
    size_t n = strlen(h) / 2, i;
    for (i = 0; i < n; i++) {
        unsigned v;
        sscanf(h + 2 * i, "%2x", &v);
        out[i] = (uint8_t)v;
    }
    return n;
}

static void test_vector(void)
{
    uint8_t key[32], iv[12], pt[64], aad[32], ct[64], tag_exp[16], ct_exp[64], out[64], tag[16];
    size_t n;
    CHECK(unhex("feffe9928665731c6d6a8f9467308308feffe9928665731c6d6a8f9467308308", key) == 32);
    CHECK(unhex("cafebabefacedbaddecaf888", iv) == 12);
    n = unhex("d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a721c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b39", pt);
    CHECK(n == 60);
    CHECK(unhex("feedfacedeadbeeffeedfacedeadbeefabaddad2", aad) == 20);
    CHECK(unhex("522dc1f099567d07f47f37a32a84427d643a8cdcbfe5c0c97598a2bd2555d1aa8cb08e48590dbb3da7b08b1056828838c5f61e6393ba7a0abcc9f662", ct_exp) == 60);
    CHECK(unhex("76fc6ece0f4e1768cddf8853bb2d551b", tag_exp) == 16);
    CHECK(tgl_cache_gcm_raw(1, key, iv, aad, 20, pt, n, ct, tag) == TGL_OK);
    CHECK(memcmp(ct, ct_exp, 60) == 0 && memcmp(tag, tag_exp, 16) == 0);
    CHECK(tgl_cache_gcm_raw(0, key, iv, aad, 20, ct_exp, n, out, tag_exp) == TGL_OK);
    CHECK(memcmp(out, pt, 60) == 0);
    tag_exp[3] ^= 1;
    CHECK(tgl_cache_gcm_raw(0, key, iv, aad, 20, ct_exp, n, out, tag_exp) == TGL_ERR_SECURITY);
    tag_exp[3] ^= 1;
    aad[0] ^= 1;
    CHECK(tgl_cache_gcm_raw(0, key, iv, aad, 20, ct_exp, n, out, tag_exp) == TGL_ERR_SECURITY);
    printf("gcm vector ok\n");
}

static void test_box(void)
{
    uint8_t key[32], key2[32], nonce[12], *box = NULL, *pl = NULL, *b2;
    size_t bn = 0, pn = 0, i;
    const char *msg = "hello cache \xe2\x82\xac";
    size_t mn = strlen(msg);
    uint8_t exp_ct[64], exp_tag[16], aad[16];
    for (i = 0; i < 32; i++) { key[i] = (uint8_t)i; key2[i] = (uint8_t)(i + 1); }
    for (i = 0; i < 12; i++) nonce[i] = (uint8_t)(100 + i);
    /* layout and determinism with the nonce hook */
    tgl_cache_test_nonce = nonce;
    CHECK(tgl_cache_seal(key, "ctx-a", (const uint8_t *)msg, mn, &box, &bn) == TGL_OK);
    tgl_cache_test_nonce = NULL;
    CHECK(bn == mn + TGL_CACHE_OVERHEAD && memcmp(box, "LGC1", 4) == 0 && memcmp(box + 4, nonce, 12) == 0);
    memcpy(aad, "LGC1ctx-a", 9);
    CHECK(tgl_cache_gcm_raw(1, key, nonce, aad, 9, (const uint8_t *)msg, mn, exp_ct, exp_tag) == TGL_OK);
    CHECK(memcmp(box + 16, exp_ct, mn) == 0 && memcmp(box + 16 + mn, exp_tag, 16) == 0);
    CHECK(tgl_cache_open(key, "ctx-a", box, bn, &pl, &pn) == TGL_OK && pn == mn && memcmp(pl, msg, mn) == 0);
    free(pl); pl = NULL;
    /* random nonces differ */
    {
        uint8_t *b3 = NULL;
        size_t n3 = 0;
        CHECK(tgl_cache_seal(key, "ctx-a", (const uint8_t *)msg, mn, &b3, &n3) == TGL_OK);
        CHECK(memcmp(b3 + 4, box + 4, 12) != 0 && memcmp(b3 + 16, box + 16, mn) != 0);
        free(b3);
    }
    /* wrong key / context / every flipped byte / every truncation / extension */
    CHECK(tgl_cache_open(key2, "ctx-a", box, bn, &pl, &pn) == TGL_ERR_SECURITY && pl == NULL && pn == 0);
    CHECK(tgl_cache_open(key, "ctx-b", box, bn, &pl, &pn) == TGL_ERR_SECURITY && pl == NULL);
    CHECK(tgl_cache_open(key, "", box, bn, &pl, &pn) == TGL_ERR_SECURITY && pl == NULL);
    CHECK(tgl_cache_open(key, NULL, box, bn, &pl, &pn) == TGL_ERR_SECURITY && pl == NULL);
    b2 = malloc(bn + 1);
    CHECK(b2 != NULL);
    for (i = 0; i < bn; i++) {                       /* magic, nonce, ciphertext and tag: all authenticated */
        int bit;
        for (bit = 0; bit < 8; bit++) {
            memcpy(b2, box, bn);
            b2[i] ^= (uint8_t)(1 << bit);
            pl = (uint8_t *)1; pn = 99;
            CHECK(tgl_cache_open(key, "ctx-a", b2, bn, &pl, &pn) == TGL_ERR_SECURITY && pl == NULL && pn == 0);
        }
    }
    for (i = 0; i < bn; i++)
        CHECK(tgl_cache_open(key, "ctx-a", box, i, &pl, &pn) == TGL_ERR_SECURITY && pl == NULL);
    memcpy(b2, box, bn); b2[bn] = 0;
    CHECK(tgl_cache_open(key, "ctx-a", b2, bn + 1, &pl, &pn) == TGL_ERR_SECURITY && pl == NULL);
    free(b2);
    free(box);
    /* empty plaintext, argument checks */
    CHECK(tgl_cache_seal(key, "x", (const uint8_t *)"", 0, &box, &bn) == TGL_OK && bn == TGL_CACHE_OVERHEAD);
    CHECK(tgl_cache_open(key, "x", box, bn, &pl, &pn) == TGL_OK && pn == 0);
    free(pl); free(box); pl = box = NULL;
    CHECK(tgl_cache_seal(NULL, "x", (const uint8_t *)"a", 1, &box, &bn) == TGL_ERR_ARG);
    CHECK(tgl_cache_seal(key, "x", NULL, 5, &box, &bn) == TGL_ERR_ARG);
    CHECK(tgl_cache_open(key, "x", NULL, 40, &pl, &pn) == TGL_ERR_ARG);
    /* 3 MB round trip */
    {
        size_t big = 3u << 20;
        uint8_t *p = malloc(big);
        CHECK(p != NULL);
        for (i = 0; i < big; i++) p[i] = (uint8_t)(i * 7 + (i >> 8));
        CHECK(tgl_cache_seal(key, "big", p, big, &box, &bn) == TGL_OK && bn == big + TGL_CACHE_OVERHEAD);
        CHECK(tgl_cache_open(key, "big", box, bn, &pl, &pn) == TGL_OK && pn == big && memcmp(pl, p, big) == 0);
        box[bn / 2] ^= 0x40;
        free(pl);
        CHECK(tgl_cache_open(key, "big", box, bn, &pl, &pn) == TGL_ERR_SECURITY && pl == NULL);
        free(box); free(p);
    }
    printf("box ok\n");
}

int main(void)
{
    test_vector();
    test_box();
    printf("cache tests passed\n");
    return 0;
}
