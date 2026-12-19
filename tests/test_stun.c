/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Host tests for core/tgl_stun.c: the RFC 5769 sample request (MESSAGE-INTEGRITY and FINGERPRINT verified against the published bytes,
 * and independently re-computed with Python hmac / zlib), XOR-MAPPED-ADDRESS, builder round trips, TURN attributes, long-term key,
 * malformed and mutated input (the parser must never read out of bounds: ASan / UBSan run this). */
#include "tgl_stun.h"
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

/* RFC 5769 section 2.1: sample request (SOFTWARE, PRIORITY, ICE-CONTROLLED, USERNAME "evtj:h6vY", MESSAGE-INTEGRITY, FINGERPRINT) */
static void test_rfc5769(void)
{
    static const char *hex =
        "000100582112a442b7e7a701bc34d686fa87dfae8022001053545 54e207465737420636c69656e7400240004 6e0001ff80290008932ff9b151263b36"
        "000600096576746a3a68367659202020000800149aeaa70cbfd8cb56781ef2b5b2d3f249c1b571a280280004e57a3bcf";
    char clean[512];
    uint8_t b[200], mut[200];
    tgl_stun_msg m;
    size_t n, i, j = 0;
    for (i = 0; hex[i]; i++) if (hex[i] != ' ') clean[j++] = hex[i];
    clean[j] = 0;
    n = unhex(clean, b);
    CHECK(n == 108);
    CHECK(tgl_stun_looks_like(b, n));
    CHECK(tgl_stun_parse(b, n, &m) == TGL_OK);              /* the fingerprint is verified inside */
    CHECK(m.type == 0x0001 && tgl_stun_method(m.type) == TGL_STUN_BINDING && tgl_stun_class(m.type) == TGL_STUN_REQUEST);
    CHECK(m.has_fingerprint && m.has_integrity && m.has_priority && m.priority == 0x6e0001ff);
    CHECK(m.has_controlled && m.controlled == 0x932ff9b151263b36ull && !m.has_controlling);
    CHECK(m.username_n == 9 && memcmp(m.username, "evtj:h6vY", 9) == 0);
    CHECK(tgl_stun_check_integrity(b, n, &m, (const uint8_t *)"VOkJxbRl1RmTxUk/WvJxBt", 22) == TGL_OK);
    CHECK(tgl_stun_check_integrity(b, n, &m, (const uint8_t *)"VOkJxbRl1RmTxUk/WvJxBu", 22) == TGL_ERR_SECURITY);
    /* one flipped bit anywhere breaks the fingerprint (or the structure) */
    for (i = 0; i < n; i++) {
        memcpy(mut, b, n);
        mut[i] ^= 0x01;
        /* the FINGERPRINT attribute header (bytes 100..103) turned into an unknown attribute is still a legal message without a fingerprint */
        CHECK(tgl_stun_parse(mut, n, &m) != TGL_OK || (i >= 100 && i < 104));
    }
    CHECK(tgl_stun_parse(b, n - 4, &m) != TGL_OK);
    CHECK(tgl_stun_parse(b, 19, &m) != TGL_OK);
}

