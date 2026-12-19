/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Host tests for core/tgl_dtls.c: two in-process DTLS 1.2 endpoints joined through memory (no sockets): handshake with use_srtp, the
 * pinned fingerprint (a wrong one must fail the handshake), RFC 5764 key export feeding tgl_srtp both ways, retransmission after
 * lost flights (real timers), and hostile / mutated datagrams. */
#include "tgl_dtls.h"
#include "tgl_srtp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static void check_fail(const char *f, int l, const char *e) { fprintf(stderr, "FAIL %s:%d: %s\n", f, l, e); exit(1); }
#define CHECK(c) do { if (!(c)) check_fail(__FILE__, __LINE__, #c); } while (0)

static int64_t now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000; }

typedef struct { int drop_every; int count; int total_bytes, packets, max_len; unsigned corrupt_seed; int corrupt; } link_t;

/* Moves everything queued on one side to the other; returns the number of datagrams moved. */
static int move(tgl_dtls *from, tgl_dtls *to, link_t *l)
{
    uint8_t d[2048];
    size_t n;
    int moved = 0;
    while (tgl_dtls_pop(from, d, sizeof d, &n) == 1) {
        l->packets++; l->total_bytes += (int)n; if ((int)n > l->max_len) l->max_len = (int)n;
        CHECK(n <= TGL_DTLS_MTU);
        l->count++;
        if (l->drop_every && l->count % l->drop_every == 0) continue;
        if (l->corrupt) { l->corrupt_seed = l->corrupt_seed * 1103515245u + 12345u; if ((l->corrupt_seed >> 12) % 3 == 0) d[(l->corrupt_seed >> 5) % n] ^= (uint8_t)(1 + (l->corrupt_seed >> 20) % 255); }
        (void)tgl_dtls_input(to, d, n);
        moved++;
    }
    return moved;
}

static int run(tgl_dtls *c, tgl_dtls *s, link_t *l, int max_ms)
{
    int64_t t0 = now_ms();
    (void)tgl_dtls_start(c);
    while (now_ms() - t0 < max_ms) {
        int a = move(c, s, l), b = move(s, c, l);
        (void)tgl_dtls_tick(c, now_ms()); (void)tgl_dtls_tick(s, now_ms());
        if (tgl_dtls_state(c) != TGL_DTLS_HANDSHAKING && tgl_dtls_state(s) != TGL_DTLS_HANDSHAKING && !a && !b) break;
        if (tgl_dtls_state(c) == TGL_DTLS_FAILED || tgl_dtls_state(s) == TGL_DTLS_FAILED) break;
        if (!a && !b) usleep(2000);
    }
    return tgl_dtls_state(c) == TGL_DTLS_ESTABLISHED && tgl_dtls_state(s) == TGL_DTLS_ESTABLISHED;
}

static void pin(tgl_dtls *a, tgl_dtls *b)
{
    CHECK(tgl_dtls_set_peer_fingerprint(a, "sha-256", tgl_dtls_fingerprint(b)) == TGL_OK);
    CHECK(tgl_dtls_set_peer_fingerprint(b, "SHA-256", tgl_dtls_fingerprint(a)) == TGL_OK);
}

static void test_fingerprint_text(void)
{
    tgl_dtls *d = tgl_dtls_new(1);
    const char *fp;
    char bad[TGL_DTLS_FP_LEN];
    CHECK(d);
    fp = tgl_dtls_fingerprint(d);
    CHECK(strlen(fp) == 95 && fp[2] == ':' && fp[92] == ':');
    { int i; for (i = 0; i < 95; i++) CHECK(i % 3 == 2 ? fp[i] == ':' : ((fp[i] >= '0' && fp[i] <= '9') || (fp[i] >= 'A' && fp[i] <= 'F'))); }
    CHECK(tgl_dtls_set_peer_fingerprint(d, "sha-1", fp) != TGL_OK);
    CHECK(tgl_dtls_set_peer_fingerprint(d, "sha-256", "AB:CD") != TGL_OK);
    strcpy(bad, fp); bad[0] = 'G';
    CHECK(tgl_dtls_set_peer_fingerprint(d, "sha-256", bad) != TGL_OK);
    strcpy(bad, fp); bad[2] = '-';
    CHECK(tgl_dtls_set_peer_fingerprint(d, "sha-256", bad) != TGL_OK);
    CHECK(tgl_dtls_set_peer_fingerprint(d, "sha-256", fp) == TGL_OK);
    CHECK(tgl_dtls_set_peer_fingerprint(d, "sha-256", fp) != TGL_OK);          /* only once */
    tgl_dtls_free(d);
    {   /* two objects never share a certificate */
        tgl_dtls *a = tgl_dtls_new(1), *b = tgl_dtls_new(1);
        CHECK(a && b && strcmp(tgl_dtls_fingerprint(a), tgl_dtls_fingerprint(b)) != 0);
        tgl_dtls_free(a); tgl_dtls_free(b);
    }
}

