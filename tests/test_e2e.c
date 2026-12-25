/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* core/tgl_e2e.c and tgl_e2e_store.c: the envelope as the specification writes it, both roles against each other, the
 * sequence rules, re-keying, limits, hostile input (truncated, flipped, huge counts, random) and the sealed file.
 * The interplay with the server is in test_e2e.py. */
#include "tgl_e2e.h"
#include "tgl_e2e_store.h"
#include "tgl_crypto.h"
#include "tgl_tl.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void check_fail(int line, const char *expr)
{
    fprintf(stderr, "FAIL test_e2e.c:%d: %s\n", line, expr);
    exit(1);
}
#define CHECK(c) do { if (!(c)) check_fail(__LINE__, #c); } while (0)

#define CID 77
static int64_t NOW = 1700000000;

typedef struct { tgl_e2e *a, *b; } pair;       /* a started the chat */

static tgl_e2e_chat *C(tgl_e2e *e) { tgl_e2e_chat *c = tgl_e2e_find(e, CID); CHECK(c != NULL); return c; }

static void rnd(void *p, size_t n) { CHECK(tgl_random(p, n) == TGL_OK); }
static unsigned rndn(unsigned n) { uint32_t v; rnd(&v, sizeof v); return v % n; }

/* Hands the head of from's queue to `to`. 0: nothing queued. */
static int pass(tgl_e2e *from, tgl_e2e *to, int lose)
{
    const tgl_e2e_item *it = tgl_e2e_next_out(C(from));
    uint8_t *d;
    uint32_t n;
    int64_t rid;
    int fresh = 0;
    if (!it)
        return 0;
    n = it->n; rid = it->rid;
    d = malloc(n);
    CHECK(d != NULL);
    memcpy(d, it->p, n);
    tgl_e2e_sent(from, C(from), rid, (int32_t)NOW);
    if (!lose)
        CHECK(tgl_e2e_receive(to, C(to), d, n, (int32_t)NOW, NOW, &fresh) == TGL_OK);
    free(d);
    return 1;
}

static void answer(tgl_e2e *e)
{
    uint8_t r[256];
    rnd(r, sizeof r);
    if (tgl_e2e_wants_dh(C(e), NOW) == TGL_E2E_DH_ANSWER)
        CHECK(tgl_e2e_rekey_answer(e, C(e), r, sizeof r, NOW) == TGL_OK);
}

static void settle(pair *p)
{
    int moved = 1, rounds = 0;
    while (moved && rounds++ < 1000) {
        moved = 0;
        if (C(p->a)->state == TGL_E2E_READY) answer(p->a);
        if (C(p->b)->state == TGL_E2E_READY) answer(p->b);
        moved |= pass(p->a, p->b, 0);
        moved |= pass(p->b, p->a, 0);
    }
    CHECK(rounds < 1000);
}

static pair make_pair(void)
{
    pair p;
    uint8_t x[256], gx[256], r[256];
    tgl_e2e_chat *a, *b;
    p.a = tgl_e2e_new(); p.b = tgl_e2e_new();
    CHECK(p.a && p.b);
    rnd(r, sizeof r);
    CHECK(tgl_e2e_dh_make(tgl_known_prime, 3, r, sizeof r, x, gx) == TGL_OK);
    a = tgl_e2e_add_waiting(p.a, CID, 1, 200, (int32_t)NOW, tgl_known_prime, 3, x);
    b = tgl_e2e_add_requested(p.b, CID, 1, 100, (int32_t)NOW, gx, 256);
    CHECK(a && b && b->state == TGL_E2E_REQUESTED);
    CHECK(tgl_e2e_next_out(b) == NULL);
    CHECK(tgl_e2e_accept(p.b, b, tgl_known_prime, 3, r, sizeof r, NOW) == TGL_OK);
    CHECK(b->state == TGL_E2E_ACCEPTING);
    CHECK(tgl_e2e_confirm(p.a, a, b->my_g, 256, b->key_fp, NOW) == TGL_OK);
    CHECK(tgl_e2e_accepted(p.b, b, NOW) == TGL_OK);
    CHECK(a->state == TGL_E2E_READY && b->state == TGL_E2E_READY);
    CHECK(memcmp(a->key, b->key, 256) == 0 && a->key_fp == b->key_fp && memcmp(a->vis, b->vis, 36) == 0);
    return p;
}

static void free_pair(pair *p) { tgl_e2e_free(p->a); tgl_e2e_free(p->b); }

static int64_t say(tgl_e2e *e, const char *text)
{
    int64_t rid = 0;
    CHECK(tgl_e2e_send_text(e, C(e), text, NULL, 0, NOW, &rid) == TGL_OK);
    return rid;
}

static int has(tgl_e2e *e, const char *text)
{
    tgl_e2e_chat *c = C(e);
    uint32_t i;
    for (i = 0; i < c->nmsg; i++)
        if (strcmp(c->msg[i].text, text) == 0)
            return 1;
    return 0;
}

