/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Host tests for core/tgl_callsig.c: the signalling cipher against vectors computed independently (Python hashlib + the openssl
 * command line, from the rules of tgcalls EncryptedConnection::encryptRawPacket / decryptRawPacket and CryptoHelper; Telegram
 * publishes no vector for this packet format), replay and tamper handling, and the JSON messages. */
#include "tgl_callsig.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check_fail(const char *f, int l, const char *e) { fprintf(stderr, "FAIL %s:%d: %s\n", f, l, e); exit(1); }
#define CHECK(c) do { if (!(c)) check_fail(__FILE__, __LINE__, #c); } while (0)

static uint8_t KEY[256];
static void make_key(void) { int i; for (i = 0; i < 256; i++) KEY[i] = (uint8_t)((i * 7 + 3) & 255); }

static size_t unhex(const char *h, uint8_t *out)
{
    size_t n = strlen(h) / 2, i;
    for (i = 0; i < n; i++) { unsigned v; sscanf(h + 2 * i, "%2x", &v); out[i] = (uint8_t)v; }
    return n;
}

static const char *VEC_A = "9fba59971c63227f3ea2e98d4a79258e853e05e7c0f1e6a7793df6b4cc24";     /* caller, seq 1, "hello call" */
static const char *VEC_B = "57e5f591c49697dd9384b4ebb77eca8c59156a38c1de545fe30a484c867a6568da13c45e586771ffc0c2b4"; /* callee, seq 7 */

static void test_vectors(void)
{
    tgl_callsig caller, callee;
    uint8_t exp[200], pkt[200], plain[200];
    size_t n, pn;
    CHECK(tgl_callsig_init(&caller, KEY, 1) == TGL_OK && tgl_callsig_init(&callee, KEY, 0) == TGL_OK);
    n = unhex(VEC_A, exp);
    CHECK(tgl_callsig_seal_seq(&caller, 1, (const uint8_t *)"hello call", 10, pkt, sizeof pkt, &pn) == TGL_OK);
    CHECK(pn == n && memcmp(pkt, exp, n) == 0);
    CHECK(tgl_callsig_open(&callee, exp, n, plain, sizeof plain, &pn) == TGL_OK && pn == 10 && memcmp(plain, "hello call", 10) == 0);
    n = unhex(VEC_B, exp);
    CHECK(tgl_callsig_seal_seq(&callee, 7, (const uint8_t *)"{\"@type\": \"MediaState\"}", 23, pkt, sizeof pkt, &pn) == TGL_OK);
    CHECK(pn == n && memcmp(pkt, exp, n) == 0);
    CHECK(tgl_callsig_open(&caller, exp, n, plain, sizeof plain, &pn) == TGL_OK && pn == 23 && memcmp(plain, "{\"@type\": \"MediaState\"}", 23) == 0);
    /* the very same packet is not valid for a receiver of the same role: the direction is part of the key schedule */
    {
        tgl_callsig other;
        CHECK(tgl_callsig_init(&other, KEY, 0) == TGL_OK);
        n = unhex(VEC_B, exp);
        CHECK(tgl_callsig_open(&other, exp, n, plain, sizeof plain, &pn) == TGL_ERR_SECURITY);
        CHECK(tgl_callsig_init(&other, KEY, 1) == TGL_OK);
        n = unhex(VEC_A, exp);
        CHECK(tgl_callsig_open(&other, exp, n, plain, sizeof plain, &pn) == TGL_ERR_SECURITY);
    }
    tgl_callsig_wipe(&caller); tgl_callsig_wipe(&callee);
}

