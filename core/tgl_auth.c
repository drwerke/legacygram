/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Creazione auth_key MTProto: req_pq_multi -> req_DH_params -> set_client_DH_params. */
#include "tgl_auth.h"
#include "tgl_tl.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef __APPLE__
#include <mach/mach_time.h>
#endif

/* Embedded public keys, generated from docs/telegram_public_keys.txt (n big-endian 256 bytes, e, fingerprint).
 * [0] production, [1] test DC. */
const tgl_rsa_key tgl_telegram_keys[2] = {
    { {
        0xe8, 0xbb, 0x33, 0x05, 0xc0, 0xb5, 0x2c, 0x6c, 0xf2, 0xaf, 0xdf, 0x76,
        0x37, 0x31, 0x34, 0x89, 0xe6, 0x3e, 0x05, 0x26, 0x8e, 0x5b, 0xad, 0xb6,
        0x01, 0xaf, 0x41, 0x77, 0x86, 0x47, 0x2e, 0x5f, 0x93, 0xb8, 0x54, 0x38,
        0x96, 0x8e, 0x20, 0xe6, 0x72, 0x9a, 0x30, 0x1c, 0x0a, 0xfc, 0x12, 0x1b,
        0xf7, 0x15, 0x1f, 0x83, 0x44, 0x36, 0xf7, 0xfd, 0xa6, 0x80, 0x84, 0x7a,
        0x66, 0xbf, 0x64, 0xac, 0xce, 0xc7, 0x8e, 0xe2, 0x1c, 0x0b, 0x31, 0x6f,
        0x0e, 0xda, 0xfe, 0x2f, 0x41, 0x90, 0x8d, 0xa7, 0xbd, 0x1f, 0x4a, 0x51,
        0x07, 0x63, 0x8e, 0xeb, 0x67, 0x04, 0x0a, 0xce, 0x47, 0x2a, 0x14, 0xf9,
        0x0d, 0x9f, 0x7c, 0x2b, 0x7d, 0xef, 0x99, 0x68, 0x8b, 0xa3, 0x07, 0x3a,
        0xdb, 0x57, 0x50, 0xbb, 0x02, 0x96, 0x49, 0x02, 0xa3, 0x59, 0xfe, 0x74,
        0x5d, 0x81, 0x70, 0xe3, 0x68, 0x76, 0xd4, 0xfd, 0x8a, 0x5d, 0x41, 0xb2,
        0xa7, 0x6c, 0xbf, 0xf9, 0xa1, 0x32, 0x67, 0xeb, 0x95, 0x80, 0xb2, 0xd0,
        0x6d, 0x10, 0x35, 0x74, 0x48, 0xd2, 0x0d, 0x9d, 0xa2, 0x19, 0x1c, 0xb5,
        0xd8, 0xc9, 0x39, 0x82, 0x96, 0x1c, 0xdf, 0xde, 0xda, 0x62, 0x9e, 0x37,
        0xf1, 0xfb, 0x09, 0xa0, 0x72, 0x20, 0x27, 0x69, 0x60, 0x32, 0xfe, 0x61,
        0xed, 0x66, 0x3d, 0xb7, 0xa3, 0x7f, 0x6f, 0x26, 0x3d, 0x37, 0x0f, 0x69,
        0xdb, 0x53, 0xa0, 0xdc, 0x0a, 0x17, 0x48, 0xbd, 0xaa, 0xff, 0x62, 0x09,
        0xd5, 0x64, 0x54, 0x85, 0xe6, 0xe0, 0x01, 0xd1, 0x95, 0x32, 0x55, 0x75,
        0x7e, 0x4b, 0x8e, 0x42, 0x81, 0x33, 0x47, 0xb1, 0x1d, 0xa6, 0xab, 0x50,
        0x0f, 0xd0, 0xac, 0xe7, 0xe6, 0xdf, 0xa3, 0x73, 0x61, 0x99, 0xcc, 0xaf,
        0x93, 0x97, 0xed, 0x07, 0x45, 0xa4, 0x27, 0xdc, 0xfa, 0x6c, 0xd6, 0x7b,
        0xcb, 0x1a, 0xcf, 0xf3,
      }, 65537, 0xd09d1d85de64fd85ULL },
    { {
        0xc8, 0xc1, 0x1d, 0x63, 0x56, 0x91, 0xfa, 0xc0, 0x91, 0xdd, 0x94, 0x89,
        0xae, 0xdc, 0xed, 0x29, 0x32, 0xaa, 0x8a, 0x0b, 0xce, 0xfe, 0xf0, 0x5f,
        0xa8, 0x00, 0x89, 0x2d, 0x9b, 0x52, 0xed, 0x03, 0x20, 0x08, 0x65, 0xc9,
        0xe9, 0x72, 0x11, 0xcb, 0x2e, 0xe6, 0xc7, 0xae, 0x96, 0xd3, 0xfb, 0x0e,
        0x15, 0xae, 0xff, 0xd6, 0x60, 0x19, 0xb4, 0x4a, 0x08, 0xa2, 0x40, 0xcf,
        0xdd, 0x28, 0x68, 0xa8, 0x5e, 0x1f, 0x54, 0xd6, 0xfa, 0x5d, 0xea, 0xa0,
        0x41, 0xf6, 0x94, 0x1d, 0xdf, 0x30, 0x26, 0x90, 0xd6, 0x1d, 0xc4, 0x76,
        0x38, 0x5c, 0x2f, 0xa6, 0x55, 0x14, 0x23, 0x53, 0xcb, 0x4e, 0x4b, 0x59,
        0xf6, 0xe5, 0xb6, 0x58, 0x4d, 0xb7, 0x6f, 0xe8, 0xb1, 0x37, 0x02, 0x63,
        0x24, 0x6c, 0x01, 0x0c, 0x93, 0xd0, 0x11, 0x01, 0x41, 0x13, 0xeb, 0xdf,
        0x98, 0x7d, 0x09, 0x3f, 0x9d, 0x37, 0xc2, 0xbe, 0x48, 0x35, 0x2d, 0x69,
        0xa1, 0x68, 0x3f, 0x8f, 0x6e, 0x6c, 0x21, 0x67, 0x98, 0x3c, 0x76, 0x1e,
        0x3a, 0xb1, 0x69, 0xfd, 0xe5, 0xda, 0xaa, 0x12, 0x12, 0x3f, 0xa1, 0xbe,
        0xab, 0x62, 0x1e, 0x4d, 0xa5, 0x93, 0x5e, 0x9c, 0x19, 0x8f, 0x82, 0xf3,
        0x5e, 0xae, 0x58, 0x3a, 0x99, 0x38, 0x6d, 0x81, 0x10, 0xea, 0x6b, 0xd1,
        0xab, 0xb0, 0xf5, 0x68, 0x75, 0x9f, 0x62, 0x69, 0x44, 0x19, 0xea, 0x5f,
        0x69, 0x84, 0x7c, 0x43, 0x46, 0x2a, 0xbe, 0xf8, 0x58, 0xb4, 0xcb, 0x5e,
        0xdc, 0x84, 0xe7, 0xb9, 0x22, 0x6c, 0xd7, 0xbd, 0x7e, 0x18, 0x3a, 0xa9,
        0x74, 0xa7, 0x12, 0xc0, 0x79, 0xdd, 0xe8, 0x5b, 0x9d, 0xc0, 0x63, 0xb8,
        0xa5, 0xc0, 0x8e, 0x8f, 0x85, 0x9c, 0x0e, 0xe5, 0xdc, 0xd8, 0x24, 0xc7,
        0x80, 0x7f, 0x20, 0x15, 0x33, 0x61, 0xa7, 0xf6, 0x3c, 0xfd, 0x2a, 0x43,
        0x3a, 0x1b, 0xe7, 0xf5,
      }, 65537, 0xb25898df208d2603ULL },
};