/* ------------------------------------------------------------------ the envelope, read and written by the test itself */

static void sha2(const void *a, size_t an, const void *b, size_t bn, uint8_t out[32])
{
    tgl_slice s[2];
    s[0].p = a; s[0].n = an; s[1].p = b; s[1].n = bn;
    CHECK(tgl_sha256(s, 2, out) == TGL_OK);
}

/* The formulas of the specification, x = 0 for the originator's messages and 8 for the others. */
static void spec_kdf(const uint8_t key[256], const uint8_t mk[16], int x, uint8_t aes[32], uint8_t iv[32])
{
    uint8_t a[32], b[32];
    sha2(mk, 16, key + x, 36, a);
    sha2(key + 40 + x, 36, mk, 16, b);
    memcpy(aes, a, 8); memcpy(aes + 8, b + 8, 16); memcpy(aes + 24, a + 24, 8);
    memcpy(iv, b, 8); memcpy(iv + 8, a + 8, 16); memcpy(iv + 24, b + 24, 8);
}

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static void open_item(const tgl_e2e_chat *sender, const tgl_e2e_item *it)
{
    int x = sender->originator ? 0 : 8;
    uint8_t aes[32], iv[32], large[32], *plain;
    size_t n = it->n - 24, i;
    uint64_t fp = 0;
    uint32_t len;
    CHECK((it->n - 24) % 16 == 0);
    for (i = 0; i < 8; i++)
        fp |= (uint64_t)it->p[i] << (8 * i);
    CHECK(fp == sender->key_fp);
    plain = malloc(n);
    spec_kdf(sender->key, it->p + 8, x, aes, iv);
    CHECK(tgl_aes_ige_decrypt(it->p + 24, plain, n, aes, iv) == TGL_OK);
    sha2(sender->key + 88 + x, 32, plain, n, large);
    CHECK(memcmp(large + 8, it->p + 8, 16) == 0);
    len = le32(plain);
    CHECK(len % 4 == 0 && n - 4 - len >= 12 && n - 4 - len <= 1024);
    CHECK(le32(plain + 4) == 0x1be31789u && plain[8] == 15 && (le32(plain + 24) == 101 || le32(plain + 24) == 73));
    CHECK(le32(plain + 28) == (uint32_t)(2 * it->in_seq + (sender->originator ? 0 : 1)));
    CHECK(le32(plain + 32) == (uint32_t)(2 * it->out_seq + (sender->originator ? 1 : 0)));
    free(plain);
}

/* An authentic message from `sender` with any body and numbers. */
static uint8_t *forge(const tgl_e2e_chat *sender, const void *body, size_t n, int32_t layer, int32_t in_wire, int32_t out_wire,
                      size_t *outn, long len_patch)
{
    int x = sender->originator ? 0 : 8;
    tgl_wbuf w;
    uint8_t zero[1100] = { 0 }, aes[32], iv[32], large[32], *box;
    size_t pad;
    int i;
    tgl_w_init(&w);
    tgl_w_u32(&w, 0);
    tgl_w_u32(&w, 0x1be31789u);
    tgl_w_bytes(&w, zero, 15);
    tgl_w_u32(&w, (uint32_t)layer);
    tgl_w_u32(&w, (uint32_t)in_wire);
    tgl_w_u32(&w, (uint32_t)out_wire);
    tgl_w_raw(&w, body, n);
    CHECK(!w.err);
    {
        uint32_t len = len_patch >= 0 ? (uint32_t)len_patch : (uint32_t)(w.len - 4);
        for (i = 0; i < 4; i++)
            w.data[i] = (uint8_t)(len >> (8 * i));
    }
    pad = 12 + (16 - (w.len + 12) % 16) % 16;
    tgl_w_raw(&w, zero, pad);
    CHECK(!w.err && w.len % 16 == 0);
    box = malloc(24 + w.len);
    sha2(sender->key + 88 + x, 32, w.data, w.len, large);
    memcpy(box + 8, large + 8, 16);
    spec_kdf(sender->key, box + 8, x, aes, iv);
    CHECK(tgl_aes_ige_encrypt(w.data, box + 24, w.len, aes, iv) == TGL_OK);
    for (i = 0; i < 8; i++)
        box[i] = (uint8_t)(sender->key_fp >> (8 * i));
    *outn = 24 + w.len;
    tgl_w_free(&w);
    return box;
}

/* The next message `from` would send, with this body. */
static uint8_t *forge_next(tgl_e2e *from, const void *body, size_t n, size_t *outn)
{
    tgl_e2e_chat *c = C(from);
    return forge(c, body, n, 101, 2 * c->in_next + (c->originator ? 0 : 1), 2 * c->out_next + (c->originator ? 1 : 0), outn, -1);
}

