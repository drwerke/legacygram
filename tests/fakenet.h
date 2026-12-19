/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Test-only servers for the call network layer, written from the public protocol descriptions (RFC 8489 / 8656 and the reflector
 * framing documented in docs/CALLS.md): a Telegram-style reflector, a TURN server with long-term credentials, a STUN server.
 * They are pure functions over datagrams ("send" is a callback), so the same code runs in the in-memory network of test_ice.c and on
 * real loopback sockets in test_callnet.c. */
#ifndef FAKENET_H
#define FAKENET_H
#include "tgl_stun.h"
#include <stdio.h>
#include <string.h>

typedef void (*fn_send)(void *ctx, const tgl_addr *from, const tgl_addr *to, const uint8_t *p, size_t n);

/* ------------------------------------------------------------ reflector */
typedef struct { uint32_t tag; tgl_addr ep; int used; } frefl_ent;
typedef struct {
    tgl_addr addr; uint8_t tag12[12];
    frefl_ent ent[8];
    fn_send send; void *ctx;
    int hello, forwarded, dropped;
} frefl;

static uint32_t fr_tag(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

static void frefl_learn(frefl *r, uint32_t tag, const tgl_addr *ep)
{
    int i;
    for (i = 0; i < 8; i++) if (r->ent[i].used && r->ent[i].tag == tag) { r->ent[i].ep = *ep; return; }
    for (i = 0; i < 8; i++) if (!r->ent[i].used) { r->ent[i].used = 1; r->ent[i].tag = tag; r->ent[i].ep = *ep; return; }
}

static void frefl_in(frefl *r, const tgl_addr *from, const uint8_t *p, size_t n)
{
    static const uint8_t ff[12] = { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 };
    int i;
    if (n < 16 || memcmp(p, r->tag12, 12) != 0) { r->dropped++; return; }
    if (n >= 28 && memcmp(p + 16, ff, 12) == 0) { frefl_learn(r, fr_tag(p + 12), from); r->hello++; r->send(r->ctx, &r->addr, from, p, n); return; }
    if (n < 24) { r->dropped++; return; }
    frefl_learn(r, fr_tag(p + 16), from);
    for (i = 0; i < 8; i++)
        if (r->ent[i].used && r->ent[i].tag == fr_tag(p + 12)) { r->forwarded++; r->send(r->ctx, &r->addr, &r->ent[i].ep, p, n); return; }
    r->dropped++;
}

/* ----------------------------------------------------------------- TURN */
typedef struct {
    tgl_addr client, relayed; int used;
    tgl_addr perm[8]; int nperm;
} fturn_al;
typedef struct {
    tgl_addr addr; char user[64], pass[64]; const char *realm, *nonce;
    fturn_al al[4];
    fn_send send; void *ctx;
    int n_alloc, n_alloc_ok, n_perm, n_sendind, n_data, n_refresh, n_unauth;
} fturn;

static int fturn_key(const fturn *t, uint8_t key[16]) { return tgl_stun_lt_key(t->user, t->realm, strlen(t->realm), t->pass, key); }

static void fturn_reply(fturn *t, const tgl_addr *to, uint16_t type, const uint8_t txid[12], const tgl_addr *relayed, const tgl_addr *mapped, int err, int auth, int lifetime)
{
    uint8_t buf[600], key[16];
    tgl_stun_w w;
    int n;
    tgl_stun_w_init(&w, buf, sizeof buf, type, txid);
    if (err) { tgl_stun_w_error(&w, err, "no"); if (err == 401 || err == 438) { tgl_stun_w_str(&w, TGL_STUN_A_REALM, t->realm); tgl_stun_w_str(&w, TGL_STUN_A_NONCE, t->nonce); } }
    if (relayed) tgl_stun_w_xaddr(&w, TGL_STUN_A_XOR_RELAYED, relayed);
    if (mapped) tgl_stun_w_xaddr(&w, TGL_STUN_A_XOR_MAPPED, mapped);
    if (lifetime) tgl_stun_w_u32(&w, TGL_STUN_A_LIFETIME, (uint32_t)lifetime);
    fturn_key(t, key);
    n = tgl_stun_w_end(&w, auth ? key : NULL, 16, 0);
    if (n > 0) t->send(t->ctx, &t->addr, to, buf, (size_t)n);
}

static fturn_al *fturn_find(fturn *t, const tgl_addr *client)
{
    int i;
    for (i = 0; i < 4; i++) if (t->al[i].used && tgl_addr_eq(&t->al[i].client, client)) return &t->al[i];
    return NULL;
}

/* A datagram that came to the server's own port. */
__attribute__((unused)) static void fturn_in(fturn *t, const tgl_addr *from, const uint8_t *p, size_t n)
{
    tgl_stun_msg m;
    uint8_t key[16];
    fturn_al *a;
    int method, i;
    if (tgl_stun_parse(p, n, &m) != TGL_OK) return;
    method = tgl_stun_method(m.type);
    if (tgl_stun_class(m.type) == TGL_STUN_INDICATION) {
        if (method == TGL_STUN_SEND && m.has_peer && m.has_data && (a = fturn_find(t, from)) != NULL) {
            t->n_sendind++;
            for (i = 0; i < a->nperm; i++)
                if (tgl_addr_same_ip(&a->perm[i], &m.peer)) { t->send(t->ctx, &a->relayed, &m.peer, m.data, m.data_n); break; }
        }
        return;
    }
    if (tgl_stun_class(m.type) != TGL_STUN_REQUEST) return;
    if (method == TGL_STUN_BINDING) { fturn_reply(t, from, tgl_stun_type(method, TGL_STUN_SUCCESS), m.txid, NULL, from, 0, 0, 0); return; }
    if (method == TGL_STUN_ALLOCATE) t->n_alloc++;
    fturn_key(t, key);
    if (!m.has_integrity) { t->n_unauth++; fturn_reply(t, from, tgl_stun_type(method, TGL_STUN_ERROR), m.txid, NULL, NULL, 401, 0, 0); return; }
    if (!m.nonce || m.nonce_n != strlen(t->nonce) || memcmp(m.nonce, t->nonce, m.nonce_n) != 0) { fturn_reply(t, from, tgl_stun_type(method, TGL_STUN_ERROR), m.txid, NULL, NULL, 438, 0, 0); return; }
    if (!m.username || m.username_n != strlen(t->user) || memcmp(m.username, t->user, m.username_n) != 0 || tgl_stun_check_integrity(p, n, &m, key, 16) != TGL_OK) {
        fturn_reply(t, from, tgl_stun_type(method, TGL_STUN_ERROR), m.txid, NULL, NULL, 401, 0, 0);
        return;
    }
    a = fturn_find(t, from);
    if (method == TGL_STUN_ALLOCATE) {
        if (!a) {
            for (i = 0; i < 4 && t->al[i].used; i++) {}
            if (i == 4) return;
            a = &t->al[i];
            memset(a, 0, sizeof *a);
            a->used = 1; a->client = *from; a->relayed = t->addr; a->relayed.port = (uint16_t)(50000 + i);
        }
        t->n_alloc_ok++;
        fturn_reply(t, from, tgl_stun_type(method, TGL_STUN_SUCCESS), m.txid, &a->relayed, from, 0, 1, 600);
    } else if (method == TGL_STUN_REFRESH) {
        t->n_refresh++;
        fturn_reply(t, from, tgl_stun_type(method, TGL_STUN_SUCCESS), m.txid, NULL, NULL, a ? 0 : 437, a != NULL, 600);
    } else if (method == TGL_STUN_CREATE_PERMISSION) {
        t->n_perm++;
        if (!a || !m.has_peer || a->nperm >= 8) { fturn_reply(t, from, tgl_stun_type(method, TGL_STUN_ERROR), m.txid, NULL, NULL, 437, 0, 0); return; }
        for (i = 0; i < a->nperm; i++) if (tgl_addr_same_ip(&a->perm[i], &m.peer)) break;
        if (i == a->nperm) a->perm[a->nperm++] = m.peer;
        fturn_reply(t, from, tgl_stun_type(method, TGL_STUN_SUCCESS), m.txid, NULL, NULL, 0, 1, 0);
    }
}

/* A datagram that came to a relayed address of the server. */
__attribute__((unused)) static void fturn_relayed_in(fturn *t, const tgl_addr *relayed, const tgl_addr *peer, const uint8_t *p, size_t n)
{
    int i, k;
    for (i = 0; i < 4; i++) {
        fturn_al *a = &t->al[i];
        if (!a->used || !tgl_addr_eq(&a->relayed, relayed)) continue;
        for (k = 0; k < a->nperm; k++)
            if (tgl_addr_same_ip(&a->perm[k], peer)) {
                uint8_t buf[1500], tx[12] = { 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9 };
                tgl_stun_w w;
                int m;
                tgl_stun_w_init(&w, buf, sizeof buf, tgl_stun_type(TGL_STUN_DATA, TGL_STUN_INDICATION), tx);
                tgl_stun_w_xaddr(&w, TGL_STUN_A_XOR_PEER, peer);
                tgl_stun_w_attr(&w, TGL_STUN_A_DATA, p, n);
                m = tgl_stun_w_end(&w, NULL, 0, 0);
                if (m > 0) { t->n_data++; t->send(t->ctx, &t->addr, &a->client, buf, (size_t)m); }
                return;
            }
    }
}

/* ----------------------------------------------------------------- STUN */
__attribute__((unused)) static void fstun_in(fn_send send, void *ctx, const tgl_addr *self, const tgl_addr *from, const uint8_t *p, size_t n)
{
    tgl_stun_msg m;
    uint8_t buf[64];
    tgl_stun_w w;
    int k;
    if (tgl_stun_parse(p, n, &m) != TGL_OK || m.type != tgl_stun_type(TGL_STUN_BINDING, TGL_STUN_REQUEST)) return;
    tgl_stun_w_init(&w, buf, sizeof buf, tgl_stun_type(TGL_STUN_BINDING, TGL_STUN_SUCCESS), m.txid);
    tgl_stun_w_xaddr(&w, TGL_STUN_A_XOR_MAPPED, from);
    k = tgl_stun_w_end(&w, NULL, 0, 0);
    if (k > 0) send(ctx, self, from, buf, (size_t)k);
}
#endif