static void test_xor_addresses(void)
{
    /* RFC 5769 section 2.2: response with XOR-MAPPED-ADDRESS 192.0.2.1:32853 */
    uint8_t b[160];
    uint8_t tx[12];
    tgl_stun_w w;
    tgl_stun_msg m;
    tgl_addr a, a6;
    int n;
    unhex("b7e7a701bc34d686fa87dfae", tx);
    tgl_stun_w_init(&w, b, sizeof b, tgl_stun_type(TGL_STUN_BINDING, TGL_STUN_SUCCESS), tx);
    CHECK(tgl_addr_parse("192.0.2.1", 32853, &a) == TGL_OK);
    tgl_stun_w_xaddr(&w, TGL_STUN_A_XOR_MAPPED, &a);
    n = tgl_stun_w_end(&w, NULL, 0, 0);
    CHECK(n == 20 + 12);
    {
        uint8_t exp[12];
        unhex("002000080001a147e112a643", exp);              /* the attribute as printed in RFC 5769 */
        CHECK(memcmp(b + 20, exp, 12) == 0);
    }
    CHECK(tgl_stun_parse(b, (size_t)n, &m) == TGL_OK && m.has_mapped && tgl_addr_eq(&m.mapped, &a) && m.type == 0x0101);
    /* IPv6: the mask includes the transaction id */
    CHECK(tgl_addr_parse("2001:db8:1234:5678:11:2233:4455:6677", 32853, &a6) == TGL_OK);
    tgl_stun_w_init(&w, b, sizeof b, tgl_stun_type(TGL_STUN_ALLOCATE, TGL_STUN_SUCCESS), tx);
    tgl_stun_w_xaddr(&w, TGL_STUN_A_XOR_RELAYED, &a6);
    tgl_stun_w_xaddr(&w, TGL_STUN_A_XOR_MAPPED, &a);
    tgl_stun_w_u32(&w, TGL_STUN_A_LIFETIME, 600);
    n = tgl_stun_w_end(&w, (const uint8_t *)"k", 1, 1);
    CHECK(n > 0 && tgl_stun_parse(b, (size_t)n, &m) == TGL_OK);
    CHECK(m.has_relayed && tgl_addr_eq(&m.relayed, &a6) && m.has_mapped && tgl_addr_eq(&m.mapped, &a) && m.lifetime == 600);
    CHECK(tgl_stun_check_integrity(b, (size_t)n, &m, (const uint8_t *)"k", 1) == TGL_OK);
    CHECK(tgl_addr_parse("not an ip", 1, &a) != TGL_OK && tgl_addr_parse("1.2.3.4", 70000, &a) != TGL_OK);
}

static void test_builder(void)
{
    uint8_t b[400], tx[12], key[16], big[300];
    tgl_stun_w w;
    tgl_stun_msg m;
    int n, i;
    for (i = 0; i < 12; i++) tx[i] = (uint8_t)(i * 5 + 1);
    tgl_stun_w_init(&w, b, sizeof b, tgl_stun_type(TGL_STUN_BINDING, TGL_STUN_REQUEST), tx);
    tgl_stun_w_str(&w, TGL_STUN_A_USERNAME, "abcd:efgh1");               /* 10 bytes: padded */
    tgl_stun_w_u32(&w, TGL_STUN_A_PRIORITY, 0x7e0000ff);
    tgl_stun_w_u64(&w, TGL_STUN_A_CONTROLLING, 0x0102030405060708ull);
    tgl_stun_w_attr(&w, TGL_STUN_A_USE_CANDIDATE, NULL, 0);
    n = tgl_stun_w_end(&w, (const uint8_t *)"pwdpwdpwdpwdpwdpwdpwdpwd", 24, 1);
    CHECK(n > 0 && (n & 3) == 0);
    CHECK(tgl_stun_parse(b, (size_t)n, &m) == TGL_OK);
    CHECK(m.username_n == 10 && m.use_candidate && m.has_controlling && m.controlling == 0x0102030405060708ull);
    CHECK(tgl_stun_check_integrity(b, (size_t)n, &m, (const uint8_t *)"pwdpwdpwdpwdpwdpwdpwdpwd", 24) == TGL_OK);
    CHECK(tgl_stun_check_integrity(b, (size_t)n, &m, (const uint8_t *)"pwdpwdpwdpwdpwdpwdpwdpwe", 24) == TGL_ERR_SECURITY);
    /* an attribute appended after MESSAGE-INTEGRITY is not covered by it */
    {
        uint8_t c[420];
        size_t fp = (size_t)n - 8;                                         /* drop FINGERPRINT, append a SOFTWARE, add a new FINGERPRINT */
        tgl_stun_w w2;
        memcpy(c, b, fp);
        c[2] = (uint8_t)((fp + 8 - 20) >> 8); c[3] = (uint8_t)(fp + 8 - 20);
        memcpy(c + fp, "\x80\x22\x00\x04" "evil", 8);
        CHECK(tgl_stun_parse(c, fp + 8, &m) == TGL_OK);                      /* no fingerprint: fine */
        /* RFC 5389 15.4: the integrity covers up to itself, so a later attribute neither breaks it nor is it reported (the parser ignores it) */
        CHECK(m.has_integrity && tgl_stun_check_integrity(c, fp + 8, &m, (const uint8_t *)"pwdpwdpwdpwdpwdpwdpwdpwd", 24) == TGL_OK && m.username_n == 10);
        (void)w2;
    }
    /* overflow is reported, never written */
    tgl_stun_w_init(&w, b, 32, tgl_stun_type(TGL_STUN_BINDING, TGL_STUN_REQUEST), tx);
    memset(big, 'x', sizeof big);
    tgl_stun_w_attr(&w, TGL_STUN_A_DATA, big, sizeof big);
    CHECK(tgl_stun_w_end(&w, NULL, 0, 0) < 0);
    /* TURN long-term key = MD5(user:realm:pass), value from Python hashlib */
    CHECK(tgl_stun_lt_key("user", "realm", 5, "pass", key) == TGL_OK);
    {
        uint8_t exp[16];
        unhex("8493fbc53ba582fb4c044c456bdc40eb", exp);
        CHECK(memcmp(key, exp, 16) == 0);
    }
    CHECK(tgl_crc32((const uint8_t *)"123456789", 9) == 0xCBF43926u);
    CHECK(tgl_stun_type(TGL_STUN_ALLOCATE, TGL_STUN_ERROR) == 0x0113 && tgl_stun_type(TGL_STUN_SEND, TGL_STUN_INDICATION) == 0x0016);
    CHECK(tgl_stun_method(0x0118) == TGL_STUN_CREATE_PERMISSION && tgl_stun_class(0x0118) == TGL_STUN_ERROR);
}