static void feed(tgl_e2e *to, const uint8_t *d, size_t n)
{
    uint8_t *copy = malloc(n ? n : 1);          /* exactly n bytes: the sanitizer sees an overread */
    int fresh = 0;
    CHECK(copy != NULL);
    memcpy(copy, d, n);
    CHECK(tgl_e2e_receive(to, C(to), copy, n, (int32_t)NOW, NOW, &fresh) == TGL_OK);
    free(copy);
}

/* ------------------------------------------------------------------ tests */

static void test_both_roles(void)
{
    pair p = make_pair();
    uint8_t h1[20], h2[32];
    tgl_slice s;
    int64_t r1, rid = 0;
    int i;
    s.p = C(p.a)->key; s.n = 256;
    CHECK(tgl_sha1(&s, 1, h1) == TGL_OK && tgl_sha256(&s, 1, h2) == TGL_OK);
    CHECK(memcmp(C(p.a)->vis, h1, 16) == 0 && memcmp(C(p.a)->vis + 16, h2, 20) == 0);
    for (i = 0; i < 8; i++)
        CHECK((uint8_t)(C(p.a)->key_fp >> (8 * i)) == h1[12 + i]);
    open_item(C(p.a), tgl_e2e_next_out(C(p.a)));        /* NotifyLayer of each side */
    open_item(C(p.b), tgl_e2e_next_out(C(p.b)));
    settle(&p);
    CHECK(C(p.a)->peer_layer == 101 && C(p.b)->peer_layer == 101);
    r1 = say(p.a, "from the originator");
    open_item(C(p.a), tgl_e2e_next_out(C(p.a)));
    CHECK(tgl_e2e_send_text(p.b, C(p.b), "a reply", NULL, r1, NOW, &rid) == TGL_OK);
    open_item(C(p.b), tgl_e2e_next_out(C(p.b)));
    settle(&p);
    CHECK(has(p.b, "from the originator") && has(p.a, "a reply"));
    CHECK(tgl_e2e_msg_find(C(p.a), rid)->reply_to == r1);
    CHECK(tgl_e2e_msg_find(C(p.a), r1)->sent);
    CHECK(tgl_e2e_send_text(p.a, C(p.a), "", NULL, 0, NOW, &rid) == TGL_ERR_ARG);
    {
        char big[4200];
        memset(big, 'x', sizeof big);
        big[4097] = 0;
        CHECK(tgl_e2e_send_text(p.a, C(p.a), big, NULL, 0, NOW, &rid) == TGL_ERR_ARG);
        big[4096] = 0;
        CHECK(tgl_e2e_send_text(p.a, C(p.a), big, NULL, 0, NOW, &rid) == TGL_OK);
    }
    settle(&p);
    free_pair(&p);
}

/* A message of the originator never opens as one of the other side: the reflection of one's own message is refused. */
static void test_mirror(void)
{
    pair p = make_pair();
    const tgl_e2e_item *it;
    settle(&p);
    say(p.a, "mine");
    it = tgl_e2e_next_out(C(p.a));
    feed(p.a, it->p, it->n);
    CHECK(C(p.a)->state == TGL_E2E_READY && p.a->stat[TGL_E2E_STAT_BAD_MSG_KEY] == 1 && C(p.a)->nmsg == 1);
    free_pair(&p);
}

static void test_damage(void)
{
    pair p = make_pair();
    const tgl_e2e_item *it;
    uint8_t *d;
    size_t n, i;
    int32_t before;
    settle(&p);
    say(p.a, "intact");
    it = tgl_e2e_next_out(C(p.a));
    n = it->n;
    d = malloc(n);
    memcpy(d, it->p, n);
    before = C(p.b)->in_next;
    for (i = 0; i < n; i++)
        feed(p.b, d, i);
    for (i = 0; i < n; i++) {
        d[i] ^= (uint8_t)(1 << (i % 8));
        feed(p.b, d, n);
        d[i] ^= (uint8_t)(1 << (i % 8));
    }
    CHECK(C(p.b)->state == TGL_E2E_READY && C(p.b)->in_next == before && !has(p.b, "intact"));
    CHECK(p.b->stat[TGL_E2E_STAT_BAD_LENGTH] && p.b->stat[TGL_E2E_STAT_UNKNOWN_KEY] && p.b->stat[TGL_E2E_STAT_BAD_MSG_KEY]);
    feed(p.b, d, n);
    CHECK(has(p.b, "intact"));
    free(d);
    {   /* too large for the cap */
        uint8_t *big = calloc(1, TGL_E2E_MAX_DATA + 40);
        feed(p.b, big, 24 + ((TGL_E2E_MAX_DATA / 16) + 1) * 16);
        free(big);
    }
    free_pair(&p);
}

