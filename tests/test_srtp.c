/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Host tests for core/tgl_srtp.c: the RFC 3711 appendix B.2 AES-CM keystream and B.3 key derivation vectors, packet known answers
 * (computed independently with Python hmac / hashlib and the openssl command line from the RFC rules), rollover counter (ROC),
 * replay window, tampering, SRTCP, and mutated input. */
#include "tgl_crypto.h"
#include "tgl_srtp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check_fail(const char *f, int l, const char *e) { fprintf(stderr, "FAIL %s:%d: %s\n", f, l, e); exit(1); }
#define CHECK(c) do { if (!(c)) check_fail(__FILE__, __LINE__, #c); } while (0)

static size_t unhex(const char *h, uint8_t *out)
{
    size_t n = strlen(h) / 2, i;
    for (i = 0; i < n; i++) { unsigned v; sscanf(h + 2 * i, "%2x", &v); out[i] = (uint8_t)v; }
    return n;
}

static uint8_t MK[16], MS[14];
static void init_master(void)
{
    unhex("E1F97A0D3E018BE0D64FA32C06DE4139", MK);          /* RFC 3711 B.3 */
    unhex("0EC675AD498AFEEBB6960B3AABE6", MS);
}

static void test_rfc_vectors(void)
{
    uint8_t k[16], salt[14], iv[16], ks[48], exp[48], out[20], e[20];
    /* B.2: AES-CM keystream, session key 2B7E..., salt F0F1...FD, IV = salt * 2^16 */
    unhex("2B7E151628AED2A6ABF7158809CF4F3C", k);
    unhex("F0F1F2F3F4F5F6F7F8F9FAFBFCFD", salt);
    memcpy(iv, salt, 14); iv[14] = iv[15] = 0;
    memset(ks, 0, sizeof ks);
    CHECK(tgl_aes128_ctr(k, iv, ks, ks, sizeof ks) == TGL_OK);
    unhex("E03EAD0935C95E80E166B16DD92B4EB4D23513162B02D0F72A43A2FE4A5F97AB41E95B3BB0A2E8DD477901E4FCA894C0", exp);
    CHECK(memcmp(ks, exp, 48) == 0);
    /* B.3: key derivation, rate 0 */
    CHECK(tgl_srtp_kdf(MK, MS, 0, out, 16) == TGL_OK); unhex("C61E7A93744F39EE10734AFE3FF7A087", e); CHECK(memcmp(out, e, 16) == 0);
    CHECK(tgl_srtp_kdf(MK, MS, 2, out, 14) == TGL_OK); unhex("30CBBC08863D8C85D49DB34A9AE1", e); CHECK(memcmp(out, e, 14) == 0);
    CHECK(tgl_srtp_kdf(MK, MS, 1, out, 20) == TGL_OK); unhex("CEBE321F6FF7716B6FD4AB49AF256A156D38BAA4", e); CHECK(memcmp(out, e, 20) == 0);
    /* the RTCP labels (3, 4, 5), same master: values from the same derivation */
    CHECK(tgl_srtp_kdf(MK, MS, 3, out, 16) == TGL_OK); unhex("4C1AA45A81F73D61C800BBB00FBB1EAA", e); CHECK(memcmp(out, e, 16) == 0);
    CHECK(tgl_srtp_kdf(MK, MS, 4, out, 20) == TGL_OK); unhex("8D54534FEB49AE8E7993A6BD0B844FC323A93DFD", e); CHECK(memcmp(out, e, 20) == 0);
    CHECK(tgl_srtp_kdf(MK, MS, 5, out, 14) == TGL_OK); unhex("9581C7AD87B3E530BF3E4454A8B3", e); CHECK(memcmp(out, e, 14) == 0);
    CHECK(tgl_srtp_kdf(MK, MS, 6, out, 14) != TGL_OK);
}

static size_t mkrtp(uint8_t *b, uint16_t seq, uint32_t ts, uint32_t ssrc, int plen, int base)
{
    int i;
    b[0] = 0x80; b[1] = 0x60; b[2] = (uint8_t)(seq >> 8); b[3] = (uint8_t)seq;
    b[4] = (uint8_t)(ts >> 24); b[5] = (uint8_t)(ts >> 16); b[6] = (uint8_t)(ts >> 8); b[7] = (uint8_t)ts;
    b[8] = (uint8_t)(ssrc >> 24); b[9] = (uint8_t)(ssrc >> 16); b[10] = (uint8_t)(ssrc >> 8); b[11] = (uint8_t)ssrc;
    for (i = 0; i < plen; i++) b[12 + i] = (uint8_t)(base + i);
    return (size_t)(12 + plen);
}