#define CTOR_REQ_PQ_MULTI   0xbe7e8ef1u
#define CTOR_RESPQ          0x05162463u
#define CTOR_PQ_INNER_DC    0xa9f55f95u
#define CTOR_REQ_DH_PARAMS  0xd712e4beu
#define CTOR_DH_PARAMS_OK   0xd0e8075cu
#define CTOR_DH_PARAMS_FAIL 0x79cd3f94u
#define CTOR_DH_INNER       0xb5890dbau
#define CTOR_SET_CLIENT_DH  0xf5045f1fu
#define CTOR_CLIENT_INNER   0x6643b654u
#define CTOR_DH_GEN_OK      0x3bcbf734u
#define CTOR_DH_GEN_RETRY   0x46dc1fb9u
#define CTOR_DH_GEN_FAIL    0xa69dae02u
#define CTOR_VECTOR         0x1cb5c415u

#define MAX_DH_RETRIES 5

/* Monotonic clock (ms). clock_gettime does not exist on iOS 6. */
static int64_t mono_ms(void)
{
#ifdef __APPLE__
    static mach_timebase_info_data_t tb;
    uint64_t t;
    if (tb.denom == 0)
        mach_timebase_info(&tb);
    t = mach_absolute_time();
    return (int64_t)(((t / tb.denom) * tb.numer + (t % tb.denom) * tb.numer / tb.denom) / 1000000u);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}