static void test_roundtrip(void)
{
    tgl_callsig a, b;
    uint8_t pkt[300], plain[300], payload[100];
    size_t pn, on;
    int i;
    CHECK(tgl_callsig_init(&a, KEY, 1) == TGL_OK && tgl_callsig_init(&b, KEY, 0) == TGL_OK);
    for (i = 0; i < 100; i++) payload[i] = (uint8_t)(i * 3);
    for (i = 1; i <= 5; i++) {
        size_t len = (size_t)i * 17;
        CHECK(tgl_callsig_seal(&a, payload, len, pkt, sizeof pkt, &pn) == TGL_OK && pn == len + 20);
        CHECK(a.counter == (uint32_t)i);
        CHECK(tgl_callsig_open(&b, pkt, pn, plain, sizeof plain, &on) == TGL_OK && on == len && memcmp(plain, payload, len) == 0);
        CHECK(tgl_callsig_seal(&b, payload, len, pkt, sizeof pkt, &pn) == TGL_OK);
        CHECK(tgl_callsig_open(&a, pkt, pn, plain, sizeof plain, &on) == TGL_OK && on == len && memcmp(plain, payload, len) == 0);
    }
    /* size limits */
    CHECK(tgl_callsig_seal(&a, payload, 0, pkt, sizeof pkt, &pn) == TGL_ERR_ARG);
    CHECK(tgl_callsig_seal(&a, payload, 100, pkt, 119, &pn) == TGL_ERR_ARG);
    {
        uint8_t *big = (uint8_t *)calloc(TGL_CALLSIG_MAX_PLAIN + 1 + TGL_CALLSIG_OVERHEAD, 1), *pl = (uint8_t *)calloc(TGL_CALLSIG_MAX_PLAIN + 1, 1);
        CHECK(big && pl);
        CHECK(tgl_callsig_seal(&a, pl, TGL_CALLSIG_MAX_PLAIN + 1, big, TGL_CALLSIG_MAX_PLAIN + 1 + TGL_CALLSIG_OVERHEAD, &pn) == TGL_ERR_ARG);
        CHECK(tgl_callsig_seal(&a, pl, TGL_CALLSIG_MAX_PLAIN, big, TGL_CALLSIG_MAX_PLAIN + TGL_CALLSIG_OVERHEAD, &pn) == TGL_OK);
        {
            uint8_t *back = (uint8_t *)malloc(TGL_CALLSIG_MAX_PLAIN);
            CHECK(back && tgl_callsig_open(&b, big, pn, back, TGL_CALLSIG_MAX_PLAIN, &on) == TGL_OK && on == TGL_CALLSIG_MAX_PLAIN);
            free(back);
        }
        free(big); free(pl);
    }
    /* wrong key never opens */
    {
        uint8_t k2[256];
        tgl_callsig c;
        memcpy(k2, KEY, 256); k2[128 + 5] ^= 1;      /* key[x..x+36] feeds the AES key */
        CHECK(tgl_callsig_init(&c, k2, 0) == TGL_OK);
        CHECK(tgl_callsig_seal(&a, payload, 10, pkt, sizeof pkt, &pn) == TGL_OK);
        CHECK(tgl_callsig_open(&c, pkt, pn, plain, sizeof plain, &on) == TGL_ERR_SECURITY);
        /* the key bytes that feed only the msg_key (88+x..) and only the AES schedule are both covered: flip one byte of each of the three regions */
        memcpy(k2, KEY, 256); k2[88 + 128 + 5] ^= 1;
        CHECK(tgl_callsig_init(&c, k2, 0) == TGL_OK);
        CHECK(tgl_callsig_open(&c, pkt, pn, plain, sizeof plain, &on) == TGL_ERR_SECURITY);
        memcpy(k2, KEY, 256); k2[40 + 128 + 5] ^= 1;
        CHECK(tgl_callsig_init(&c, k2, 0) == TGL_OK);
        CHECK(tgl_callsig_open(&c, pkt, pn, plain, sizeof plain, &on) == TGL_ERR_SECURITY);
    }
}