static void test_known_answers(void)
{
    tgl_srtp s;
    uint8_t b[200], exp[200];
    size_t n, out, en;
    CHECK(tgl_srtp_init(&s, TGL_SRTP_AES128_CM_SHA1_80, MK, MS) == TGL_OK);
    n = mkrtp(b, 1000, 160, 0xDEADBEEF, 40, 0);
    CHECK(tgl_srtp_protect(&s, b, n, sizeof b, &out) == TGL_OK && out == n + 10);
    en = unhex("806003e8000000a0deadbeefdba0437579feaff7171f06d0d0531d1d7562992da0be8f3dc24a763473fe5be322ca97af036094b46b859205bc0131f6d1c7", exp);
    CHECK(out == en && memcmp(b, exp, en) == 0);
    tgl_srtp_wipe(&s);
    CHECK(tgl_srtp_init(&s, TGL_SRTP_AES128_CM_SHA1_32, MK, MS) == TGL_OK);       /* 32-bit tag */
    n = mkrtp(b, 1000, 160, 0xDEADBEEF, 40, 0);
    CHECK(tgl_srtp_protect(&s, b, n, sizeof b, &out) == TGL_OK && out == n + 4);
    en = unhex("806003e8000000a0deadbeefdba0437579feaff7171f06d0d0531d1d7562992da0be8f3dc24a763473fe5be322ca97af036094b46b859205", exp);
    CHECK(out == en && memcmp(b, exp, en) == 0);
    tgl_srtp_wipe(&s);
    /* SRTCP (80-bit tag, index 0 then 1) */
    CHECK(tgl_srtp_init(&s, TGL_SRTP_AES128_CM_SHA1_80, MK, MS) == TGL_OK);
    unhex("81c900071234abcd", b);
    {
        int i;
        for (i = 0; i < 28; i++) b[8 + i] = (uint8_t)(20 + i);
    }
    CHECK(tgl_srtp_protect_rtcp(&s, b, 36, sizeof b, &out) == TGL_OK && out == 36 + 4 + 10);
    en = unhex("81c900071234abcde32ca893f64473649cfcade7a900ee677fd7516657aecfa8e05f452d800000006c8174dee93808452a7f", exp);
    CHECK(out == en && memcmp(b, exp, en) == 0);
    unhex("81c900071234abcd", b);
    { int i; for (i = 0; i < 28; i++) b[8 + i] = (uint8_t)(20 + i); }
    CHECK(tgl_srtp_protect_rtcp(&s, b, 36, sizeof b, &out) == TGL_OK);
    en = unhex("81c900071234abcdf43e355a8a14ffa60a5c204dcf255d60b53ef7e305d04181403fa48180000001665d0d6ada3837c095d5", exp);
    CHECK(out == en && memcmp(b, exp, en) == 0);
    tgl_srtp_wipe(&s);
}