typedef struct {
    tgl_conn *c;
    int infinite;
    int64_t end;
    uint64_t last_id;
    void (*log)(const char *);
} actx;

static int left_ms(const actx *x)
{
    int64_t l;
    if (x->infinite)
        return -1;
    l = x->end - mono_ms();
    if (l < 0)
        return 0;
    return l > 0x7fffffff ? 0x7fffffff : (int)l;
}

static void alog(const actx *x, const char *m)
{
    if (x->log)
        x->log(m);
}

/* Unencrypted msg_id: local time, divisible by 4, strictly increasing. */
static uint64_t next_id(actx *x)
{
    uint64_t id = ((uint64_t)(uint32_t)time(NULL)) << 32;
    id |= ((uint64_t)(mono_ms() % 1000) * 4294967ull) & 0xfffffffcull;
    if (id <= x->last_id)
        id = x->last_id + 4;
    x->last_id = id;
    return id;
}

static int send_plain(actx *x, const uint8_t *body, size_t n)
{
    tgl_wbuf w;
    int r;
    tgl_w_init(&w);
    tgl_w_u64(&w, 0);
    tgl_w_u64(&w, next_id(x));
    tgl_w_u32(&w, (uint32_t)n);
    tgl_w_raw(&w, body, n);
    if (w.err) {
        tgl_w_free(&w);
        return TGL_ERR_MEM;
    }
    r = tgl_conn_send(x->c, w.data, w.len, left_ms(x));
    tgl_w_free(&w);
    return r;
}

/* Receives an unencrypted message. *pkt must be free()d; body points inside *pkt. Tolerates trailing padding. */
static int recv_plain(actx *x, uint8_t **pkt, const uint8_t **body, size_t *blen)
{
    uint8_t *p;
    size_t n;
    uint32_t len;
    uint64_t msg_id = 0, key_id = 0;
    int r, i;

    *pkt = NULL;
    r = tgl_conn_recv(x->c, &p, &n, left_ms(x));
    if (r != TGL_OK)
        return r;
    if (n < 24) {
        free(p);
        return TGL_ERR_PROTO;
    }
    for (i = 7; i >= 0; i--) {
        key_id = (key_id << 8) | p[i];
        msg_id = (msg_id << 8) | p[8 + i];
    }
    len = (uint32_t)p[16] | ((uint32_t)p[17] << 8) | ((uint32_t)p[18] << 16) | ((uint32_t)p[19] << 24);
    if (key_id != 0 || (msg_id & 1) == 0 || len < 4 || (len & 3) || len > n - 20) {
        free(p);
        return TGL_ERR_PROTO;
    }
    *pkt = p;
    *body = p + 20;
    *blen = len;
    return TGL_OK;
}

static int expect_ctor(tgl_rbuf *r, uint32_t ctor)
{
    return tgl_r_u32(r) == ctor && !r->err;
}

static int nonce_eq(const uint8_t *a, const uint8_t *b, size_t n)
{
    return tgl_ct_equal(a, b, n);
}

/* Minimal big-endian form of v (at least 1 byte). */
static size_t be_min(uint64_t v, uint8_t out[8])
{
    uint8_t t[8];
    size_t i, n = 0;
    for (i = 0; i < 8; i++)
        t[i] = (uint8_t)(v >> (56 - 8 * i));
    while (n < 7 && t[n] == 0)
        n++;
    memcpy(out, t + n, 8 - n);
    return 8 - n;
}