static tgl_e2e *clone(const tgl_e2e *e)
{
    uint8_t *b;
    size_t n;
    tgl_e2e *c;
    CHECK(tgl_e2e_export(e, &b, &n) == TGL_OK);
    c = tgl_e2e_import(b, n);
    CHECK(c != NULL);
    free(b);
    return c;
}

/* A body of every shape the decoder knows. */
static size_t sample(int kind, uint8_t *out)
{
    tgl_wbuf w;
    size_t n;
    static const uint32_t act[] = { 0xa1733aecu, 0x0c4f40beu, 0x65614304u, 0x8ac1f475u, 0x6719e45cu, 0x511110b0u, 0xf3048883u,
                                    0xccb27641u, 0xf3c9611bu, 0x6fe1735bu, 0xdd05ec6bu, 0xec2e0b9bu, 0xa82fdd63u };
    uint8_t g[256];
    memset(g, 0x55, sizeof g);
    tgl_w_init(&w);
    if (kind < 13) {
        tgl_w_u32(&w, kind & 1 ? 0x73164160u : 0xaa48327du);
        tgl_w_u64(&w, 5);
        if (!(kind & 1))
            tgl_w_bytes(&w, g, 16);
        tgl_w_u32(&w, act[kind]);
        if (kind == 0 || kind == 6)
            tgl_w_u32(&w, 101);
        if (kind >= 1 && kind <= 3) {
            tgl_w_u32(&w, 0x1cb5c415u); tgl_w_u32(&w, 2); tgl_w_u64(&w, 1); tgl_w_u64(&w, 2);
        }
        if (kind == 5) { tgl_w_u32(&w, 0); tgl_w_u32(&w, 0); }
        if (kind == 7) tgl_w_u32(&w, 0x16bf744eu);
        if (kind >= 8 && kind <= 11) tgl_w_u64(&w, 9);
        if (kind == 8 || kind == 9) tgl_w_bytes(&w, g, 256);
        if (kind == 9 || kind == 11) tgl_w_u64(&w, 3);
    } else {
        tgl_w_u32(&w, 0x91cc4674u);
        tgl_w_u32(&w, 1u << 9 | 1u << 7 | 1u << 11 | 1u << 3);
        tgl_w_u64(&w, 100 + (uint64_t)kind);
        tgl_w_u32(&w, 5);
        tgl_w_str(&w, "text with entities");
        if (kind == 13) {                        /* document of layer 143, every attribute */
            tgl_w_u32(&w, 0x6abd9782u);
            tgl_w_str(&w, "th"); tgl_w_u32(&w, 1); tgl_w_u32(&w, 1); tgl_w_str(&w, "a/b"); tgl_w_u64(&w, 9);
            tgl_w_str(&w, "k"); tgl_w_str(&w, "i");
            tgl_w_u32(&w, 0x1cb5c415u); tgl_w_u32(&w, 4);
            tgl_w_u32(&w, 0x3a556302u); tgl_w_str(&w, "alt"); tgl_w_u32(&w, 0x861cc8a0u); tgl_w_str(&w, "set");
            tgl_w_u32(&w, 0x9852f9c6u); tgl_w_u32(&w, 7); tgl_w_u32(&w, 1); tgl_w_str(&w, "t"); tgl_w_str(&w, "p"); tgl_w_str(&w, "w");
            tgl_w_u32(&w, 0x0ef02ce6u); tgl_w_u32(&w, 0); tgl_w_u32(&w, 1); tgl_w_u32(&w, 1); tgl_w_u32(&w, 1);
            tgl_w_u32(&w, 0x15590068u); tgl_w_str(&w, "name");
            tgl_w_str(&w, "caption");
        } else {                                 /* external document with a photo size */
            tgl_w_u32(&w, 0xfa95b0ddu);
            tgl_w_u64(&w, 1); tgl_w_u64(&w, 2); tgl_w_u32(&w, 3); tgl_w_str(&w, "a/b"); tgl_w_u32(&w, 4);
            tgl_w_u32(&w, 0x77bfb61bu); tgl_w_str(&w, "s"); tgl_w_u32(&w, 0x53d69076u); tgl_w_u32(&w, 2);
            tgl_w_u64(&w, 1); tgl_w_u32(&w, 1); tgl_w_u64(&w, 1); tgl_w_u32(&w, 1); tgl_w_u32(&w, 1); tgl_w_u32(&w, 1);
            tgl_w_u32(&w, 2);
            tgl_w_u32(&w, 0x1cb5c415u); tgl_w_u32(&w, 0);
        }
        tgl_w_u32(&w, 0x1cb5c415u); tgl_w_u32(&w, 3);
        tgl_w_u32(&w, 0xbd610bc9u); tgl_w_u32(&w, 0); tgl_w_u32(&w, 4);
        tgl_w_u32(&w, 0x76a6d327u); tgl_w_u32(&w, 5); tgl_w_u32(&w, 4); tgl_w_str(&w, "https://example.org");
        tgl_w_u32(&w, 0x73924be0u); tgl_w_u32(&w, 0xfffffff0u); tgl_w_u32(&w, 0x7fffffffu); tgl_w_str(&w, "c");
        tgl_w_str(&w, "bot");
        tgl_w_u64(&w, 4);
    }
    CHECK(!w.err);
    n = w.len;
    memcpy(out, w.data, n);
    tgl_w_free(&w);
    return n;
}

