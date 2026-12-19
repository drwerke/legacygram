/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_dtls.h"
#include "tgl_crypto.h"
#include "tgl_openssl_ssl.h"
#include "tgl_srtp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OUTBUF 12288

struct tgl_dtls {
    SSL_CTX *ctx; SSL *ssl; BIO *rbio, *wbio;
    int is_client, state, started;
    char fp[TGL_DTLS_FP_LEN];
    uint8_t peer_fp[32]; int have_peer_fp;
    uint8_t out[OUTBUF]; size_t out_n;
    int keys_ok;
};

/* The certificate is accepted by OpenSSL's own verification; the fingerprint check replaces it. */
static int accept_any(int ok, X509_STORE_CTX *c) { (void)ok; (void)c; return 1; }

/* First retransmission after 250 ms (OpenSSL's default is 1 s), then doubling up to 8 s. */
static unsigned int timer_cb(SSL *s, unsigned int us)
{
    (void)s;
    if (us == 0) return 250000;
    return us >= 4000000 ? 8000000 : us * 2;
}

static EVP_PKEY *make_key(void)
{
    EVP_PKEY_CTX *k = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, NULL);
    EVP_PKEY *pkey = NULL;
    if (!k) return NULL;
    if (EVP_PKEY_keygen_init(k) != 1 ||
        EVP_PKEY_CTX_ctrl(k, EVP_PKEY_EC, EVP_PKEY_OP_PARAMGEN | EVP_PKEY_OP_KEYGEN, EVP_PKEY_CTRL_EC_PARAMGEN_CURVE_NID, NID_X9_62_prime256v1, NULL) <= 0 ||
        EVP_PKEY_keygen(k, &pkey) != 1) pkey = NULL;
    EVP_PKEY_CTX_free(k);
    return pkey;
}

static X509 *make_cert(EVP_PKEY *pkey)
{
    X509 *x = X509_new();
    uint8_t r[4];
    X509_NAME *nm;
    if (!x) return NULL;
    if (tgl_random(r, 4) != TGL_OK) goto fail;
    if (X509_set_version(x, 2) != 1 || ASN1_INTEGER_set(X509_get_serialNumber(x), (long)(((uint32_t)r[0] << 23 | (uint32_t)r[1] << 15 | (uint32_t)r[2] << 7 | (r[3] >> 1)) & 0x7FFFFFFF) + 1) != 1) goto fail;
    if (!X509_gmtime_adj(X509_getm_notBefore(x), -86400) || !X509_gmtime_adj(X509_getm_notAfter(x), 30L * 86400)) goto fail;
    if (X509_set_pubkey(x, pkey) != 1) goto fail;
    nm = X509_get_subject_name(x);
    if (X509_NAME_add_entry_by_txt(nm, "CN", MBSTRING_ASC, (const unsigned char *)"WebRTC", -1, -1, 0) != 1 || X509_set_issuer_name(x, nm) != 1) goto fail;
    if (X509_sign(x, pkey, EVP_sha256()) <= 0) goto fail;
    return x;
fail:
    X509_free(x);
    return NULL;
}

static int cert_sha256(X509 *x, uint8_t out[32])
{
    unsigned char *der = NULL;
    tgl_slice s;
    int n = i2d_X509(x, &der), rc;
    if (n <= 0 || !der) return TGL_ERR_CRYPTO;
    s.p = der; s.n = (size_t)n;
    rc = tgl_sha256(&s, 1, out);
    {   /* i2d_X509 allocated with OPENSSL_malloc: libcrypto's own free is needed, and the header only offers it as a macro. */
        extern void CRYPTO_free(void *, const char *, int);
        CRYPTO_free(der, __FILE__, __LINE__);
    }
    return rc;
}

static void fmt_fp(const uint8_t d[32], char out[TGL_DTLS_FP_LEN])
{
    static const char hx[] = "0123456789ABCDEF";
    int i;
    for (i = 0; i < 32; i++) {
        out[i * 3] = hx[d[i] >> 4]; out[i * 3 + 1] = hx[d[i] & 15];
        out[i * 3 + 2] = i == 31 ? '\0' : ':';
    }
}