static int sha1_2(const void *a, size_t an, const void *b, size_t bn, uint8_t out[20])
{
    tgl_slice s[2];
    s[0].p = a; s[0].n = an; s[1].p = b; s[1].n = bn;
    return tgl_sha1(s, 2, out);
}

typedef struct {
    uint8_t nonce[16], server_nonce[16], new_nonce[32];
    uint8_t tmp_key[32], tmp_iv[32];
    uint8_t prime[256], g_a[256], b[256], g_b[256], key[256];
    uint8_t buf[1100];
} secrets;

static int derive_tmp(secrets *S)
{
    uint8_t h1[20], h2[20], h3[20];
    int r;
    r = sha1_2(S->new_nonce, 32, S->server_nonce, 16, h1);
    if (r == TGL_OK) r = sha1_2(S->server_nonce, 16, S->new_nonce, 32, h2);
    if (r == TGL_OK) r = sha1_2(S->new_nonce, 32, S->new_nonce, 32, h3);
    if (r == TGL_OK) {
        memcpy(S->tmp_key, h1, 20);
        memcpy(S->tmp_key + 20, h2, 12);
        memcpy(S->tmp_iv, h2 + 12, 8);
        memcpy(S->tmp_iv + 8, h3, 20);
        memcpy(S->tmp_iv + 28, S->new_nonce, 4);
    }
    tgl_wipe(h1, sizeof h1); tgl_wipe(h2, sizeof h2); tgl_wipe(h3, sizeof h3);
    return r;
}

/* new_nonce_hash{n} = last 16 bytes of SHA1(new_nonce + n + aux). */
static int nnh_check(const secrets *S, int which, const uint8_t aux[8], const uint8_t *got)
{
    uint8_t buf[41], h[20];
    int r, ok;
    memcpy(buf, S->new_nonce, 32);
    buf[32] = (uint8_t)which;
    memcpy(buf + 33, aux, 8);
    r = tgl_sha1(&(tgl_slice){ buf, 41 }, 1, h);
    if (r != TGL_OK)
        return r;
    ok = tgl_ct_equal(h + 4, got, 16);
    return ok ? TGL_OK : TGL_ERR_SECURITY;
}

static uint64_t le64(const uint8_t *p)
{
    uint64_t v = 0;
    int i;
    for (i = 7; i >= 0; i--)
        v = (v << 8) | p[i];
    return v;
}