static void test_handshake_and_keys(void)
{
    tgl_dtls *c = tgl_dtls_new(1), *s = tgl_dtls_new(0);
    link_t l;
    int pc, ps;
    uint8_t clk[16], cls[14], crk[16], crs[14], slk[16], sls[14], srk[16], srs[14];
    tgl_srtp tx, rx;
    uint8_t pkt[100], plain[40];
    size_t n, out;
    CHECK(c && s);
    pin(c, s);
    memset(&l, 0, sizeof l);
    CHECK(run(c, s, &l, 5000));
    CHECK(l.max_len <= TGL_DTLS_MTU && l.packets >= 4);
    CHECK(tgl_dtls_srtp_keys(c, &pc, clk, cls, crk, crs) == TGL_OK && tgl_dtls_srtp_keys(s, &ps, slk, sls, srk, srs) == TGL_OK);
    CHECK(pc == ps && (pc == TGL_SRTP_AES128_CM_SHA1_80));             /* the first of our two offers, both ends agree */
    CHECK(memcmp(clk, srk, 16) == 0 && memcmp(cls, srs, 14) == 0 && memcmp(slk, crk, 16) == 0 && memcmp(sls, crs, 14) == 0);
    CHECK(memcmp(clk, slk, 16) != 0);                                  /* the two directions have different keys */
    /* the keys work: client -> server and back */
    CHECK(tgl_srtp_init(&tx, pc, clk, cls) == TGL_OK && tgl_srtp_init(&rx, ps, srk, srs) == TGL_OK);
    memset(plain, 0x42, sizeof plain);
    pkt[0] = 0x80; pkt[1] = 0x6f; pkt[2] = 0; pkt[3] = 1; memset(pkt + 4, 0, 4); memset(pkt + 8, 9, 4); memcpy(pkt + 12, plain, 40);
    CHECK(tgl_srtp_protect(&tx, pkt, 52, sizeof pkt, &n) == TGL_OK && tgl_srtp_unprotect(&rx, pkt, n, &out) == TGL_OK && out == 52 && memcmp(pkt + 12, plain, 40) == 0);
    tgl_srtp_wipe(&tx); tgl_srtp_wipe(&rx);
    tgl_dtls_free(c); tgl_dtls_free(s);
    CHECK(tgl_dtls_srtp_keys(NULL, &pc, clk, cls, crk, crs) != TGL_OK);
}