tgl_dtls *tgl_dtls_new(int is_client)
{
    tgl_dtls *d = (tgl_dtls *)calloc(1, sizeof *d);
    EVP_PKEY *pkey = NULL;
    X509 *x = NULL;
    uint8_t dg[32];
    if (!d) return NULL;
    d->is_client = is_client != 0;
    (void)OPENSSL_init_ssl(0, NULL);
    pkey = make_key();
    x = pkey ? make_cert(pkey) : NULL;
    if (!x || cert_sha256(x, dg) != TGL_OK) goto fail;
    fmt_fp(dg, d->fp);
    d->ctx = SSL_CTX_new(is_client ? DTLS_client_method() : DTLS_server_method());
    if (!d->ctx) goto fail;
    SSL_CTX_ctrl(d->ctx, SSL_CTRL_SET_MIN_PROTO_VERSION, DTLS1_2_VERSION, NULL);
    SSL_CTX_ctrl(d->ctx, SSL_CTRL_SET_MAX_PROTO_VERSION, DTLS1_2_VERSION, NULL);
    SSL_CTX_set_options(d->ctx, SSL_OP_NO_QUERY_MTU | SSL_OP_NO_TICKET | SSL_OP_NO_RENEGOTIATION);
    if (SSL_CTX_set_cipher_list(d->ctx, "ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-ECDSA-AES256-GCM-SHA384:ECDHE-ECDSA-AES128-SHA:ECDHE-ECDSA-AES256-SHA") != 1) goto fail;
    SSL_CTX_set_verify(d->ctx, is_client ? SSL_VERIFY_PEER : (SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT), accept_any);
    if (SSL_CTX_use_certificate(d->ctx, x) != 1 || SSL_CTX_use_PrivateKey(d->ctx, pkey) != 1 || SSL_CTX_check_private_key(d->ctx) != 1) goto fail;
    if (SSL_CTX_set_tlsext_use_srtp(d->ctx, "SRTP_AES128_CM_SHA1_80:SRTP_AES128_CM_SHA1_32") != 0) goto fail;   /* 0 = success, by design */
    d->ssl = SSL_new(d->ctx);
    d->rbio = BIO_new(BIO_s_mem()); d->wbio = BIO_new(BIO_s_mem());
    if (!d->ssl || !d->rbio || !d->wbio) goto fail;
    BIO_ctrl(d->rbio, BIO_C_SET_BUF_MEM_EOF_RETURN, -1, NULL);    /* an empty read BIO means "retry", not end of stream */
    SSL_set_bio(d->ssl, d->rbio, d->wbio);                         /* the SSL owns both BIOs from here */
    SSL_ctrl(d->ssl, SSL_CTRL_SET_MTU, TGL_DTLS_MTU, NULL);
    DTLS_set_timer_cb(d->ssl, timer_cb);
    if (is_client) SSL_set_connect_state(d->ssl); else SSL_set_accept_state(d->ssl);
    X509_free(x); EVP_PKEY_free(pkey);
    ERR_clear_error();
    return d;
fail:
    if (x) X509_free(x);
    if (pkey) EVP_PKEY_free(pkey);
    if (d->ssl) { SSL_free(d->ssl); d->rbio = d->wbio = NULL; }
    if (d->ctx) SSL_CTX_free(d->ctx);
    free(d);
    ERR_clear_error();
    return NULL;
}

void tgl_dtls_free(tgl_dtls *d)
{
    if (!d) return;
    if (d->ssl) SSL_free(d->ssl);
    if (d->ctx) SSL_CTX_free(d->ctx);
    tgl_wipe(d, sizeof *d);
    free(d);
}

const char *tgl_dtls_fingerprint(const tgl_dtls *d) { return d ? d->fp : ""; }

static int hexval(int c) { return c >= '0' && c <= '9' ? c - '0' : (c >= 'a' && c <= 'f' ? c - 'a' + 10 : (c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1)); }

int tgl_dtls_set_peer_fingerprint(tgl_dtls *d, const char *hash, const char *fp)
{
    uint8_t v[32];
    int i;
    if (!d || !hash || !fp) return TGL_ERR_ARG;
    if (d->have_peer_fp) return TGL_ERR_ARG;
    if (strlen(hash) != 7 || (hash[0] | 32) != 's' || (hash[1] | 32) != 'h' || (hash[2] | 32) != 'a' || hash[3] != '-' || hash[4] != '2' || hash[5] != '5' || hash[6] != '6')
        return TGL_ERR_PROTO;                                   /* only SHA-256 is accepted: a weaker hash would weaken the pinning */
    if (strlen(fp) != 95) return TGL_ERR_PROTO;
    for (i = 0; i < 32; i++) {
        int a = hexval((unsigned char)fp[i * 3]), b = hexval((unsigned char)fp[i * 3 + 1]);
        if (a < 0 || b < 0 || (i < 31 && fp[i * 3 + 2] != ':')) return TGL_ERR_PROTO;
        v[i] = (uint8_t)(a * 16 + b);
    }
    memcpy(d->peer_fp, v, 32);
    d->have_peer_fp = 1;
    return TGL_OK;
}

static void drain(tgl_dtls *d)
{
    size_t avail;
    while ((avail = BIO_ctrl_pending(d->wbio)) > 0 && d->out_n < OUTBUF) {
        size_t want = avail < OUTBUF - d->out_n ? avail : OUTBUF - d->out_n;
        int r = BIO_read(d->wbio, d->out + d->out_n, (int)want);
        if (r <= 0) break;
        d->out_n += (size_t)r;
    }
}

static void fail(tgl_dtls *d) { d->state = TGL_DTLS_FAILED; d->keys_ok = 0; }