#define SAMPLES 15

/* Authentic messages with hostile contents: every truncation, huge numbers in every place, random damage. */
static void test_hostile_inner(void)
{
    pair p = make_pair();
    uint8_t body[2048], m[2048], *d;
    size_t n, dn, i;
    int k, round;
    tgl_e2e *base;
    settle(&p);
    say(p.b, "something of ours");
    settle(&p);
    base = clone(p.b);
    for (k = 0; k < SAMPLES; k++) {
        n = sample(k, body);
        for (i = 0; i <= n; i += 4) {
            tgl_e2e *t = clone(base);
            d = forge_next(p.a, body, i, &dn);
            feed(t, d, dn);
            free(d);
            tgl_e2e_free(t);
        }
        for (i = 0; i + 4 <= n; i += 4) {
            tgl_e2e *t = clone(base);
            memcpy(m, body, n);
            memset(m + i, 0xff, 4);
            d = forge_next(p.a, m, n, &dn);
            feed(t, d, dn);
            free(d);
            tgl_e2e_free(t);
        }
        for (round = 0; round < 150; round++) {
            tgl_e2e *t = clone(base);
            unsigned j, hits = 1 + rndn(6);
            memcpy(m, body, n);
            for (j = 0; j < hits; j++)
                m[rndn((unsigned)n)] ^= (uint8_t)(1 + rndn(255));
            d = forge_next(p.a, m, n, &dn);
            feed(t, d, dn);
            free(d);
            tgl_e2e_free(t);
        }
    }
    {   /* inner length: beyond the buffer, not a multiple of 4, padding outside 12..1024 */
        static const long len[] = { 0x7ffffffc, 0xfffffffc, 0, 3, 4, 100000 };
        for (i = 0; i < sizeof len / sizeof *len; i++) {
            tgl_e2e *t = clone(base);
            n = sample(13, body);
            d = forge(C(p.a), body, n, 101, 2 * C(p.a)->in_next, 2 * C(p.a)->out_next + 1, &dn, len[i]);
            feed(t, d, dn);
            CHECK(C(t)->in_next == C(base)->in_next);
            free(d);
            tgl_e2e_free(t);
        }
    }
    {   /* numbers: parity, negative, acknowledged never sent */
        struct { int32_t in, out; int end; } bad[] = {
            { 1, 3, TGL_E2E_END_PARITY }, { 0, 2, TGL_E2E_END_PARITY }, { -2, 3, TGL_E2E_END_PARITY },
            { 0, -1, TGL_E2E_END_PARITY }, { 2000000000, 0x7ffffff1, TGL_E2E_END_IN_SEQ },
        };
        for (i = 0; i < sizeof bad / sizeof *bad; i++) {
            tgl_e2e *t = clone(base);
            n = sample(12, body);
            d = forge(C(p.a), body, n, 101, bad[i].in, bad[i].out, &dn, -1);
            feed(t, d, dn);
            CHECK(C(t)->state == TGL_E2E_ENDED && C(t)->end == bad[i].end && C(t)->discard_pending);
            CHECK(C(t)->key_fp == 0 && C(t)->nsq == 0 && C(t)->nlog == 0);
            free(d);
            tgl_e2e_free(t);
        }
        {   /* the first messages may come in a wrapper of layer 46; only an announced layer below 73 ends the chat */
            tgl_e2e *t = clone(base);
            uint32_t had = C(t)->nmsg;
            uint8_t say[20] = { 0x60, 0x41, 0x16, 0x73, 1, 2, 3, 4, 5, 6, 7, 8, 0x83, 0x88, 0x04, 0xf3, 46, 0, 0, 0 };
            C(t)->peer_layer = 0;
            n = sample(14, body);
            d = forge(C(p.a), body, n, 46, 2 * C(p.a)->in_next, 2 * C(p.a)->out_next + 1, &dn, -1);
            feed(t, d, dn);
            CHECK(C(t)->state == TGL_E2E_READY && C(t)->nmsg == had + 1 && C(t)->peer_layer == 46);
            free(d);
            d = forge(C(p.a), say, sizeof say, 46, 2 * C(p.a)->in_next, 2 * (C(p.a)->out_next + 1) + 1, &dn, -1);
            feed(t, d, dn);
            CHECK(C(t)->state == TGL_E2E_ENDED && C(t)->end == TGL_E2E_END_PEER_OLD);
            free(d);
            tgl_e2e_free(t);
        }
    }
    tgl_e2e_free(base);
    free_pair(&p);
}