static void test_tamper_and_replay(void)
{
    tgl_callsig a, b;
    uint8_t pkt[40][100], plain[100];
    size_t pl[40], on, i;
    uint8_t bad[100];
    CHECK(tgl_callsig_init(&a, KEY, 1) == TGL_OK && tgl_callsig_init(&b, KEY, 0) == TGL_OK);
    for (i = 0; i < 40; i++) CHECK(tgl_callsig_seal(&a, (const uint8_t *)"0123456789abcdef", 16, pkt[i], 100, &pl[i]) == TGL_OK);
    /* every single-bit flip of the first packet is rejected, and does not consume the sequence number */
    for (i = 0; i < pl[0] * 8; i++) {
        memcpy(bad, pkt[0], pl[0]);
        bad[i / 8] ^= (uint8_t)(1u << (i % 8));
        CHECK(tgl_callsig_open(&b, bad, pl[0], plain, sizeof plain, &on) == TGL_ERR_SECURITY);
    }
    CHECK(tgl_callsig_open(&b, pkt[0], 20, plain, sizeof plain, &on) == TGL_ERR_PROTO);     /* too short */
    CHECK(tgl_callsig_open(&b, pkt[0], 0, plain, sizeof plain, &on) == TGL_ERR_PROTO);
    CHECK(tgl_callsig_open(&b, pkt[0], pl[0] - 1, plain, sizeof plain, &on) == TGL_ERR_SECURITY);   /* truncated */
    CHECK(tgl_callsig_open(&b, pkt[0], pl[0], plain, 15, &on) == TGL_ERR_ARG);                      /* output too small */
    CHECK(tgl_callsig_open(&b, pkt[0], pl[0], plain, sizeof plain, &on) == TGL_OK);
    CHECK(tgl_callsig_open(&b, pkt[0], pl[0], plain, sizeof plain, &on) == TGL_ERR_REPLAY);        /* duplicate */
    /* out of order inside the window */
    CHECK(tgl_callsig_open(&b, pkt[5], pl[5], plain, sizeof plain, &on) == TGL_OK);
    CHECK(tgl_callsig_open(&b, pkt[3], pl[3], plain, sizeof plain, &on) == TGL_OK);
    CHECK(tgl_callsig_open(&b, pkt[3], pl[3], plain, sizeof plain, &on) == TGL_ERR_REPLAY);
    CHECK(tgl_callsig_open(&b, pkt[5], pl[5], plain, sizeof plain, &on) == TGL_ERR_REPLAY);
    /* a jump of more than 64 makes the old ones too old; they are refused even if never seen */
    {
        tgl_callsig c, d;
        uint8_t p2[100];
        size_t n2, k;
        CHECK(tgl_callsig_init(&c, KEY, 1) == TGL_OK && tgl_callsig_init(&d, KEY, 0) == TGL_OK);
        c.counter = 99;
        CHECK(tgl_callsig_seal(&c, (const uint8_t *)"x", 1, p2, sizeof p2, &n2) == TGL_OK);      /* seq 100 */
        CHECK(tgl_callsig_open(&d, p2, n2, plain, sizeof plain, &on) == TGL_OK);
        CHECK(tgl_callsig_open(&b, pkt[1], pl[1], plain, sizeof plain, &on) == TGL_OK);          /* control: b still accepts seq 2 */
        for (k = 0; k < 30; k++) {                                                              /* seqs 1..30 on d: all older than 100 - 64 */
            tgl_callsig e;
            CHECK(tgl_callsig_init(&e, KEY, 1) == TGL_OK);
            e.counter = (uint32_t)k;
            CHECK(tgl_callsig_seal(&e, (const uint8_t *)"y", 1, p2, sizeof p2, &n2) == TGL_OK);
            if (k + 1 + 64 <= 100) CHECK(tgl_callsig_open(&d, p2, n2, plain, sizeof plain, &on) == TGL_ERR_REPLAY);
        }
        {
            tgl_callsig e;
            CHECK(tgl_callsig_init(&e, KEY, 1) == TGL_OK);
            e.counter = 36;                                                                       /* seq 37: 37 + 64 = 101 > 100: still inside */
            CHECK(tgl_callsig_seal(&e, (const uint8_t *)"z", 1, p2, sizeof p2, &n2) == TGL_OK);
            CHECK(tgl_callsig_open(&d, p2, n2, plain, sizeof plain, &on) == TGL_OK);
            e.counter = 35;                                                                       /* seq 36: 36 + 64 = 100 <= 100: too old */
            CHECK(tgl_callsig_seal(&e, (const uint8_t *)"z", 1, p2, sizeof p2, &n2) == TGL_OK);
            CHECK(tgl_callsig_open(&d, p2, n2, plain, sizeof plain, &on) == TGL_ERR_REPLAY);
        }
    }
    /* a long run of in-order packets never fills the bookkeeping */
    {
        tgl_callsig c, d;
        uint8_t p2[64];
        size_t n2, k;
        CHECK(tgl_callsig_init(&c, KEY, 0) == TGL_OK && tgl_callsig_init(&d, KEY, 1) == TGL_OK);
        for (k = 0; k < 1000; k++) {
            CHECK(tgl_callsig_seal(&c, (const uint8_t *)"abc", 3, p2, sizeof p2, &n2) == TGL_OK);
            CHECK(tgl_callsig_open(&d, p2, n2, plain, sizeof plain, &on) == TGL_OK);
            CHECK(d.nseen <= TGL_CALLSIG_WINDOW + 1);
        }
    }
    tgl_callsig_wipe(&a); tgl_callsig_wipe(&b);
}

