/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_stun.h"
#include <arpa/inet.h>
#include <string.h>

#define COOKIE 0x2112A442u
#define MAX_ATTRS 64

/* ---------------------------------------------------------------- addresses */
int tgl_addr_eq(const tgl_addr *a, const tgl_addr *b)
{
    size_t n;
    if (a->fam != b->fam || a->port != b->port) return 0;
    n = a->fam == TGL_ADDR_V4 ? 4 : (a->fam == TGL_ADDR_V6 ? 16 : (a->fam == TGL_ADDR_REFLECTOR ? 8 : 0));
    return memcmp(a->ip, b->ip, n) == 0;
}

int tgl_addr_same_ip(const tgl_addr *a, const tgl_addr *b)
{
    tgl_addr x = *a;
    x.port = b->port;
    return tgl_addr_eq(&x, b);
}

int tgl_addr_parse(const char *text, int port, tgl_addr *out)
{
    memset(out, 0, sizeof *out);
    if (!text || !*text || port < 0 || port > 65535) return TGL_ERR_ARG;
    if (inet_pton(AF_INET, text, out->ip) == 1) out->fam = TGL_ADDR_V4;
    else if (inet_pton(AF_INET6, text, out->ip) == 1) out->fam = TGL_ADDR_V6;
    else return TGL_ERR_ARG;
    out->port = (uint16_t)port;
    return TGL_OK;
}

int tgl_addr_text(const tgl_addr *a, char *out, size_t cap)
{
    if (a->fam == TGL_ADDR_V4) return inet_ntop(AF_INET, a->ip, out, (socklen_t)cap) ? TGL_OK : TGL_ERR_ARG;
    if (a->fam == TGL_ADDR_V6) return inet_ntop(AF_INET6, a->ip, out, (socklen_t)cap) ? TGL_OK : TGL_ERR_ARG;
    return TGL_ERR_ARG;
}