static void test_order(void)
{
    pair p = make_pair();
    int i;
    settle(&p);
    /* both sides lose one: the Resend of each is served though it arrives after a hole */
    say(p.a, "a1"); say(p.b, "b1");
    CHECK(pass(p.a, p.b, 1) && pass(p.b, p.a, 1));
    say(p.a, "a2"); say(p.b, "b2");
    settle(&p);
    CHECK(has(p.a, "b1") && has(p.a, "b2") && has(p.b, "a1") && has(p.b, "a2"));
    CHECK(C(p.a)->state == TGL_E2E_READY && C(p.b)->state == TGL_E2E_READY && C(p.a)->nwq == 0 && C(p.a)->gap_top == -1);
    CHECK(strcmp(C(p.b)->msg[C(p.b)->nmsg - 2].text, "b2") == 0 || strcmp(C(p.b)->msg[C(p.b)->nmsg - 1].text, "a2") == 0);
    /* the waiting queue is bounded */
    say(p.a, "lost");
    CHECK(pass(p.a, p.b, 1));
    for (i = 0; i < TGL_E2E_MAX_WAIT + 1; i++) {
        say(p.a, "after");
        CHECK(pass(p.a, p.b, 0));
        if (C(p.b)->state == TGL_E2E_ENDED)
            break;
    }
    CHECK(C(p.b)->state == TGL_E2E_ENDED && C(p.b)->end == TGL_E2E_END_GAP && i == TGL_E2E_MAX_WAIT);
    free_pair(&p);
}

static void start_rekey(tgl_e2e *e)
{
    uint8_t r[256];
    rnd(r, sizeof r);
    CHECK(tgl_e2e_rekey_start(e, C(e), r, sizeof r, NOW) == TGL_OK);
}

static void check_same(pair *p, uint64_t old)
{
    CHECK(C(p->a)->state == TGL_E2E_READY && C(p->b)->state == TGL_E2E_READY);
    CHECK(C(p->a)->key_fp == C(p->b)->key_fp && memcmp(C(p->a)->key, C(p->b)->key, 256) == 0 && C(p->a)->key_fp != old);
    CHECK(C(p->a)->rk == TGL_E2E_RK_NONE && C(p->b)->rk == TGL_E2E_RK_NONE);
    CHECK(!C(p->a)->have_old && !C(p->b)->have_old);
}

static void test_rekey(void)
{
    pair p = make_pair();
    uint8_t vis[36], zero[256] = { 0 };
    uint64_t old;
    int i;
    settle(&p);
    memcpy(vis, C(p.a)->vis, 36);
    CHECK(tgl_e2e_wants_dh(C(p.a), NOW) == TGL_E2E_DH_NONE);
    for (i = 0; C(p.a)->key_uses <= TGL_E2E_REKEY_USES; i++) {
        CHECK(tgl_e2e_wants_dh(C(p.a), NOW) == TGL_E2E_DH_NONE);
        say(i & 1 ? p.a : p.b, "count");
        settle(&p);
    }
    CHECK(tgl_e2e_wants_dh(C(p.a), NOW) == TGL_E2E_DH_START);
    CHECK(tgl_e2e_wants_dh(C(p.a), NOW + TGL_E2E_REKEY_AGE) == TGL_E2E_DH_START);
    old = C(p.a)->key_fp;
    start_rekey(p.a);
    CHECK(tgl_e2e_wants_dh(C(p.a), NOW) == TGL_E2E_DH_NONE);      /* never two at once */
    {
        uint8_t r[256] = { 1 };
        CHECK(tgl_e2e_rekey_start(p.a, C(p.a), r, sizeof r, NOW) == TGL_ERR_ARG);
    }
    settle(&p);
    check_same(&p, old);
    CHECK(memcmp(C(p.a)->old_key, zero, 256) == 0 && memcmp(C(p.a)->vis, vis, 36) == 0);
    CHECK(C(p.a)->key_uses < 10);
    /* after a week, with at least one message */
    CHECK(tgl_e2e_wants_dh(C(p.b), NOW + TGL_E2E_REKEY_AGE - 100) == TGL_E2E_DH_NONE);
    say(p.b, "one"); settle(&p);
    CHECK(tgl_e2e_wants_dh(C(p.b), NOW + TGL_E2E_REKEY_AGE) == TGL_E2E_DH_START);
    /* both start at once, again and again: whichever id is larger, one key comes out */
    for (i = 0; i < 6; i++) {
        old = C(p.a)->key_fp;
        start_rekey(p.a);
        start_rekey(p.b);
        settle(&p);
        check_same(&p, old);
    }
    /* messages queued around the switch still open */
    old = C(p.a)->key_fp;
    start_rekey(p.a);
    say(p.a, "before commit"); say(p.b, "crossing");
    CHECK(pass(p.a, p.b, 0) && pass(p.a, p.b, 0));
    say(p.b, "while accepting");
    settle(&p);
    check_same(&p, old);
    CHECK(has(p.b, "before commit") && has(p.a, "crossing") && has(p.a, "while accepting"));
    /* the commit is lost: the next message under the new key switches, the Resend brings the commit */
    old = C(p.a)->key_fp;
    start_rekey(p.a);
    CHECK(pass(p.a, p.b, 0));
    while (pass(p.b, p.a, 0))
        ;
    answer(p.b);
    while (pass(p.b, p.a, 0))
        ;
    CHECK(C(p.a)->key_fp != old && C(p.b)->rk == TGL_E2E_RK_ACCEPTED);
    CHECK(pass(p.a, p.b, 1));                                     /* the commit */
    say(p.a, "new key");
    settle(&p);
    check_same(&p, old);
    CHECK(has(p.b, "new key"));
    free_pair(&p);
}