/* ---- messages ---- */
static void build_str(const tgl_sig_msg *m, char *out, size_t cap)
{
    size_t n;
    CHECK(tgl_sig_build(m, (uint8_t *)out, cap, &n) == TGL_OK);
    CHECK(strlen(out) == n);
}

static void test_messages(void)
{
    char buf[2048];
    tgl_sig_msg m, p;
    size_t n;

    tgl_sig_init(&m, TGL_SIG_INITIAL_SETUP);
    strcpy(m.ufrag, "aB3x"); strcpy(m.pwd, "pw/+0123456789abcdefgh"); m.renomination = 1; m.nfp = 1;
    strcpy(m.fp[0].hash, "sha-256"); strcpy(m.fp[0].setup, "actpass"); strcpy(m.fp[0].fingerprint, "AB:CD:EF");
    build_str(&m, buf, sizeof buf);
    CHECK(strcmp(buf, "{\"@type\": \"InitialSetup\", \"fingerprints\": [{\"fingerprint\": \"AB:CD:EF\", \"hash\": \"sha-256\", \"setup\": \"actpass\"}], "
                      "\"pwd\": \"pw/+0123456789abcdefgh\", \"renomination\": true, \"ufrag\": \"aB3x\"}") == 0);
    CHECK(tgl_sig_parse((uint8_t *)buf, strlen(buf), &p) == TGL_OK && p.type == TGL_SIG_INITIAL_SETUP);
    CHECK(strcmp(p.ufrag, "aB3x") == 0 && strcmp(p.pwd, m.pwd) == 0 && p.renomination == 1 && p.nfp == 1);
    CHECK(strcmp(p.fp[0].hash, "sha-256") == 0 && strcmp(p.fp[0].setup, "actpass") == 0 && strcmp(p.fp[0].fingerprint, "AB:CD:EF") == 0);
    tgl_sig_free(&p);

    tgl_sig_init(&m, TGL_SIG_CANDIDATES);
    strcpy(m.cand[0], "candidate:1 1 udp 2122260223 192.168.1.2 51234 typ host generation 0");
    strcpy(m.cand[1], "a \"quoted\" \\ line\n\tend");
    m.ncand = 2;
    build_str(&m, buf, sizeof buf);
    CHECK(strcmp(buf, "{\"@type\": \"Candidates\", \"candidates\": [{\"sdpString\": \"candidate:1 1 udp 2122260223 192.168.1.2 51234 typ host generation 0\"}, "
                      "{\"sdpString\": \"a \\\"quoted\\\" \\\\ line\\n\\tend\"}]}") == 0);
    CHECK(tgl_sig_parse((uint8_t *)buf, strlen(buf), &p) == TGL_OK && p.type == TGL_SIG_CANDIDATES && p.ncand == 2);
    CHECK(strcmp(p.cand[0], m.cand[0]) == 0 && strcmp(p.cand[1], m.cand[1]) == 0);
    tgl_sig_free(&p);

    tgl_sig_init(&m, TGL_SIG_MEDIA_STATE);
    m.muted = 1; m.video_state = TGL_SIG_VIDEO_ACTIVE; m.video_rotation = 90;
    build_str(&m, buf, sizeof buf);
    CHECK(strcmp(buf, "{\"@type\": \"MediaState\", \"lowBattery\": false, \"muted\": true, \"screencastState\": \"inactive\", "
                      "\"videoRotation\": 90, \"videoState\": \"active\"}") == 0);
    CHECK(tgl_sig_parse((uint8_t *)buf, strlen(buf), &p) == TGL_OK && p.muted == 1 && p.video_state == TGL_SIG_VIDEO_ACTIVE && p.video_rotation == 90 && !p.low_battery);
    tgl_sig_free(&p);
    /* what an official client may send: fields missing, unknown video state, odd rotation, extra keys */
    {
        const char *j = "{\"@type\":\"MediaState\",\"videoState\":\"bogus\",\"videoRotation\":45,\"extra\":{\"a\":[1,2,{}]}}";
        CHECK(tgl_sig_parse((const uint8_t *)j, strlen(j), &p) == TGL_OK && !p.muted && p.video_state == 0 && p.video_rotation == 0);
        tgl_sig_free(&p);
        j = "{\"@type\":\"MediaState\",\"muted\":\"yes\"}";
        CHECK(tgl_sig_parse((const uint8_t *)j, strlen(j), &p) == TGL_ERR_PROTO && p.type == TGL_SIG_NONE);
    }

    tgl_sig_init(&m, TGL_SIG_NEGOTIATE);
    m.exchange_id = 4000000001u;
    m.contents = strdup("[{\"ssrc\": \"123\", \"type\": \"audio\"}]");
    build_str(&m, buf, sizeof buf);
    CHECK(strcmp(buf, "{\"@type\": \"NegotiateChannels\", \"contents\": [{\"ssrc\": \"123\", \"type\": \"audio\"}], \"exchangeId\": \"4000000001\"}") == 0);
    CHECK(tgl_sig_parse((uint8_t *)buf, strlen(buf), &p) == TGL_OK && p.type == TGL_SIG_NEGOTIATE && p.exchange_id == 4000000001u);
    CHECK(p.contents && strcmp(p.contents, "[{\"ssrc\": \"123\", \"type\": \"audio\"}]") == 0 && p.contents_n == strlen(p.contents));
    tgl_sig_free(&p);
    tgl_sig_free(&m);
    {   /* exchangeId as a number, no contents; contents that is not an array */
        const char *j = "{\"@type\":\"NegotiateChannels\",\"exchangeId\":17}";
        CHECK(tgl_sig_parse((const uint8_t *)j, strlen(j), &p) == TGL_OK && p.exchange_id == 17 && p.contents == NULL);
        tgl_sig_free(&p);
        j = "{\"@type\":\"NegotiateChannels\",\"exchangeId\":17,\"contents\":{}}";
        CHECK(tgl_sig_parse((const uint8_t *)j, strlen(j), &p) == TGL_ERR_PROTO);
        tgl_sig_init(&m, TGL_SIG_NEGOTIATE);
        m.contents = strdup("{\"not\": \"an array\"}");
        CHECK(tgl_sig_build(&m, (uint8_t *)buf, sizeof buf, &n) == TGL_ERR_ARG);
        tgl_sig_free(&m);
    }

    /* malformed input */
    {
        static const char *const bad[] = {
            "", "[]", "{", "{\"@type\":1}", "{\"@type\":\"Nope\"}", "{\"ufrag\":\"a\"}", "{\"@type\":\"InitialSetup\"}",
            "{\"@type\":\"InitialSetup\",\"ufrag\":\"a\",\"pwd\":\"b\"}",                                   /* fingerprints missing */
            "{\"@type\":\"InitialSetup\",\"ufrag\":\"a\",\"pwd\":\"b\",\"fingerprints\":[1]}",
            "{\"@type\":\"InitialSetup\",\"ufrag\":\"a\",\"pwd\":\"b\",\"fingerprints\":[{\"hash\":\"x\"}]}",
            "{\"@type\":\"Candidates\"}", "{\"@type\":\"Candidates\",\"candidates\":[{}]}", "{\"@type\":\"Candidates\",\"candidates\":{}}",
            "{\"@type\":\"MediaState\"} trailing", "{\"@type\":\"MediaState\",}", "{\"@type\":\"MediaState\",\"muted\":tru}",
            "{\"@type\":\"MediaState\",\"x\":\"\\q\"}", "{\"@type\":\"MediaState\",\"x\":\"\\u12\"}"
        };
        size_t i;
        for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
            CHECK(tgl_sig_parse((const uint8_t *)bad[i], strlen(bad[i]), &p) == TGL_ERR_PROTO);
            CHECK(p.type == TGL_SIG_NONE && p.contents == NULL);
        }
        {   /* nesting deeper than the limit */
            char *deep = (char *)malloc(400);
            size_t k;
            CHECK(deep);
            strcpy(deep, "{\"@type\":\"MediaState\",\"x\":");
            for (k = 0; k < 100; k++) strcat(deep, "[");
            for (k = 0; k < 100; k++) strcat(deep, "]");
            strcat(deep, "}");
            CHECK(tgl_sig_parse((uint8_t *)deep, strlen(deep), &p) == TGL_ERR_PROTO);
            free(deep);
        }
    }
    /* unicode escapes and surrogate pairs decode to UTF-8; long values are refused, not truncated */
    {
        const char *j = "{\"@type\":\"Candidates\",\"candidates\":[{\"sdpString\":\"\\u00e9\\ud83d\\ude00\\/\"}]}";
        CHECK(tgl_sig_parse((const uint8_t *)j, strlen(j), &p) == TGL_OK && strcmp(p.cand[0], "\xc3\xa9\xf0\x9f\x98\x80/") == 0);
        tgl_sig_free(&p);
        {
            char *lng = (char *)calloc(1000, 1);
            CHECK(lng);
            strcpy(lng, "{\"@type\":\"Candidates\",\"candidates\":[{\"sdpString\":\"");
            memset(lng + strlen(lng), 'a', TGL_SIG_CAND_LEN);
            strcpy(lng + strlen(lng), "\"}]}");
            CHECK(tgl_sig_parse((uint8_t *)lng, strlen(lng), &p) == TGL_ERR_PROTO);
            free(lng);
        }
    }
    /* more candidates than we keep: the first ones survive */
    {
        char *j = (char *)malloc(4000);
        int i;
        CHECK(j);
        strcpy(j, "{\"@type\":\"Candidates\",\"candidates\":[");
        for (i = 0; i < 12; i++) sprintf(j + strlen(j), "%s{\"sdpString\":\"c%d\"}", i ? "," : "", i);
        strcat(j, "]}");
        CHECK(tgl_sig_parse((uint8_t *)j, strlen(j), &p) == TGL_OK && p.ncand == TGL_SIG_MAX_CAND && strcmp(p.cand[7], "c7") == 0);
        free(j);
    }
    /* output too small */
    tgl_sig_init(&m, TGL_SIG_MEDIA_STATE);
    CHECK(tgl_sig_build(&m, (uint8_t *)buf, 20, &n) == TGL_ERR_ARG);
}