/* -------------------------------------------------------------------- bits */
uint32_t tgl_crc32(const uint8_t *p, size_t n)
{
    static uint32_t table[256];
    static int ready;
    uint32_t c = 0xFFFFFFFFu;
    size_t i;
    if (!ready) {
        uint32_t k, j, v;
        for (k = 0; k < 256; k++) { v = k; for (j = 0; j < 8; j++) v = (v & 1) ? 0xEDB88320u ^ (v >> 1) : v >> 1; table[k] = v; }
        ready = 1;
    }
    for (i = 0; i < n; i++) c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t rd32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void wr32(uint8_t *p, uint32_t v) { wr16(p, (uint16_t)(v >> 16)); wr16(p + 2, (uint16_t)v); }

uint16_t tgl_stun_type(int method, int cls)
{
    return (uint16_t)((method & 0xF) | ((method & 0x70) << 1) | ((method & 0xF80) << 2) | ((cls & 1) << 4) | ((cls & 2) << 7));
}
int tgl_stun_method(uint16_t t) { return (t & 0xF) | ((t & 0xE0) >> 1) | ((t & 0x3E00) >> 2); }
int tgl_stun_class(uint16_t t) { return ((t & 0x10) >> 4) | ((t & 0x100) >> 7); }

int tgl_stun_looks_like(const uint8_t *p, size_t n)
{
    return n >= TGL_STUN_HDR && (p[0] & 0xC0) == 0 && rd32(p + 4) == COOKIE && (rd16(p + 2) & 3) == 0 && (size_t)rd16(p + 2) + TGL_STUN_HDR == n;
}

/* --------------------------------------------------------------- parsing */
static int parse_addr(const uint8_t *v, size_t n, int xor, const uint8_t *txid, tgl_addr *a)
{
    uint8_t mask[16];
    size_t i, len;
    if (n < 4) return 0;
    memset(a, 0, sizeof *a);
    if (v[1] == 1) { a->fam = TGL_ADDR_V4; len = 4; }
    else if (v[1] == 2) { a->fam = TGL_ADDR_V6; len = 16; }
    else return 0;
    if (n != 4 + len) return 0;
    wr32(mask, COOKIE);
    memcpy(mask + 4, txid, 12);
    a->port = rd16(v + 2);
    memcpy(a->ip, v + 4, len);
    if (xor) {
        a->port = (uint16_t)(a->port ^ (COOKIE >> 16));
        for (i = 0; i < len; i++) a->ip[i] ^= mask[i];
    }
    return 1;
}

int tgl_stun_parse(const uint8_t *p, size_t n, tgl_stun_msg *m)
{
    size_t off = TGL_STUN_HDR, len;
    int count = 0;
    memset(m, 0, sizeof *m);
    if (!p || n < TGL_STUN_HDR || (p[0] & 0xC0) != 0 || rd32(p + 4) != COOKIE) return TGL_ERR_PROTO;
    len = rd16(p + 2);
    if ((len & 3) != 0 || len + TGL_STUN_HDR != n) return TGL_ERR_PROTO;
    m->type = rd16(p);
    memcpy(m->txid, p + 8, 12);
    while (off < n) {
        uint16_t t;
        size_t alen, plen;
        const uint8_t *v;
        if (n - off < 4 || ++count > MAX_ATTRS) return TGL_ERR_PROTO;
        t = rd16(p + off); alen = rd16(p + off + 2);
        plen = (alen + 3) & ~(size_t)3;
        if (plen > n - off - 4) return TGL_ERR_PROTO;
        v = p + off + 4;
        if (m->has_fingerprint) return TGL_ERR_PROTO;                 /* FINGERPRINT must be last */
        if (t == TGL_STUN_A_FINGERPRINT) {
            if (alen != 4 || (tgl_crc32(p, off) ^ 0x5354554Eu) != rd32(v)) return TGL_ERR_PROTO;   /* length field already counts it */
            m->has_fingerprint = 1;
        } else if (m->has_integrity) {
            /* attributes after MESSAGE-INTEGRITY are not covered by it: ignored (RFC 5389 15.4) */
        } else switch (t) {
        case TGL_STUN_A_INTEGRITY:
            if (alen != 20) return TGL_ERR_PROTO;
            m->has_integrity = 1; m->integrity_off = off;
            break;
        case TGL_STUN_A_USERNAME: m->username = v; m->username_n = alen; break;
        case TGL_STUN_A_REALM: m->realm = v; m->realm_n = alen; break;
        case TGL_STUN_A_NONCE: m->nonce = v; m->nonce_n = alen; break;
        case TGL_STUN_A_DATA: m->data = v; m->data_n = alen; m->has_data = 1; break;
        case TGL_STUN_A_XOR_MAPPED: m->has_mapped = parse_addr(v, alen, 1, m->txid, &m->mapped); break;
        case TGL_STUN_A_MAPPED: if (!m->has_mapped) m->has_mapped = parse_addr(v, alen, 0, m->txid, &m->mapped); break;
        case TGL_STUN_A_XOR_PEER: m->has_peer = parse_addr(v, alen, 1, m->txid, &m->peer); break;
        case TGL_STUN_A_XOR_RELAYED: m->has_relayed = parse_addr(v, alen, 1, m->txid, &m->relayed); break;
        case TGL_STUN_A_ERROR:
            if (alen < 4) return TGL_ERR_PROTO;
            m->error_code = (v[2] & 7) * 100 + (v[3] % 100); m->has_error = 1;
            break;
        case TGL_STUN_A_LIFETIME: if (alen != 4) return TGL_ERR_PROTO; m->lifetime = rd32(v); m->has_lifetime = 1; break;
        case TGL_STUN_A_PRIORITY: if (alen != 4) return TGL_ERR_PROTO; m->priority = rd32(v); m->has_priority = 1; break;
        case TGL_STUN_A_USE_CANDIDATE: m->use_candidate = 1; break;
        case TGL_STUN_A_CONTROLLING: case TGL_STUN_A_CONTROLLED: {
            uint64_t x;
            if (alen != 8) return TGL_ERR_PROTO;
            x = ((uint64_t)rd32(v) << 32) | rd32(v + 4);
            if (t == TGL_STUN_A_CONTROLLING) { m->controlling = x; m->has_controlling = 1; } else { m->controlled = x; m->has_controlled = 1; }
            break;
        }
        default: break;                                                /* unknown / SOFTWARE / vendor attributes: ignored */
        }
        off += 4 + plen;
    }
    return TGL_OK;
}

int tgl_stun_check_integrity(const uint8_t *p, size_t n, const tgl_stun_msg *m, const uint8_t *key, size_t keylen)
{
    uint8_t hdr[TGL_STUN_HDR], mac[20];
    tgl_slice s[2];
    size_t off;
    if (!m->has_integrity || !key) return TGL_ERR_SECURITY;
    off = m->integrity_off;
    if (off + 24 > n || off < TGL_STUN_HDR) return TGL_ERR_SECURITY;
    memcpy(hdr, p, TGL_STUN_HDR);
    wr16(hdr + 2, (uint16_t)(off + 24 - TGL_STUN_HDR));        /* the length as if MESSAGE-INTEGRITY were the last attribute */
    s[0].p = hdr; s[0].n = TGL_STUN_HDR;
    s[1].p = p + TGL_STUN_HDR; s[1].n = off - TGL_STUN_HDR;
    if (tgl_hmac_sha1(key, keylen, s, 2, mac) != TGL_OK) return TGL_ERR_CRYPTO;
    return tgl_ct_equal(mac, p + off + 4, 20) ? TGL_OK : TGL_ERR_SECURITY;
}

/* --------------------------------------------------------------- builder */
void tgl_stun_w_init(tgl_stun_w *w, uint8_t *buf, size_t cap, uint16_t type, const uint8_t txid[12])
{
    memset(w, 0, sizeof *w);
    w->b = buf; w->cap = cap;
    if (cap < TGL_STUN_HDR) { w->err = 1; return; }
    wr16(buf, type); wr16(buf + 2, 0); wr32(buf + 4, COOKIE);
    memcpy(buf + 8, txid, 12);
    w->n = TGL_STUN_HDR;
}

void tgl_stun_w_attr(tgl_stun_w *w, uint16_t type, const void *v, size_t n)
{
    size_t pad = (n + 3) & ~(size_t)3;
    if (w->err) return;
    if (n > 0xFFFF || w->n + 4 + pad > w->cap) { w->err = 1; return; }
    wr16(w->b + w->n, type); wr16(w->b + w->n + 2, (uint16_t)n);
    if (n) memcpy(w->b + w->n + 4, v, n);
    memset(w->b + w->n + 4 + n, 0, pad - n);
    w->n += 4 + pad;
}

void tgl_stun_w_u32(tgl_stun_w *w, uint16_t type, uint32_t v) { uint8_t t[4]; wr32(t, v); tgl_stun_w_attr(w, type, t, 4); }
void tgl_stun_w_u64(tgl_stun_w *w, uint16_t type, uint64_t v)
{
    uint8_t t[8];
    wr32(t, (uint32_t)(v >> 32)); wr32(t + 4, (uint32_t)v);
    tgl_stun_w_attr(w, type, t, 8);
}
void tgl_stun_w_str(tgl_stun_w *w, uint16_t type, const char *s) { tgl_stun_w_attr(w, type, s, strlen(s)); }

void tgl_stun_w_xaddr(tgl_stun_w *w, uint16_t type, const tgl_addr *a)
{
    uint8_t v[20], mask[16];
    size_t len, i;
    if (a->fam != TGL_ADDR_V4 && a->fam != TGL_ADDR_V6) { w->err = 1; return; }
    len = a->fam == TGL_ADDR_V4 ? 4 : 16;
    wr32(mask, COOKIE);
    memcpy(mask + 4, w->b + 8, 12);
    v[0] = 0; v[1] = a->fam == TGL_ADDR_V4 ? 1 : 2;
    wr16(v + 2, (uint16_t)(a->port ^ (COOKIE >> 16)));
    for (i = 0; i < len; i++) v[4 + i] = a->ip[i] ^ mask[i];
    tgl_stun_w_attr(w, type, v, 4 + len);
}

void tgl_stun_w_error(tgl_stun_w *w, int code, const char *reason)
{
    uint8_t v[4 + 64];
    size_t rn = strlen(reason);
    if (rn > 60) rn = 60;
    v[0] = v[1] = 0; v[2] = (uint8_t)(code / 100); v[3] = (uint8_t)(code % 100);
    memcpy(v + 4, reason, rn);
    tgl_stun_w_attr(w, TGL_STUN_A_ERROR, v, 4 + rn);
}

int tgl_stun_w_end(tgl_stun_w *w, const uint8_t *key, size_t keylen, int fingerprint)
{
    if (w->err) return TGL_ERR_ARG;
    if (key) {
        uint8_t mac[20];
        tgl_slice s;
        if (w->n + 24 + (fingerprint ? 8 : 0) > w->cap) return TGL_ERR_ARG;
        wr16(w->b + 2, (uint16_t)(w->n + 24 - TGL_STUN_HDR));
        s.p = w->b; s.n = w->n;
        if (tgl_hmac_sha1(key, keylen, &s, 1, mac) != TGL_OK) return TGL_ERR_CRYPTO;
        tgl_stun_w_attr(w, TGL_STUN_A_INTEGRITY, mac, 20);
    }
    if (fingerprint) {
        uint8_t c[4];
        if (w->n + 8 > w->cap) return TGL_ERR_ARG;
        wr16(w->b + 2, (uint16_t)(w->n + 8 - TGL_STUN_HDR));
        wr32(c, tgl_crc32(w->b, w->n) ^ 0x5354554Eu);
        tgl_stun_w_attr(w, TGL_STUN_A_FINGERPRINT, c, 4);
    }
    if (w->err) return TGL_ERR_ARG;
    wr16(w->b + 2, (uint16_t)(w->n - TGL_STUN_HDR));
    return (int)w->n;
}

int tgl_stun_lt_key(const char *user, const char *realm, size_t realm_n, const char *pass, uint8_t key[16])
{
    tgl_slice s[5];
    static const char colon = ':';
    s[0].p = user; s[0].n = strlen(user);
    s[1].p = &colon; s[1].n = 1;
    s[2].p = realm; s[2].n = realm_n;
    s[3].p = &colon; s[3].n = 1;
    s[4].p = pass; s[4].n = strlen(pass);
    return tgl_md5(s, 5, key);
}