static void test_timers_and_deletion(void)
{
    pair p = make_pair();
    int64_t r1, r2;
    settle(&p);
    CHECK(tgl_e2e_set_ttl(p.a, C(p.a), -1, NOW) == TGL_ERR_ARG);
    CHECK(tgl_e2e_set_ttl(p.a, C(p.a), 10, NOW) == TGL_OK);
    r1 = say(p.a, "short lived");
    settle(&p);
    CHECK(C(p.b)->ttl == 10 && tgl_e2e_msg_find(C(p.b), r1)->ttl == 10);
    tgl_e2e_tick(p.b, NOW + 1000);
    CHECK(has(p.b, "short lived"));                               /* not read: not started */
    tgl_e2e_read(p.b, C(p.b), NOW);
    CHECK(tgl_e2e_next_expiry(p.b) == NOW + 10);
    tgl_e2e_tick(p.b, NOW + 9);
    CHECK(has(p.b, "short lived"));
    tgl_e2e_tick(p.b, NOW + 10);
    CHECK(!has(p.b, "short lived"));
    tgl_e2e_peer_read(p.a, C(p.a), (int32_t)NOW, NOW);
    tgl_e2e_tick(p.a, NOW + 10);
    CHECK(!has(p.a, "short lived"));
    /* deleting what the peer may not have */
    CHECK(tgl_e2e_set_ttl(p.a, C(p.a), 0, NOW) == TGL_OK);
    settle(&p);
    r2 = say(p.a, "regret");
    CHECK(tgl_e2e_delete(p.a, C(p.a), &r2, 1, NOW) == TGL_OK);
    CHECK(!has(p.a, "regret"));
    settle(&p);
    CHECK(!has(p.b, "regret") && C(p.a)->state == TGL_E2E_READY && C(p.b)->state == TGL_E2E_READY);
    say(p.a, "one"); say(p.b, "two");
    settle(&p);
    CHECK(tgl_e2e_flush(p.a, C(p.a), NOW) == TGL_OK);
    settle(&p);
    CHECK(C(p.a)->nmsg == 0 && C(p.b)->nmsg == 0);
    free_pair(&p);
}

static void test_limits(void)
{
    pair p = make_pair();
    tgl_e2e *e = tgl_e2e_new();
    uint8_t g[256] = { 7 };
    int i;
    int64_t rid;
    for (i = 0; i < TGL_E2E_MAX_REQUESTS; i++)
        CHECK(tgl_e2e_add_requested(e, i + 1, 1, 2, 3, g, 256) != NULL);
    CHECK(tgl_e2e_add_requested(e, 100, 1, 2, 3, g, 256) == NULL);
    CHECK(tgl_e2e_add_requested(e, 100, 1, 2, 3, g, 0) == NULL && tgl_e2e_add_requested(e, 100, 1, 2, 3, g, 257) == NULL);
    for (i = 0; i < TGL_E2E_MAX_CHATS - TGL_E2E_MAX_REQUESTS; i++)
        CHECK(tgl_e2e_add_waiting(e, 1000 + i, 1, 2, 3, tgl_known_prime, 3, g) != NULL);
    CHECK(tgl_e2e_add_waiting(e, 5000, 1, 2, 3, tgl_known_prime, 3, g) == NULL);
    CHECK(tgl_e2e_add_waiting(e, 1000, 1, 2, 3, tgl_known_prime, 3, g) == NULL);       /* the same id twice */
    tgl_e2e_end(e, tgl_e2e_find(e, 1000), TGL_E2E_END_PEER, 0);
    CHECK(tgl_e2e_add_waiting(e, 5000, 1, 2, 3, tgl_known_prime, 3, g) != NULL && !tgl_e2e_find(e, 1000));
    tgl_e2e_free(e);
    settle(&p);
    for (i = 0; i < TGL_E2E_MAX_PENDING; i++)
        say(p.a, "pending");
    CHECK(tgl_e2e_send_text(p.a, C(p.a), "one too many", NULL, 0, NOW, &rid) == TGL_ERR_ARG);
    for (i = 0; i < 400; i++) {
        if (!tgl_e2e_next_out(C(p.a)))
            say(p.a, "more");
        CHECK(pass(p.a, p.b, 0));
    }
    CHECK(C(p.b)->nmsg <= TGL_E2E_MAX_HIST && C(p.a)->nlog <= TGL_E2E_MAX_LOG);
    free_pair(&p);
}