static void test_roundtrip_roc_replay(void)
{
    tgl_srtp tx, rx;
    uint8_t b[200], copy[200];
    size_t n, out, plain;
    uint32_t i, seq;
    CHECK(tgl_srtp_init(&tx, TGL_SRTP_AES128_CM_SHA1_80, MK, MS) == TGL_OK && tgl_srtp_init(&rx, TGL_SRTP_AES128_CM_SHA1_80, MK, MS) == TGL_OK);
    /* 70000 packets: the 16-bit sequence number wraps once (ROC 0 -> 1) */
    for (i = 0; i < 70000; i++) {
        seq = (65000 + i) & 0xFFFF;
        n = mkrtp(b, (uint16_t)seq, i * 160, 0x11223344, 20, (int)i);
        memcpy(copy, b, n);
        CHECK(tgl_srtp_protect(&tx, b, n, sizeof b, &out) == TGL_OK);
        CHECK(memcmp(b + 12, copy + 12, 20) != 0);                         /* encrypted */
        plain = 0;
        CHECK(tgl_srtp_unprotect(&rx, b, out, &plain) == TGL_OK && plain == n && memcmp(b, copy, n) == 0);
    }
    /* known answer after the wrap: sequence 5 with ROC 1 */
    {
        tgl_srtp k, r;
        uint8_t exp[200];
        size_t en;
        CHECK(tgl_srtp_init(&k, TGL_SRTP_AES128_CM_SHA1_80, MK, MS) == TGL_OK && tgl_srtp_init(&r, TGL_SRTP_AES128_CM_SHA1_80, MK, MS) == TGL_OK);
        n = mkrtp(b, 65535, 0, 0xDEADBEEF, 20, 40); CHECK(tgl_srtp_protect(&k, b, n, sizeof b, &out) == TGL_OK);
        CHECK(tgl_srtp_unprotect(&r, b, out, &plain) == TGL_OK);
        n = mkrtp(b, 5, 320, 0xDEADBEEF, 20, 40);
        CHECK(tgl_srtp_protect(&k, b, n, sizeof b, &out) == TGL_OK);
        en = unhex("8060000500000140deadbeefccbed3db7d421385372a3d9c34fcf05429f295ac3d205ae9488cde4a6f52", exp);
        /* (the Python vector had no packet 65535 before: it used ROC 1 straight away; here ROC becomes 1 by the wrap, same bytes) */
        CHECK(out == en && memcmp(b, exp, en) == 0);
        CHECK(tgl_srtp_unprotect(&r, b, out, &plain) == TGL_OK && plain == n);
        tgl_srtp_wipe(&k); tgl_srtp_wipe(&r);
    }
    /* replay, reordering inside the window, too old, tamper */
    tgl_srtp_wipe(&tx); tgl_srtp_wipe(&rx);
    CHECK(tgl_srtp_init(&tx, TGL_SRTP_AES128_CM_SHA1_80, MK, MS) == TGL_OK && tgl_srtp_init(&rx, TGL_SRTP_AES128_CM_SHA1_80, MK, MS) == TGL_OK);
    {
        uint8_t pk[100][100]; size_t pl[100];
        int k;
        for (k = 0; k < 100; k++) {
            n = mkrtp(pk[k], (uint16_t)(100 + k), (uint32_t)k, 7, 10, k);
            CHECK(tgl_srtp_protect(&tx, pk[k], n, 100, &pl[k]) == TGL_OK);
        }
        memcpy(b, pk[10], pl[10]);
        CHECK(tgl_srtp_unprotect(&rx, b, pl[10], &plain) == TGL_OK);       /* first packet seen: sequence 110 */
        memcpy(b, pk[10], pl[10]);
        CHECK(tgl_srtp_unprotect(&rx, b, pl[10], &plain) == TGL_ERR_SRTP_REPLAY);
        memcpy(b, pk[9], pl[9]);
        CHECK(tgl_srtp_unprotect(&rx, b, pl[9], &plain) == TGL_OK);        /* late, inside the window */
        memcpy(b, pk[9], pl[9]);
        CHECK(tgl_srtp_unprotect(&rx, b, pl[9], &plain) == TGL_ERR_SRTP_REPLAY);
        memcpy(b, pk[90], pl[90]);
        CHECK(tgl_srtp_unprotect(&rx, b, pl[90], &plain) == TGL_OK);       /* jump ahead */
        memcpy(b, pk[11], pl[11]);
        CHECK(tgl_srtp_unprotect(&rx, b, pl[11], &plain) == TGL_ERR_SRTP_REPLAY);   /* 79 behind the newest: outside the 64 window, never seen */
        memcpy(b, pk[50], pl[50]); b[15] ^= 1;
        CHECK(tgl_srtp_unprotect(&rx, b, pl[50], &plain) == TGL_ERR_SRTP_AUTH);     /* payload bit flip */
        memcpy(b, pk[50], pl[50]); b[2] ^= 1;
        CHECK(tgl_srtp_unprotect(&rx, b, pl[50], &plain) == TGL_ERR_SRTP_AUTH);     /* header bit flip */
        memcpy(b, pk[50], pl[50]); b[pl[50] - 1] ^= 0x80;
        CHECK(tgl_srtp_unprotect(&rx, b, pl[50], &plain) == TGL_ERR_SRTP_AUTH);     /* tag bit flip */
        memcpy(b, pk[50], pl[50]);
        CHECK(tgl_srtp_unprotect(&rx, b, pl[50], &plain) == TGL_OK);       /* a failed attempt did not consume it */
        CHECK(tgl_srtp_unprotect(&rx, b, 5, &plain) == TGL_ERR_PROTO);
        CHECK(tgl_srtp_unprotect(&rx, b, 20, &plain) != TGL_OK);
    }
    /* two directions with other keys never accept each other */
    {
        uint8_t k2[16];
        tgl_srtp o;
        memcpy(k2, MK, 16); k2[0] ^= 1;
        CHECK(tgl_srtp_init(&o, TGL_SRTP_AES128_CM_SHA1_80, k2, MS) == TGL_OK);
        n = mkrtp(b, 1, 1, 1, 10, 1);
        CHECK(tgl_srtp_protect(&o, b, n, sizeof b, &out) == TGL_OK);
        CHECK(tgl_srtp_unprotect(&rx, b, out, &plain) == TGL_ERR_SRTP_AUTH);
        tgl_srtp_wipe(&o);
    }
    tgl_srtp_wipe(&tx); tgl_srtp_wipe(&rx);
}