/* The handshake has completed: the pinned fingerprint decides. */
static void finish_handshake(tgl_dtls *d)
{
    X509 *peer = TGL_SSL_PEER_CERT(d->ssl);
    uint8_t dg[32];
    int ok = 0;
    if (peer && d->have_peer_fp && cert_sha256(peer, dg) == TGL_OK && tgl_ct_equal(dg, d->peer_fp, 32)) ok = 1;
    if (peer) X509_free(peer);
    if (ok && SSL_get_selected_srtp_profile(d->ssl)) { d->state = TGL_DTLS_ESTABLISHED; d->keys_ok = 1; }
    else fail(d);
}

static void step(tgl_dtls *d)
{
    int r, e;
    if (d->state == TGL_DTLS_FAILED) return;
    if (d->state == TGL_DTLS_HANDSHAKING) {
        r = SSL_do_handshake(d->ssl);
        if (r == 1) finish_handshake(d);
        else {
            e = SSL_get_error(d->ssl, r);
            if (e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE) fail(d);
        }
    } else {                                   /* established: let OpenSSL process retransmissions and alerts */
        uint8_t tmp[64];
        r = SSL_read(d->ssl, tmp, sizeof tmp);
        if (r <= 0) {
            e = SSL_get_error(d->ssl, r);
            if (e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE) fail(d);   /* close_notify or a fatal alert */
        }
    }
    drain(d);
    ERR_clear_error();
}

int tgl_dtls_start(tgl_dtls *d)
{
    if (!d) return TGL_ERR_ARG;
    if (d->started) return TGL_OK;
    d->started = 1;
    step(d);
    return d->state == TGL_DTLS_FAILED ? TGL_ERR_CRYPTO : TGL_OK;
}

int tgl_dtls_input(tgl_dtls *d, const uint8_t *p, size_t n)
{
    if (!d || !p || n == 0 || n > 2048) return TGL_ERR_ARG;
    if (d->state == TGL_DTLS_FAILED) return TGL_ERR_PROTO;
    if (!d->started) d->started = 1;
    if (BIO_write(d->rbio, p, (int)n) != (int)n) return TGL_ERR_MEM;
    step(d);
    return TGL_OK;
}

int tgl_dtls_tick(tgl_dtls *d, int64_t now_ms)
{
    (void)now_ms;                                 /* OpenSSL reads the clock itself for the DTLS timer */
    if (!d || !d->started || d->state == TGL_DTLS_FAILED) return TGL_OK;
    if (d->state == TGL_DTLS_HANDSHAKING) {
        if (SSL_ctrl(d->ssl, DTLS_CTRL_HANDLE_TIMEOUT, 0, NULL) < 0) fail(d);
        drain(d);
        ERR_clear_error();
    }
    return TGL_OK;
}

int tgl_dtls_pop(tgl_dtls *d, uint8_t *out, size_t cap, size_t *n)
{
    size_t off = 0;
    if (!d || !out || !n) return TGL_ERR_ARG;
    *n = 0;
    drain(d);
    while (off + 13 <= d->out_n) {
        size_t rec = 13 + (((size_t)d->out[off + 11] << 8) | d->out[off + 12]);
        if (off + rec > d->out_n) { d->out_n = 0; return 0; }              /* torn record: cannot happen with whole-record writes */
        if (off > 0 && off + rec > TGL_DTLS_MTU) break;
        if (off + rec > cap) { if (off == 0) { d->out_n = 0; return 0; } break; }
        off += rec;
    }
    if (off == 0) { if (d->out_n < 13) d->out_n = 0; return 0; }
    memcpy(out, d->out, off);
    memmove(d->out, d->out + off, d->out_n - off);
    d->out_n -= off;
    *n = off;
    return 1;
}

int tgl_dtls_state(const tgl_dtls *d) { return d ? d->state : TGL_DTLS_FAILED; }

int tgl_dtls_srtp_keys(tgl_dtls *d, int *profile, uint8_t lk[16], uint8_t ls[14], uint8_t rk[16], uint8_t rs[14])
{
    uint8_t m[60];
    SRTP_PROTECTION_PROFILE *pr;
    if (!d || d->state != TGL_DTLS_ESTABLISHED || !d->keys_ok) return TGL_ERR_ARG;
    pr = SSL_get_selected_srtp_profile(d->ssl);
    if (!pr || (pr->id != TGL_SRTP_AES128_CM_SHA1_80 && pr->id != TGL_SRTP_AES128_CM_SHA1_32)) return TGL_ERR_PROTO;
    if (SSL_export_keying_material(d->ssl, m, sizeof m, "EXTRACTOR-dtls_srtp", 19, NULL, 0, 0) != 1) return TGL_ERR_CRYPTO;
    /* client_write_key(16) server_write_key(16) client_salt(14) server_salt(14) */
    memcpy(d->is_client ? lk : rk, m, 16);
    memcpy(d->is_client ? rk : lk, m + 16, 16);
    memcpy(d->is_client ? ls : rs, m + 32, 14);
    memcpy(d->is_client ? rs : ls, m + 46, 14);
    *profile = (int)pr->id;
    tgl_wipe(m, sizeof m);
    return TGL_OK;
}