static void test_hostile(void)
{
    uint8_t b[200], mut[200];
    uint8_t tx[12] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
    tgl_stun_w w;
    tgl_stun_msg m;
    int n, it, i;
    unsigned seed = 12345;
    tgl_stun_w_init(&w, b, sizeof b, tgl_stun_type(TGL_STUN_BINDING, TGL_STUN_REQUEST), tx);
    tgl_stun_w_str(&w, TGL_STUN_A_USERNAME, "aaaa:bbbb");
    tgl_stun_w_xaddr(&w, TGL_STUN_A_XOR_PEER, &(tgl_addr){ .fam = TGL_ADDR_V4, .ip = { 1, 2, 3, 4 }, .port = 99 });
    tgl_stun_w_error(&w, 401, "Unauthorized");
    n = tgl_stun_w_end(&w, (const uint8_t *)"0123456789abcdef0123", 20, 1);
    CHECK(n > 0);
    for (it = 0; it < 20000; it++) {                       /* mutated copies: any outcome is fine, a crash is not */
        memcpy(mut, b, (size_t)n);
        for (i = 0; i < 1 + (int)(seed % 4); i++) { seed = seed * 1103515245u + 12345u; mut[(seed >> 8) % (unsigned)n] = (uint8_t)(seed >> 3); }
        seed = seed * 1103515245u + 12345u;
        (void)tgl_stun_parse(mut, (seed >> 4) % 3 == 0 ? (size_t)n - ((seed >> 9) % 8) : (size_t)n, &m);
        if (m.has_integrity) (void)tgl_stun_check_integrity(mut, (size_t)n, &m, (const uint8_t *)"x", 1);
    }
    for (it = 0; it < 20000; it++) {                       /* random garbage with a valid header shape */
        size_t len = (seed >> 5) % 90 & ~(size_t)3;
        seed = seed * 1103515245u + 12345u;
        for (i = 0; i < (int)len + 20; i++) { seed = seed * 1103515245u + 12345u; mut[i] = (uint8_t)(seed >> 11); }
        mut[0] &= 0x3F; mut[2] = 0; mut[3] = (uint8_t)len; mut[4] = 0x21; mut[5] = 0x12; mut[6] = 0xA4; mut[7] = 0x42;
        (void)tgl_stun_parse(mut, len + 20, &m);
    }
    CHECK(tgl_stun_parse(NULL, 0, &m) != TGL_OK);
}

int main(void)
{
    test_rfc5769();
    test_xor_addresses();
    test_builder();
    test_hostile();
    printf("test_stun: all passed\n");
    return 0;
}