static void test_rtcp_roundtrip(void)
{
    tgl_srtp tx, rx;
    uint8_t b[200], pk[2][100];
    size_t n = 36, out, plain, pl[2];
    int i;
    CHECK(tgl_srtp_init(&tx, TGL_SRTP_AES128_CM_SHA1_80, MK, MS) == TGL_OK && tgl_srtp_init(&rx, TGL_SRTP_AES128_CM_SHA1_80, MK, MS) == TGL_OK);
    for (i = 0; i < 2; i++) {
        unhex("81c900071234abcd", pk[i]);
        memset(pk[i] + 8, 0x40 + i, 28);
        CHECK(tgl_srtp_protect_rtcp(&tx, pk[i], n, 100, &pl[i]) == TGL_OK);
    }
    CHECK(tgl_srtp_unprotect_rtcp(&rx, pk[1], pl[1], &plain) == TGL_OK && plain == n && pk[1][8] == 0x41 && pk[1][0] == 0x81);
    memcpy(b, pk[0], pl[0]);
    CHECK(tgl_srtp_unprotect_rtcp(&rx, b, pl[0], &plain) == TGL_OK && b[8] == 0x40);        /* older index inside the window */
    memcpy(b, pk[0], pl[0]);
    CHECK(tgl_srtp_unprotect_rtcp(&rx, b, pl[0], &plain) == TGL_ERR_SRTP_REPLAY);
    unhex("81c900071234abcd", b); memset(b + 8, 1, 28);
    CHECK(tgl_srtp_protect_rtcp(&tx, b, n, sizeof b, &out) == TGL_OK);
    b[10] ^= 1;
    CHECK(tgl_srtp_unprotect_rtcp(&rx, b, out, &plain) == TGL_ERR_SRTP_AUTH);
    CHECK(tgl_srtp_unprotect_rtcp(&rx, b, 10, &plain) == TGL_ERR_PROTO);
    tgl_srtp_wipe(&tx); tgl_srtp_wipe(&rx);
}

static void test_hostile(void)
{
    tgl_srtp rx, tx;
    uint8_t good[120], b[200];
    size_t n, out, plain;
    unsigned seed = 99;
    int it, i;
    CHECK(tgl_srtp_init(&rx, TGL_SRTP_AES128_CM_SHA1_80, MK, MS) == TGL_OK && tgl_srtp_init(&tx, TGL_SRTP_AES128_CM_SHA1_80, MK, MS) == TGL_OK);
    n = mkrtp(good, 77, 1, 5, 30, 3);
    CHECK(tgl_srtp_protect(&tx, good, n, sizeof good, &out) == TGL_OK);
    for (it = 0; it < 30000; it++) {
        size_t len = out;
        memcpy(b, good, out);
        for (i = 0; i < 1 + (int)(seed % 3); i++) { seed = seed * 1103515245u + 12345u; b[(seed >> 8) % out] ^= (uint8_t)(1 + (seed >> 20) % 255); }
        seed = seed * 1103515245u + 12345u;
        if ((seed >> 7) % 4 == 0) len = (seed >> 11) % (out + 1);
        if (len == out && memcmp(b, good, out) == 0) continue;           /* two mutations cancelled out: that is the genuine packet */
        (void)tgl_srtp_unprotect(&rx, b, len, &plain);
        (void)tgl_srtp_unprotect_rtcp(&rx, b, len, &plain);
    }
    CHECK(tgl_srtp_unprotect(&rx, good, out, &plain) == TGL_OK);          /* the real packet still works afterwards */
    CHECK(tgl_srtp_init(&rx, 9, MK, MS) != TGL_OK);
    tgl_srtp_wipe(&rx); tgl_srtp_wipe(&tx);
}

int main(void)
{
    init_master();
    test_rfc_vectors();
    test_known_answers();
    test_roundtrip_roc_replay();
    test_rtcp_roundtrip();
    test_hostile();
    printf("test_srtp: all passed\n");
    return 0;
}