int tgl_auth_create(tgl_conn *c, int dc, const tgl_rsa_key *keys, int nkeys, int timeout_ms,
                    tgl_auth_key *out, void (*log)(const char *msg))
{
    actx x;
    secrets *S = NULL;
    uint8_t *pkt = NULL;
    const uint8_t *body;
    size_t blen;
    tgl_wbuf w, inner;
    tgl_rbuf r;
    int rc;
    const tgl_rsa_key *key = NULL;
    uint64_t pq = 0, fp_sel = 0;
    uint32_t p32 = 0, q32 = 0;
    int g = 0;
    int32_t server_time = 0;
    int64_t local_time = 0;
    uint8_t aux[8] = {0}, sh[20] = {0}, rsa_out[256] = {0};
    uint64_t retry_id = 0;
    uint8_t pqb[8], pb[8], qb[8];
    size_t pql, pl, ql;
    int attempt;

    if (!c || !keys || nkeys < 1 || !out)
        return TGL_ERR_ARG;
    memset(out, 0, sizeof *out);
    memset(&x, 0, sizeof x);
    x.c = c; x.log = log;
    x.infinite = timeout_ms < 0;
    x.end = x.infinite ? 0 : mono_ms() + timeout_ms;
    tgl_w_init(&w);
    tgl_w_init(&inner);
    S = calloc(1, sizeof *S);
    if (!S)
        return TGL_ERR_MEM;

    /* 1. req_pq_multi */
    alog(&x, "auth: req_pq_multi");
    rc = tgl_random(S->nonce, 16);
    if (rc != TGL_OK) goto done;
    tgl_w_u32(&w, CTOR_REQ_PQ_MULTI);
    tgl_w_raw(&w, S->nonce, 16);
    if (w.err) { rc = TGL_ERR_MEM; goto done; }
    rc = send_plain(&x, w.data, w.len);
    if (rc != TGL_OK) goto done;
    w.len = 0;

    /* 2. resPQ */
    rc = recv_plain(&x, &pkt, &body, &blen);
    if (rc != TGL_OK) goto done;
    tgl_r_init(&r, body, blen);
    if (!expect_ctor(&r, CTOR_RESPQ)) { rc = TGL_ERR_PROTO; goto done; }
    {
        const uint8_t *n = tgl_r_raw(&r, 16);
        const uint8_t *sn = tgl_r_raw(&r, 16);
        const uint8_t *pqp;
        size_t pqn = 0;
        uint32_t cnt, k;
        if (r.err) { rc = TGL_ERR_PROTO; goto done; }
        if (!nonce_eq(n, S->nonce, 16)) { rc = TGL_ERR_SECURITY; goto done; }
        memcpy(S->server_nonce, sn, 16);
        pqp = tgl_r_bytes(&r, &pqn);
        if (r.err || pqn < 1 || pqn > 8 || (pqn == 8 && (pqp[0] & 0x80))) { rc = TGL_ERR_PROTO; goto done; }
        for (k = 0; k < pqn; k++)
            pq = (pq << 8) | pqp[k];
        if (!expect_ctor(&r, CTOR_VECTOR)) { rc = TGL_ERR_PROTO; goto done; }
        cnt = tgl_r_u32(&r);
        if (r.err || cnt == 0 || cnt > tgl_r_left(&r) / 8) { rc = TGL_ERR_PROTO; goto done; }
        for (k = 0; k < cnt; k++) {
            uint64_t fp = tgl_r_u64(&r);
            int j;
            if (key)
                continue;
            for (j = 0; j < nkeys; j++)
                if (keys[j].fingerprint == fp) {
                    key = &keys[j];
                    fp_sel = fp;
                    break;
                }
        }
        if (r.err) { rc = TGL_ERR_PROTO; goto done; }
        if (!key) { rc = TGL_ERR_PROTO; goto done; }
    }
    free(pkt); pkt = NULL;

    rc = tgl_factor_pq(pq, &p32, &q32);
    if (rc != TGL_OK) goto done;
    if (p32 < 2 || q32 < 2 || (uint64_t)p32 * (uint64_t)q32 != pq) { rc = TGL_ERR_PROTO; goto done; }
    alog(&x, "auth: pq factored");

    /* 3. req_DH_params */
    rc = tgl_random(S->new_nonce, 32);
    if (rc != TGL_OK) goto done;
    pql = be_min(pq, pqb); pl = be_min(p32, pb); ql = be_min(q32, qb);
    tgl_w_u32(&inner, CTOR_PQ_INNER_DC);
    tgl_w_bytes(&inner, pqb, pql);
    tgl_w_bytes(&inner, pb, pl);
    tgl_w_bytes(&inner, qb, ql);
    tgl_w_raw(&inner, S->nonce, 16);
    tgl_w_raw(&inner, S->server_nonce, 16);
    tgl_w_raw(&inner, S->new_nonce, 32);
    tgl_w_u32(&inner, (uint32_t)dc);
    if (inner.err || inner.len > 144) { rc = TGL_ERR_MEM; goto done; }
    rc = tgl_rsa_pad_encrypt(key, inner.data, inner.len, rsa_out);
    if (rc != TGL_OK) goto done;
    tgl_w_u32(&w, CTOR_REQ_DH_PARAMS);
    tgl_w_raw(&w, S->nonce, 16);
    tgl_w_raw(&w, S->server_nonce, 16);
    tgl_w_bytes(&w, pb, pl);
    tgl_w_bytes(&w, qb, ql);
    tgl_w_u64(&w, fp_sel);
    tgl_w_bytes(&w, rsa_out, 256);
    if (w.err) { rc = TGL_ERR_MEM; goto done; }
    alog(&x, "auth: req_DH_params");
    rc = send_plain(&x, w.data, w.len);
    if (rc != TGL_OK) goto done;
    w.len = 0;
    inner.len = 0;

    /* 4. server_DH_params_ok */
    rc = recv_plain(&x, &pkt, &body, &blen);
    if (rc != TGL_OK) goto done;
    local_time = (int64_t)time(NULL);   /* right away: the DH checks can take long on slow devices */
    tgl_r_init(&r, body, blen);
    {
        uint32_t ctor = tgl_r_u32(&r);
        const uint8_t *n = tgl_r_raw(&r, 16);
        const uint8_t *sn = tgl_r_raw(&r, 16);
        const uint8_t *enc;
        size_t encn = 0, consumed, padn, inner_len;
        tgl_rbuf a;
        const uint8_t *dp, *ga;
        size_t dpn = 0, gan = 0;

        if (r.err) { rc = TGL_ERR_PROTO; goto done; }
        if (!nonce_eq(n, S->nonce, 16) || !nonce_eq(sn, S->server_nonce, 16)) { rc = TGL_ERR_SECURITY; goto done; }
        if (ctor == CTOR_DH_PARAMS_FAIL) { rc = TGL_ERR_PROTO; goto done; }
        if (ctor != CTOR_DH_PARAMS_OK) { rc = TGL_ERR_PROTO; goto done; }
        enc = tgl_r_bytes(&r, &encn);
        if (r.err || encn < 40 || encn > sizeof S->buf || (encn & 15)) { rc = TGL_ERR_PROTO; goto done; }
        rc = derive_tmp(S);
        if (rc != TGL_OK) goto done;
        rc = tgl_aes_ige_decrypt(enc, S->buf, encn, S->tmp_key, S->tmp_iv);
        if (rc != TGL_OK) goto done;
        free(pkt); pkt = NULL;

        tgl_r_init(&a, S->buf + 20, encn - 20);
        if (!expect_ctor(&a, CTOR_DH_INNER)) { rc = TGL_ERR_SECURITY; goto done; }
        n = tgl_r_raw(&a, 16);
        sn = tgl_r_raw(&a, 16);
        g = (int)tgl_r_u32(&a);
        dp = tgl_r_bytes(&a, &dpn);
        ga = tgl_r_bytes(&a, &gan);
        server_time = (int32_t)tgl_r_u32(&a);
        if (a.err) { rc = TGL_ERR_SECURITY; goto done; }
        consumed = (size_t)(a.p - (S->buf + 20));
        padn = (encn - 20) - consumed;
        inner_len = consumed;
        if (padn > 15) { rc = TGL_ERR_SECURITY; goto done; }
        rc = sha1_2(S->buf + 20, inner_len, NULL, 0, sh);
        if (rc != TGL_OK) goto done;
        if (!tgl_ct_equal(sh, S->buf, 20)) { rc = TGL_ERR_SECURITY; goto done; }
        if (!nonce_eq(n, S->nonce, 16) || !nonce_eq(sn, S->server_nonce, 16)) { rc = TGL_ERR_SECURITY; goto done; }
        if (dpn != 256 || gan < 1 || gan > 256 || g < 2 || g > 7) { rc = TGL_ERR_SECURITY; goto done; }
        memcpy(S->prime, dp, 256);
        memset(S->g_a, 0, 256);
        memcpy(S->g_a + (256 - gan), ga, gan);
        rc = tgl_dh_check_params(S->prime, g);
        if (rc != TGL_OK) { rc = TGL_ERR_SECURITY; goto done; }
        rc = tgl_dh_check_public(S->prime, S->g_a);
        if (rc != TGL_OK) { rc = TGL_ERR_SECURITY; goto done; }
        alog(&x, "auth: DH params verified");
    }

    /* 5. set_client_DH_params, with possible retries */
    for (attempt = 0; attempt <= MAX_DH_RETRIES; attempt++) {
        uint8_t gb = (uint8_t)g, enc_out[1100];
        size_t ln, tot, k, gbl = 256;
        uint8_t h[20];
        uint32_t ctor;
        const uint8_t *n, *sn, *nnh;

        rc = tgl_random(S->b, 256);
        if (rc != TGL_OK) goto done;
        rc = tgl_modexp(&gb, 1, S->b, S->prime, S->g_b);
        if (rc != TGL_OK) goto done;
        rc = tgl_dh_check_public(S->prime, S->g_b);
        if (rc != TGL_OK) { rc = TGL_ERR_SECURITY; goto done; }
        rc = tgl_modexp(S->g_a, 256, S->b, S->prime, S->key);
        if (rc != TGL_OK) goto done;

        inner.len = 0;
        tgl_w_u32(&inner, CTOR_CLIENT_INNER);
        tgl_w_raw(&inner, S->nonce, 16);
        tgl_w_raw(&inner, S->server_nonce, 16);
        tgl_w_u64(&inner, retry_id);
        {
            const uint8_t *gp = S->g_b;
            while (gbl > 1 && *gp == 0) { gp++; gbl--; }
            tgl_w_bytes(&inner, gp, gbl);
        }
        if (inner.err) { rc = TGL_ERR_MEM; goto done; }
        ln = inner.len;
        tot = 20 + ln;
        tot = (tot + 15) & ~(size_t)15;
        if (tot > sizeof enc_out) { rc = TGL_ERR_PROTO; goto done; }
        memset(S->buf, 0, tot);
        rc = sha1_2(inner.data, ln, NULL, 0, h);
        if (rc != TGL_OK) goto done;
        memcpy(S->buf, h, 20);
        memcpy(S->buf + 20, inner.data, ln);
        if (tot > 20 + ln) {
            rc = tgl_random(S->buf + 20 + ln, tot - 20 - ln);
            if (rc != TGL_OK) goto done;
        }
        rc = tgl_aes_ige_encrypt(S->buf, enc_out, tot, S->tmp_key, S->tmp_iv);
        if (rc != TGL_OK) goto done;
        w.len = 0;
        tgl_w_u32(&w, CTOR_SET_CLIENT_DH);
        tgl_w_raw(&w, S->nonce, 16);
        tgl_w_raw(&w, S->server_nonce, 16);
        tgl_w_bytes(&w, enc_out, tot);
        if (w.err) { rc = TGL_ERR_MEM; goto done; }
        alog(&x, "auth: set_client_DH_params");
        rc = send_plain(&x, w.data, w.len);
        if (rc != TGL_OK) goto done;

        rc = recv_plain(&x, &pkt, &body, &blen);
        if (rc != TGL_OK) goto done;
        tgl_r_init(&r, body, blen);
        ctor = tgl_r_u32(&r);
        n = tgl_r_raw(&r, 16);
        sn = tgl_r_raw(&r, 16);
        nnh = tgl_r_raw(&r, 16);
        if (r.err) { rc = TGL_ERR_PROTO; goto done; }
        if (!nonce_eq(n, S->nonce, 16) || !nonce_eq(sn, S->server_nonce, 16)) { rc = TGL_ERR_SECURITY; goto done; }
        rc = tgl_sha1(&(tgl_slice){ S->key, 256 }, 1, sh);
        if (rc != TGL_OK) goto done;
        memcpy(aux, sh, 8);
        if (ctor == CTOR_DH_GEN_OK) {
            rc = nnh_check(S, 1, aux, nnh);
            if (rc != TGL_OK) goto done;
            memcpy(out->key, S->key, 256);
            out->key_id = le64(sh + 12);
            {
                uint8_t salt[8];
                for (k = 0; k < 8; k++)
                    salt[k] = S->new_nonce[k] ^ S->server_nonce[k];
                out->server_salt = le64(salt);
            }
            out->time_offset = (int32_t)((int64_t)(uint32_t)server_time - local_time);
            alog(&x, "auth: key created");
            rc = TGL_OK;
            goto done;
        } else if (ctor == CTOR_DH_GEN_RETRY) {
            rc = nnh_check(S, 2, aux, nnh);
            if (rc != TGL_OK) goto done;
            retry_id = le64(aux);
            alog(&x, "auth: dh_gen_retry");
            free(pkt); pkt = NULL;
            continue;
        } else if (ctor == CTOR_DH_GEN_FAIL) {
            rc = nnh_check(S, 3, aux, nnh);
            if (rc == TGL_OK) rc = TGL_ERR_PROTO;
            goto done;
        } else {
            rc = TGL_ERR_PROTO;
            goto done;
        }
    }
    rc = TGL_ERR_PROTO;     /* troppi dh_gen_retry */

done:
    free(pkt);
    tgl_w_free(&w);
    tgl_w_free(&inner);
    tgl_wipe(rsa_out, sizeof rsa_out);
    tgl_wipe(sh, sizeof sh);
    tgl_wipe(aux, sizeof aux);
    if (S) {
        tgl_wipe(S, sizeof *S);
        free(S);
    }
    if (rc != TGL_OK)
        tgl_wipe(out, sizeof *out);
    return rc;
}