/* deterministic mutation fuzz: nothing may crash, leak (ASAN) or read out of bounds */
static void test_fuzz(void)
{
    static const char *const seeds[] = {
        "{\"@type\": \"InitialSetup\", \"fingerprints\": [{\"fingerprint\": \"AB:CD\", \"hash\": \"sha-256\", \"setup\": \"passive\"}], \"pwd\": \"p\", \"renomination\": false, \"ufrag\": \"u\"}",
        "{\"@type\": \"NegotiateChannels\", \"contents\": [{\"payloadTypes\": [{\"id\": 111, \"name\": \"opus\"}], \"ssrc\": \"1\", \"type\": \"audio\"}], \"exchangeId\": \"9\"}",
        "{\"@type\": \"Candidates\", \"candidates\": [{\"sdpString\": \"candidate:1 1 udp 1 1.2.3.4 5 typ host\"}]}",
        "{\"@type\": \"MediaState\", \"lowBattery\": false, \"muted\": true, \"screencastState\": \"inactive\", \"videoRotation\": 0, \"videoState\": \"inactive\"}"
    };
    uint32_t r = 12345;
    int it, ok = 0;
    for (it = 0; it < 40000; it++) {
        char b[400];
        size_t n, k, flips;
        tgl_sig_msg m;
        const char *s = seeds[it & 3];
        n = strlen(s);
        memcpy(b, s, n);
        r = r * 1664525u + 1013904223u;
        flips = 1 + (r >> 28) % 4;
        for (k = 0; k < flips; k++) {
            r = r * 1664525u + 1013904223u;
            b[(r >> 8) % n] = (char)(r >> 3);
        }
        r = r * 1664525u + 1013904223u;
        if ((r >> 16) % 5 == 0) n = (r >> 4) % n;
        if (tgl_sig_parse((uint8_t *)b, n, &m) == TGL_OK) { ok++; tgl_sig_free(&m); }
    }
    CHECK(ok > 100);       /* the harness really exercises the accepting paths too */
}

int main(void)
{
    make_key();
    test_vectors();
    test_roundtrip();
    test_tamper_and_replay();
    test_messages();
    test_fuzz();
    printf("callsig: all tests passed\n");
    return 0;
}