static void test_state(void)
{
    pair p = make_pair();
    uint8_t *b, *b2, *m;
    size_t n, n2, i;
    int round;
    tgl_e2e *t;
    settle(&p);
    say(p.a, "kept text"); settle(&p);
    say(p.b, "lost"); CHECK(pass(p.b, p.a, 1));
    say(p.b, "queued"); CHECK(pass(p.b, p.a, 0));                 /* a waiting entry, a send queue, a log */
    start_rekey(p.a);
    CHECK(C(p.a)->nwq == 1 && C(p.a)->nsq && C(p.a)->nlog);
    p.a->qts = 42; p.a->date = 43; p.a->have_qts = 1;
    CHECK(tgl_e2e_export(p.a, &b, &n) == TGL_OK);
    t = tgl_e2e_import(b, n);
    CHECK(t && t->qts == 42 && t->date == 43 && t->have_qts);
    CHECK(tgl_e2e_export(t, &b2, &n2) == TGL_OK && n2 == n && memcmp(b, b2, n) == 0);
    tgl_e2e_free(t);
    free(b2);
    for (i = 0; i < n; i++) {                                     /* every truncation is refused */
        m = malloc(i ? i : 1);
        memcpy(m, b, i);
        CHECK(tgl_e2e_import(m, i) == NULL);
        free(m);
    }
    m = malloc(n + 4);
    for (i = 0; i + 4 <= n; i += 4) {                             /* huge counts and lengths everywhere */
        memcpy(m, b, n);
        memset(m + i, 0xff, 4);
        tgl_e2e_free(tgl_e2e_import(m, n));
    }
    for (round = 0; round < 3000; round++) {
        memcpy(m, b, n);
        m[rndn((unsigned)n)] ^= (uint8_t)(1 + rndn(255));
        tgl_e2e_free(tgl_e2e_import(m, n));
    }
    memcpy(m, b, n);
    memset(m + n, 0, 4);
    CHECK(tgl_e2e_import(m, n + 4) == NULL);
    free(m);
    free(b);
    free_pair(&p);
}

static void test_store(void)
{
    char dir[] = "/tmp/tgl_e2e_XXXXXX", path[200], tmp[210];
    uint8_t key[32], key2[32], *out;
    const uint8_t plain[] = "the plain state";
    size_t n;
    FILE *f;
    CHECK(mkdtemp(dir) != NULL);
    snprintf(path, sizeof path, "%s/e2e.lgc", dir);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    rnd(key, 32); rnd(key2, 32);
    CHECK(tgl_e2e_store_load(path, key, "ctx", &out, &n) == 0 && tgl_e2e_store_exists(path) == 0);
    CHECK(tgl_e2e_store_save(path, key, "ctx", plain, sizeof plain) == TGL_OK);
    CHECK(tgl_e2e_store_load(path, key, "ctx", &out, &n) == 1 && n == sizeof plain && !memcmp(out, plain, n));
    free(out);
    CHECK(tgl_e2e_store_load(path, key2, "ctx", &out, &n) == TGL_ERR_SECURITY);
    CHECK(tgl_e2e_store_load(path, key, "other account", &out, &n) == TGL_ERR_SECURITY);
    f = fopen(tmp, "w"); CHECK(f); fputs("left over by a crash", f); fclose(f);
    CHECK(tgl_e2e_store_save(path, key, "ctx", plain, 4) == TGL_OK && access(tmp, F_OK) != 0);
    CHECK(tgl_e2e_store_save("/nonexistent/x", key, "ctx", plain, 4) != TGL_OK);
    f = fopen(path, "w"); CHECK(f); fputs("x", f); fclose(f);
    CHECK(tgl_e2e_store_load(path, key, "ctx", &out, &n) == TGL_ERR_SECURITY && tgl_e2e_store_exists(path) == 1);
    tgl_e2e_store_remove(path);
    CHECK(tgl_e2e_store_exists(path) == 0 && rmdir(dir) == 0);
}

int main(void)
{
    test_both_roles();
    test_mirror();
    test_damage();
    test_hostile_inner();
    test_order();
    test_rekey();
    test_timers_and_deletion();
    test_limits();
    test_state();
    test_store();
    printf("e2e: ok\n");
    return 0;
}