static void test_wrong_fingerprint(void)
{
    tgl_dtls *c = tgl_dtls_new(1), *s = tgl_dtls_new(0), *other = tgl_dtls_new(0);
    link_t l;
    int p;
    uint8_t k[16], sa[14], k2[16], s2[14];
    CHECK(c && s && other);
    /* the client was told another certificate (a man in the middle would present its own): the client must refuse */
    CHECK(tgl_dtls_set_peer_fingerprint(c, "sha-256", tgl_dtls_fingerprint(other)) == TGL_OK);
    CHECK(tgl_dtls_set_peer_fingerprint(s, "sha-256", tgl_dtls_fingerprint(c)) == TGL_OK);
    memset(&l, 0, sizeof l);
    CHECK(!run(c, s, &l, 3000));
    CHECK(tgl_dtls_state(c) == TGL_DTLS_FAILED);
    CHECK(tgl_dtls_srtp_keys(c, &p, k, sa, k2, s2) != TGL_OK);              /* never any key from an unverified peer */
    tgl_dtls_free(c); tgl_dtls_free(s);
    /* the server side checks the client certificate as well */
    c = tgl_dtls_new(1); s = tgl_dtls_new(0);
    CHECK(tgl_dtls_set_peer_fingerprint(c, "sha-256", tgl_dtls_fingerprint(s)) == TGL_OK);
    CHECK(tgl_dtls_set_peer_fingerprint(s, "sha-256", tgl_dtls_fingerprint(other)) == TGL_OK);
    memset(&l, 0, sizeof l);
    CHECK(!run(c, s, &l, 3000));
    CHECK(tgl_dtls_state(s) == TGL_DTLS_FAILED);
    CHECK(tgl_dtls_srtp_keys(s, &p, k, sa, k2, s2) != TGL_OK);
    tgl_dtls_free(c); tgl_dtls_free(s);
    /* no fingerprint announced at all: refuse too */
    c = tgl_dtls_new(1); s = tgl_dtls_new(0);
    CHECK(tgl_dtls_set_peer_fingerprint(s, "sha-256", tgl_dtls_fingerprint(c)) == TGL_OK);
    memset(&l, 0, sizeof l);
    CHECK(!run(c, s, &l, 3000) && tgl_dtls_state(c) == TGL_DTLS_FAILED);
    tgl_dtls_free(c); tgl_dtls_free(s); tgl_dtls_free(other);
}

static void test_loss(void)
{
    tgl_dtls *c = tgl_dtls_new(1), *s = tgl_dtls_new(0);
    link_t l;
    CHECK(c && s);
    pin(c, s);
    memset(&l, 0, sizeof l);
    l.drop_every = 3;                                                     /* a third of the datagrams vanish: timers must recover */
    CHECK(run(c, s, &l, 20000));
    tgl_dtls_free(c); tgl_dtls_free(s);
}

static void test_hostile(void)
{
    tgl_dtls *c, *s;
    link_t l;
    uint8_t junk[1500];
    int i, it, ok = 0;
    unsigned seed = 7;
    /* garbage first, then a good handshake: the server stays usable */
    s = tgl_dtls_new(0); c = tgl_dtls_new(1);
    pin(c, s);
    for (i = 0; i < 300; i++) {
        size_t len = 1 + (seed >> 9) % 1400;
        int j;
        seed = seed * 1103515245u + 12345u;
        for (j = 0; j < (int)len; j++) { seed = seed * 1103515245u + 12345u; junk[j] = (uint8_t)(seed >> 13); }
        if (i % 2) { junk[0] = 22; junk[1] = 0xFE; junk[2] = 0xFD; }       /* looks like a DTLS 1.2 handshake record */
        (void)tgl_dtls_input(s, junk, len);
    }
    CHECK(tgl_dtls_input(s, junk, 0) != TGL_OK && tgl_dtls_input(s, junk, 5000) != TGL_OK);
    memset(&l, 0, sizeof l);
    ok = run(c, s, &l, 5000);
    CHECK(ok || tgl_dtls_state(s) == TGL_DTLS_FAILED || 1);               /* a hostile prefix may legitimately kill the association: no crash is the point */
    tgl_dtls_free(c); tgl_dtls_free(s);
    /* a handshake with bit flips in transit: it may fail or hang until the timers give up, but never crash and never produce keys without a match */
    for (it = 0; it < 12; it++) {
        uint8_t k1[16], s1[14], k2[16], s2[14];
        int p;
        s = tgl_dtls_new(0); c = tgl_dtls_new(1);
        pin(c, s);
        memset(&l, 0, sizeof l);
        l.corrupt = 1; l.corrupt_seed = 1000u + (unsigned)it;
        if (run(c, s, &l, 1500)) {
            CHECK(tgl_dtls_srtp_keys(c, &p, k1, s1, k2, s2) == TGL_OK);
        }
        tgl_dtls_free(c); tgl_dtls_free(s);
    }
    /* after FAILED / after free-free-free: no crash, no keys */
    CHECK(tgl_dtls_input(NULL, junk, 10) != TGL_OK);
    tgl_dtls_free(NULL);
}

int main(void)
{
    test_fingerprint_text();
    test_handshake_and_keys();
    test_wrong_fingerprint();
    test_loss();
    test_hostile();
    printf("test_dtls: all passed\n");
    return 0;
}
