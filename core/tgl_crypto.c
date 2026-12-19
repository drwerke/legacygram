/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* MTProto 2.0 cryptography on OpenSSL (only through tgl_openssl.h). */
#include "tgl_crypto.h"
#include "tgl_openssl.h"
#include <errno.h>
#include <limits.h>
#include <string.h>
#include <sys/types.h>

#ifdef __APPLE__
#include <Security/SecRandom.h>
#else
#include <sys/random.h>
#endif

/* ------------------------------------------------------------------ random */

int tgl_random(void *out, size_t n) {
    uint8_t *p = (uint8_t *)out;
    if (n == 0) return TGL_OK;
    if (p == NULL) return TGL_ERR_ARG;
#ifdef __APPLE__
    if (SecRandomCopyBytes(kSecRandomDefault, n, p) != 0) return TGL_ERR_CRYPTO;
    return TGL_OK;
#else
    while (n > 0) {
        size_t chunk = n > 256 ? 256 : n;
        ssize_t r = getrandom(p, chunk, 0);
        if (r < 0) {
            if (errno == EINTR) continue;
            return TGL_ERR_CRYPTO;
        }
        if (r == 0) return TGL_ERR_CRYPTO;
        p += (size_t)r;
        n -= (size_t)r;
    }
    return TGL_OK;
#endif
}

/* ------------------------------------------------------------------ hash */

static int hash_parts(const EVP_MD *md, const tgl_slice *parts, int count, uint8_t *out, unsigned int expect) {
    EVP_MD_CTX *ctx;
    unsigned int len = 0;
    int i, rc = TGL_ERR_CRYPTO;
    if (count < 0 || (count > 0 && parts == NULL) || out == NULL) return TGL_ERR_ARG;
    if (md == NULL) return TGL_ERR_CRYPTO;
    ctx = EVP_MD_CTX_new();
    if (ctx == NULL) return TGL_ERR_MEM;
    if (EVP_DigestInit_ex(ctx, md, NULL) != 1) goto done;
    for (i = 0; i < count; i++) {
        if (parts[i].n == 0) continue;
        if (parts[i].p == NULL) { rc = TGL_ERR_ARG; goto done; }
        if (EVP_DigestUpdate(ctx, parts[i].p, parts[i].n) != 1) goto done;
    }
    if (EVP_DigestFinal_ex(ctx, out, &len) != 1 || len != expect) goto done;
    rc = TGL_OK;
done:
    EVP_MD_CTX_free(ctx);
    return rc;
}

int tgl_sha1(const tgl_slice *parts, int count, uint8_t out[20]) {
    return hash_parts(EVP_sha1(), parts, count, out, 20);
}

int tgl_sha256(const tgl_slice *parts, int count, uint8_t out[32]) {
    return hash_parts(EVP_sha256(), parts, count, out, 32);
}

int tgl_pbkdf2_sha512(const uint8_t *pw, size_t pwlen, const uint8_t *salt, size_t saltlen,
                      int iters, uint8_t out[64]) {
    static const uint8_t empty = 0;
    if (out == NULL || iters < 1 || (pw == NULL && pwlen > 0) || (salt == NULL && saltlen > 0)) return TGL_ERR_ARG;
    if (pwlen > INT_MAX || saltlen > INT_MAX) return TGL_ERR_ARG;
    if (pw == NULL) pw = &empty;
    if (salt == NULL) salt = &empty;
    if (PKCS5_PBKDF2_HMAC((const char *)pw, (int)pwlen, salt, (int)saltlen, iters, EVP_sha512(), 64, out) != 1)
        return TGL_ERR_CRYPTO;
    return TGL_OK;
}

/* Convenience: SHA256 of two or three pieces. */
static int sha256_2(const void *a, size_t an, const void *b, size_t bn, uint8_t out[32]) {
    tgl_slice s[2];
    s[0].p = a; s[0].n = an; s[1].p = b; s[1].n = bn;
    return tgl_sha256(s, 2, out);
}

/* ------------------------------------------------------------------ AES-IGE */

static void xor16(uint8_t *dst, const uint8_t *a, const uint8_t *b) {
    int i;
    for (i = 0; i < 16; i++) dst[i] = (uint8_t)(a[i] ^ b[i]);
}

static int ige(const uint8_t *in, uint8_t *out, size_t n, const uint8_t key[32], const uint8_t iv[32], int enc) {
    EVP_CIPHER_CTX *ctx;
    uint8_t x[16], y[16], blk[16], tmp[16], nx[16], ny[16];
    size_t off;
    int rc = TGL_ERR_CRYPTO, olen;
    if (n % 16 != 0 || key == NULL || iv == NULL || (n > 0 && (in == NULL || out == NULL))) return TGL_ERR_ARG;
    ctx = EVP_CIPHER_CTX_new();
    if (ctx == NULL) return TGL_ERR_MEM;
    if (EVP_CipherInit_ex(ctx, EVP_aes_256_ecb(), NULL, key, NULL, enc) != 1) goto done;
    if (EVP_CIPHER_CTX_set_padding(ctx, 0) != 1) goto done;
    memcpy(x, iv, 16);       /* c precedente */
    memcpy(y, iv + 16, 16);  /* p precedente */
    for (off = 0; off < n; off += 16) {
        if (enc) {
            memcpy(ny, in + off, 16);                   /* p_i (in==out is allowed) */
            xor16(blk, ny, x);
            olen = 0;
            if (EVP_CipherUpdate(ctx, tmp, &olen, blk, 16) != 1 || olen != 16) goto done;
            xor16(nx, tmp, y);                          /* c_i */
            memcpy(out + off, nx, 16);
            memcpy(x, nx, 16); memcpy(y, ny, 16);
        } else {
            memcpy(nx, in + off, 16);                   /* c_i */
            xor16(blk, nx, y);
            olen = 0;
            if (EVP_CipherUpdate(ctx, tmp, &olen, blk, 16) != 1 || olen != 16) goto done;
            xor16(ny, tmp, x);                          /* p_i */
            memcpy(out + off, ny, 16);
            memcpy(x, nx, 16); memcpy(y, ny, 16);
        }
    }
    rc = TGL_OK;
done:
    EVP_CIPHER_CTX_free(ctx);
    tgl_wipe(x, 16); tgl_wipe(y, 16); tgl_wipe(blk, 16); tgl_wipe(tmp, 16); tgl_wipe(nx, 16); tgl_wipe(ny, 16);
    return rc;
}

int tgl_aes256_ctr(const uint8_t key[32], const uint8_t iv[16], const uint8_t *in, uint8_t *out, size_t n) {
    EVP_CIPHER_CTX *ctx;
    size_t off = 0;
    int rc = TGL_ERR_CRYPTO, olen;
    if (!key || !iv || (n > 0 && (!in || !out))) return TGL_ERR_ARG;
    ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return TGL_ERR_MEM;
    if (EVP_CipherInit_ex(ctx, EVP_aes_256_ctr(), NULL, key, iv, 1) != 1) goto done;
    while (off < n) {                       /* EVP takes an int length: go in pieces */
        size_t part = n - off > (1u << 20) ? (1u << 20) : n - off;
        olen = 0;
        if (EVP_CipherUpdate(ctx, out + off, &olen, in + off, (int)part) != 1 || (size_t)olen != part) goto done;
        off += part;
    }
    rc = TGL_OK;
done:
    EVP_CIPHER_CTX_free(ctx);
    return rc;
}

int tgl_aes128_ctr(const uint8_t key[16], const uint8_t iv[16], const uint8_t *in, uint8_t *out, size_t n) {
    EVP_CIPHER_CTX *ctx;
    size_t off = 0;
    int rc = TGL_ERR_CRYPTO, olen;
    if (!key || !iv || (n > 0 && (!in || !out))) return TGL_ERR_ARG;
    ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return TGL_ERR_MEM;
    if (EVP_CipherInit_ex(ctx, EVP_aes_128_ctr(), NULL, key, iv, 1) != 1) goto done;
    while (off < n) {
        size_t part = n - off > (1u << 20) ? (1u << 20) : n - off;
        olen = 0;
        if (EVP_CipherUpdate(ctx, out + off, &olen, in + off, (int)part) != 1 || (size_t)olen != part) goto done;
        off += part;
    }
    rc = TGL_OK;
done:
    EVP_CIPHER_CTX_free(ctx);
    return rc;
}

int tgl_hmac_sha1(const uint8_t *key, size_t keylen, const tgl_slice *parts, int count, uint8_t out[20]) {
    HMAC_CTX *h;
    unsigned int olen = 0;
    int i, rc = TGL_ERR_CRYPTO;
    if (!key || !parts || !out || count < 0 || keylen > INT_MAX) return TGL_ERR_ARG;
    h = HMAC_CTX_new();
    if (!h) return TGL_ERR_MEM;
    if (HMAC_Init_ex(h, key, (int)keylen, EVP_sha1(), NULL) != 1) goto done;
    for (i = 0; i < count; i++)
        if (parts[i].n && HMAC_Update(h, (const unsigned char *)parts[i].p, parts[i].n) != 1) goto done;
    if (HMAC_Final(h, out, &olen) != 1 || olen != 20) goto done;
    rc = TGL_OK;
done:
    HMAC_CTX_free(h);
    return rc;
}

int tgl_md5(const tgl_slice *parts, int count, uint8_t out[16]) {
    return hash_parts(EVP_md5(), parts, count, out, 16);
}

int tgl_aes_ige_encrypt(const uint8_t *in, uint8_t *out, size_t n, const uint8_t key[32], const uint8_t iv[32]) {
    return ige(in, out, n, key, iv, 1);
}

int tgl_aes_ige_decrypt(const uint8_t *in, uint8_t *out, size_t n, const uint8_t key[32], const uint8_t iv[32]) {
    return ige(in, out, n, key, iv, 0);
}

/* ------------------------------------------------------------------ pq */

/* n < 2^63: sums without overflow on uint64. */
static uint64_t mulmod(uint64_t a, uint64_t b, uint64_t n) {
    uint64_t r = 0;
    a %= n;
    while (b) {
        if (b & 1) { r += a; if (r >= n) r -= n; }
        a += a; if (a >= n) a -= n;
        b >>= 1;
    }
    return r;
}

static uint64_t powmod(uint64_t b, uint64_t e, uint64_t n) {
    uint64_t r = 1 % n;
    b %= n;
    while (e) {
        if (e & 1) r = mulmod(r, b, n);
        b = mulmod(b, b, n);
        e >>= 1;
    }
    return r;
}

/* Deterministic Miller-Rabin for n < 2^64 (bases are the primes up to 37). */
static int is_prime_u64(uint64_t n) {
    static const uint64_t bases[12] = {2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37};
    uint64_t d;
    int s = 0, i, j;
    if (n < 2) return 0;
    for (i = 0; i < 12; i++) {
        if (n == bases[i]) return 1;
        if (n % bases[i] == 0) return 0;
    }
    d = n - 1;
    while ((d & 1) == 0) { d >>= 1; s++; }
    for (i = 0; i < 12; i++) {
        uint64_t x = powmod(bases[i], d, n);
        if (x == 1 || x == n - 1) continue;
        for (j = 1; j < s; j++) {
            x = mulmod(x, x, n);
            if (x == n - 1) break;
        }
        if (j == s) return 0;
    }
    return 1;
}

static uint64_t gcd_u64(uint64_t a, uint64_t b) {
    while (b) { uint64_t t = a % b; a = b; b = t; }
    return a;
}

static uint64_t absdiff(uint64_t a, uint64_t b) { return a > b ? a - b : b - a; }

static uint64_t rho_step(uint64_t v, uint64_t c, uint64_t n) {
    uint64_t r = mulmod(v, v, n) + c;   /* < 2^63 + n < 2^64 */
    return r >= n ? r - n : r;
}

/* Brent. Returns a non-trivial divisor, or 0 (failure or budget exhausted). */
static uint64_t brent(uint64_t n, uint64_t c, uint64_t x0, uint64_t *budget) {
    const uint64_t m = 128;
    uint64_t y = x0, r = 1, q = 1, g = 1, x = 0, ys = 0, k, i, lim;
#define F(v) rho_step((v), c, n)
    do {
        x = y;
        for (i = 0; i < r; i++) y = F(y);
        k = 0;
        do {
            ys = y;
            lim = (r - k < m) ? r - k : m;
            for (i = 0; i < lim; i++) {
                y = F(y);
                q = mulmod(q, absdiff(x, y), n);
            }
            if (*budget < lim) return 0;
            *budget -= lim;
            g = gcd_u64(q, n);
            k += m;
        } while (k < r && g == 1);
        r <<= 1;
        if (r > ((uint64_t)1 << 40)) return 0;
    } while (g == 1);
    if (g == n) {
        do {
            ys = F(ys);
            g = gcd_u64(absdiff(x, ys), n);
            if (*budget == 0) return 0;
            (*budget)--;
        } while (g == 1);
    }
#undef F
    return (g == n || g == 1) ? 0 : g;
}

int tgl_factor_pq(uint64_t pq, uint32_t *p, uint32_t *q) {
    uint64_t budget = (uint64_t)1 << 22, a = 0, b, c;
    uint64_t t;
    if (p == NULL || q == NULL) return TGL_ERR_ARG;
    if (pq < 6 || pq >= ((uint64_t)1 << 63)) return TGL_ERR_ARG;
    if (is_prime_u64(pq)) return TGL_ERR_ARG;
    if ((pq & 1) == 0) {
        a = 2;
    } else {
        for (t = 3; t < 200 && a == 0; t += 2)
            if (pq % t == 0) a = t;
        for (c = 1; a == 0 && c <= 64; c++) {
            a = brent(pq, c, (c * 2 + 1) % pq, &budget);
            if (budget == 0) break;
        }
    }
    if (a == 0 || pq % a != 0) return TGL_ERR_ARG;
    b = pq / a;
    if (a == b || !is_prime_u64(a) || !is_prime_u64(b)) return TGL_ERR_ARG;
    if (a > b) { t = a; a = b; b = t; }
    if (b > UINT32_MAX || a * b != pq) return TGL_ERR_ARG;
    *p = (uint32_t)a;
    *q = (uint32_t)b;
    return TGL_OK;
}

/* ------------------------------------------------------------------ RSA */

/* Writes TL bytes (len, data, padding to 4) into buf; returns the length. buf >= 4+n+3. */
static size_t tl_bytes(uint8_t *buf, const uint8_t *d, size_t n) {
    size_t o = 0;
    if (n < 254) buf[o++] = (uint8_t)n;
    else { buf[o++] = 0xfe; buf[o++] = (uint8_t)n; buf[o++] = (uint8_t)(n >> 8); buf[o++] = (uint8_t)(n >> 16); }
    memcpy(buf + o, d, n); o += n;
    while (o % 4) buf[o++] = 0;
    return o;
}

int tgl_rsa_fingerprint(const uint8_t n[256], uint32_t e, uint64_t *fp) {
    uint8_t buf[4 + 256 + 4 + 8], eb[4], h[20];
    size_t nlen = 256, elen = 0, o = 0;
    const uint8_t *np = n;
    tgl_slice s;
    int i, rc;
    if (n == NULL || fp == NULL || e == 0) return TGL_ERR_ARG;
    while (nlen > 0 && *np == 0) { np++; nlen--; }
    if (nlen == 0) return TGL_ERR_ARG;
    for (i = 3; i >= 0; i--) {
        uint8_t v = (uint8_t)(e >> (8 * i));
        if (elen == 0 && v == 0) continue;
        eb[elen++] = v;
    }
    o = tl_bytes(buf, np, nlen);
    o += tl_bytes(buf + o, eb, elen);
    s.p = buf; s.n = o;
    rc = tgl_sha1(&s, 1, h);
    if (rc != TGL_OK) return rc;
    *fp = 0;
    for (i = 7; i >= 0; i--) *fp = (*fp << 8) | h[12 + i];
    return TGL_OK;
}

int tgl_rsa_pad_encrypt(const tgl_rsa_key *key, const uint8_t *data, size_t n, uint8_t out[256]) {
    uint8_t dwp[192], rev[192], tk[32], dwh[224], hash[32], res[256];
    static const uint8_t zero_iv[32] = {0};
    BIGNUM *bn_n = NULL, *bn_e = NULL, *bn_m = NULL, *bn_c = NULL;
    BN_CTX *ctx = NULL;
    int rc = TGL_ERR_CRYPTO, tries, i;
    tgl_slice sl[2];
    if (key == NULL || out == NULL || n > 144 || (n > 0 && data == NULL) || key->e == 0) return TGL_ERR_ARG;
    ctx = BN_CTX_new();
    bn_n = BN_bin2bn(key->n, 256, NULL);
    bn_e = BN_new();
    bn_m = BN_new();
    bn_c = BN_new();
    if (!ctx || !bn_n || !bn_e || !bn_m || !bn_c) { rc = TGL_ERR_MEM; goto done; }
    if (BN_num_bits(bn_n) != 2048 || !BN_is_odd(bn_n)) { rc = TGL_ERR_ARG; goto done; }
    if (!BN_set_word(bn_e, (unsigned long)key->e)) goto done;

    for (tries = 0; tries < 64; tries++) {
        if (n > 0) memcpy(dwp, data, n);
        if (tgl_random(dwp + n, 192 - n) != TGL_OK || tgl_random(tk, 32) != TGL_OK) goto done;
        for (i = 0; i < 192; i++) rev[i] = dwp[191 - i];
        sl[0].p = tk; sl[0].n = 32; sl[1].p = dwp; sl[1].n = 192;
        if (tgl_sha256(sl, 2, hash) != TGL_OK) goto done;
        memcpy(dwh, rev, 192);
        memcpy(dwh + 192, hash, 32);
        if (tgl_aes_ige_encrypt(dwh, dwh, 224, tk, zero_iv) != TGL_OK) goto done;
        if (sha256_2(dwh, 224, NULL, 0, hash) != TGL_OK) goto done;
        for (i = 0; i < 32; i++) res[i] = (uint8_t)(tk[i] ^ hash[i]);
        memcpy(res + 32, dwh, 224);
        if (BN_bin2bn(res, 256, bn_m) == NULL) goto done;
        if (BN_cmp(bn_m, bn_n) >= 0) continue;
        if (!BN_mod_exp(bn_c, bn_m, bn_e, bn_n, ctx)) goto done;
        if (BN_bn2binpad(bn_c, out, 256) != 256) goto done;
        rc = TGL_OK;
        break;
    }
done:
    BN_free(bn_n); BN_free(bn_e);
    BN_clear_free(bn_m); BN_clear_free(bn_c);
    BN_CTX_free(ctx);
    tgl_wipe(dwp, sizeof dwp); tgl_wipe(rev, sizeof rev); tgl_wipe(tk, sizeof tk);
    tgl_wipe(dwh, sizeof dwh); tgl_wipe(hash, sizeof hash); tgl_wipe(res, sizeof res);
    return rc;
}

/* ------------------------------------------------------------------ DH */

/* Safe prime used by the Telegram servers (the same one embedded in the official clients).
 * tests/test_crypto.c checks its full primality. Avoids 128 exponentiations at 2048 bits per
 * handshake, tens of seconds on a Cortex-A8; any other prime goes through the full check. */
const uint8_t tgl_known_prime[256] = {
    0xc7,0x1c,0xae,0xb9,0xc6,0xb1,0xc9,0x04,0x8e,0x6c,0x52,0x2f,0x70,0xf1,0x3f,0x73,
    0x98,0x0d,0x40,0x23,0x8e,0x3e,0x21,0xc1,0x49,0x34,0xd0,0x37,0x56,0x3d,0x93,0x0f,
    0x48,0x19,0x8a,0x0a,0xa7,0xc1,0x40,0x58,0x22,0x94,0x93,0xd2,0x25,0x30,0xf4,0xdb,
    0xfa,0x33,0x6f,0x6e,0x0a,0xc9,0x25,0x13,0x95,0x43,0xae,0xd4,0x4c,0xce,0x7c,0x37,
    0x20,0xfd,0x51,0xf6,0x94,0x58,0x70,0x5a,0xc6,0x8c,0xd4,0xfe,0x6b,0x6b,0x13,0xab,
    0xdc,0x97,0x46,0x51,0x29,0x69,0x32,0x84,0x54,0xf1,0x8f,0xaf,0x8c,0x59,0x5f,0x64,
    0x24,0x77,0xfe,0x96,0xbb,0x2a,0x94,0x1d,0x5b,0xcd,0x1d,0x4a,0xc8,0xcc,0x49,0x88,
    0x07,0x08,0xfa,0x9b,0x37,0x8e,0x3c,0x4f,0x3a,0x90,0x60,0xbe,0xe6,0x7c,0xf9,0xa4,
    0xa4,0xa6,0x95,0x81,0x10,0x51,0x90,0x7e,0x16,0x27,0x53,0xb5,0x6b,0x0f,0x6b,0x41,
    0x0d,0xba,0x74,0xd8,0xa8,0x4b,0x2a,0x14,0xb3,0x14,0x4e,0x0e,0xf1,0x28,0x47,0x54,
    0xfd,0x17,0xed,0x95,0x0d,0x59,0x65,0xb4,0xb9,0xdd,0x46,0x58,0x2d,0xb1,0x17,0x8d,
    0x16,0x9c,0x6b,0xc4,0x65,0xb0,0xd6,0xff,0x9c,0xa3,0x92,0x8f,0xef,0x5b,0x9a,0xe4,
    0xe4,0x18,0xfc,0x15,0xe8,0x3e,0xbe,0xa0,0xf8,0x7f,0xa9,0xff,0x5e,0xed,0x70,0x05,
    0x0d,0xed,0x28,0x49,0xf4,0x7b,0xf9,0x59,0xd9,0x56,0x85,0x0c,0xe9,0x29,0x85,0x1f,
    0x0d,0x81,0x15,0xf6,0x35,0xb1,0x05,0xee,0x2e,0x4e,0x15,0xd0,0x4b,0x24,0x54,0xbf,
    0x6f,0x4f,0xad,0xf0,0x34,0xb1,0x04,0x03,0x11,0x9c,0xd8,0xe3,0xb9,0x2f,0xcc,0x5b,
};

int tgl_dh_check_params(const uint8_t prime[256], int g) {
    return tgl_dh_check_params_full(prime, g, 1);
}

int tgl_dh_check_params_full(const uint8_t prime[256], int g, int allow_known) {
    BIGNUM *p = NULL, *h = NULL;
    BN_CTX *ctx = NULL;
    int rc = TGL_ERR_SECURITY;
    unsigned long r;
    if (prime == NULL) return TGL_ERR_ARG;
    if (g < 2 || g > 7) return TGL_ERR_SECURITY;
    p = BN_bin2bn(prime, 256, NULL);
    h = BN_new();
    ctx = BN_CTX_new();
    if (!p || !h || !ctx) { rc = TGL_ERR_MEM; goto done; }
    if (BN_num_bits(p) != 2048 || !BN_is_odd(p)) goto done;
    switch (g) {
    case 2: r = BN_mod_word(p, 8);  if (r != 7) goto done; break;
    case 3: r = BN_mod_word(p, 3);  if (r != 2) goto done; break;
    case 4: break;
    case 5: r = BN_mod_word(p, 5);  if (r != 1 && r != 4) goto done; break;
    case 6: r = BN_mod_word(p, 24); if (r != 19 && r != 23) goto done; break;
    case 7: r = BN_mod_word(p, 7);  if (r != 3 && r != 5 && r != 6) goto done; break;
    default: goto done;
    }
    if (allow_known && memcmp(prime, tgl_known_prime, 256) == 0) { rc = TGL_OK; goto done; }
    if (BN_is_prime_ex(p, 64, ctx, NULL) != 1) goto done;
    if (!BN_rshift1(h, p)) { rc = TGL_ERR_CRYPTO; goto done; }   /* (p-1)/2, p dispari */
    if (BN_is_prime_ex(h, 64, ctx, NULL) != 1) goto done;
    rc = TGL_OK;
done:
    BN_free(p); BN_free(h); BN_CTX_free(ctx);
    return rc;
}

int tgl_dh_check_public(const uint8_t prime[256], const uint8_t x[256]) {
    BIGNUM *p = NULL, *v = NULL, *lim = NULL, *t = NULL;
    int rc = TGL_ERR_SECURITY;
    if (prime == NULL || x == NULL) return TGL_ERR_ARG;
    p = BN_bin2bn(prime, 256, NULL);
    v = BN_bin2bn(x, 256, NULL);
    lim = BN_new();
    t = BN_new();
    if (!p || !v || !lim || !t) { rc = TGL_ERR_MEM; goto done; }
    if (!BN_set_word(lim, 1) || !BN_lshift(lim, lim, 2048 - 64)) { rc = TGL_ERR_CRYPTO; goto done; }
    if (BN_num_bits(p) < 2 || BN_cmp(v, lim) < 0) goto done;          /* x >= 2^1984 (implica 1 < x) */
    if (!BN_sub(t, p, lim)) { rc = TGL_ERR_CRYPTO; goto done; }
    if (BN_cmp(v, t) > 0) goto done;                                  /* x <= p - 2^1984 (implica x < p-1) */
    rc = TGL_OK;
done:
    BN_free(p); BN_clear_free(v); BN_free(lim); BN_free(t);
    return rc;
}

int tgl_modexp(const uint8_t *base, size_t base_len, const uint8_t exp[256],
               const uint8_t prime[256], uint8_t out[256]) {
    BIGNUM *b = NULL, *e = NULL, *p = NULL, *r = NULL;
    BN_CTX *ctx = NULL;
    int rc = TGL_ERR_CRYPTO;
    if (!exp || !prime || !out || (!base && base_len) || base_len > INT_MAX) return TGL_ERR_ARG;
    b = BN_bin2bn(base ? base : prime, base ? (int)base_len : 0, NULL);
    e = BN_bin2bn(exp, 256, NULL);
    p = BN_bin2bn(prime, 256, NULL);
    r = BN_new();
    ctx = BN_CTX_new();
    if (!b || !e || !p || !r || !ctx) { rc = TGL_ERR_MEM; goto done; }
    if (!BN_is_odd(p) || BN_is_one(p) || BN_is_zero(p)) { rc = TGL_ERR_ARG; goto done; }
    if (!BN_nnmod(b, b, p, ctx)) goto done;
    if (!BN_mod_exp_mont_consttime(r, b, e, p, ctx, NULL)) goto done;
    if (BN_bn2binpad(r, out, 256) != 256) goto done;
    rc = TGL_OK;
done:
    BN_clear_free(b); BN_clear_free(e); BN_free(p); BN_clear_free(r);
    BN_CTX_free(ctx);
    return rc;
}

/* ------------------------------------------------------------------ msg_key */

int tgl_msg_key(const uint8_t auth_key[256], const uint8_t *padded_plain, size_t n, int x, uint8_t msg_key[16]) {
    uint8_t large[32];
    int rc;
    if (!auth_key || !msg_key || (!padded_plain && n) || (x != 0 && x != 8)) return TGL_ERR_ARG;
    rc = sha256_2(auth_key + 88 + x, 32, padded_plain, n, large);
    if (rc == TGL_OK) memcpy(msg_key, large + 8, 16);
    tgl_wipe(large, sizeof large);
    return rc;
}

int tgl_msg_aes(const uint8_t auth_key[256], const uint8_t msg_key[16], int x, uint8_t key[32], uint8_t iv[32]) {
    uint8_t a[32], b[32];
    int rc;
    if (!auth_key || !msg_key || !key || !iv || (x != 0 && x != 8)) return TGL_ERR_ARG;
    rc = sha256_2(msg_key, 16, auth_key + x, 36, a);
    if (rc == TGL_OK) rc = sha256_2(auth_key + 40 + x, 36, msg_key, 16, b);
    if (rc == TGL_OK) {
        memcpy(key, a, 8); memcpy(key + 8, b + 8, 16); memcpy(key + 24, a + 24, 8);
        memcpy(iv, b, 8); memcpy(iv + 8, a + 8, 16); memcpy(iv + 24, b + 24, 8);
    }
    tgl_wipe(a, 32); tgl_wipe(b, 32);
    return rc;
}

/* ------------------------------------------------------------------ SRP */

static int sha256_3(const void *a, size_t an, const void *b, size_t bn, const void *c, size_t cn, uint8_t out[32]) {
    tgl_slice s[3];
    s[0].p = a; s[0].n = an; s[1].p = b; s[1].n = bn; s[2].p = c; s[2].n = cn;
    return tgl_sha256(s, 3, out);
}

/* SH(d, s) = SHA256(s | d | s) */
static int srp_sh(const uint8_t *d, size_t dn, const uint8_t *s, size_t sn, uint8_t out[32]) {
    return sha256_3(s, sn, d, dn, s, sn, out);
}

int tgl_srp_compute(const uint8_t *password, size_t pwlen,
                    const uint8_t *salt1, size_t salt1_len, const uint8_t *salt2, size_t salt2_len,
                    int g, const uint8_t prime[256], const uint8_t *srp_B, size_t srp_B_len,
                    const uint8_t *a_rand, uint8_t A[256], uint8_t M1[32]) {
    uint8_t ph1[32], tmp[32], ph2[64], xb[32], kb[32], ub[32], Kb[32], hp[32], hg[32], hs1[32], hs2[32];
    uint8_t pg[512], Bpad[256], gpad[256], Sb[256], abuf[256];
    BIGNUM *p = NULL, *bg = NULL, *bB = NULL, *x = NULL, *k = NULL, *u = NULL, *a = NULL, *gx = NULL,
           *t = NULL, *e = NULL, *S = NULL, *gA = NULL, *z = NULL;
    BN_CTX *ctx = NULL;
    tgl_slice sl[6];
    int rc, tries, i;
    if (!prime || !srp_B || !A || !M1 || (!password && pwlen) || (!salt1 && salt1_len) || (!salt2 && salt2_len))
        return TGL_ERR_ARG;
    if (srp_B_len == 0 || srp_B_len > 256) return TGL_ERR_SECURITY;
    memset(A, 0, 256); memset(M1, 0, 32);
    rc = tgl_dh_check_params(prime, g);
    if (rc != TGL_OK) return rc;
    memset(Bpad, 0, 256);
    memcpy(Bpad + 256 - srp_B_len, srp_B, srp_B_len);
    rc = tgl_dh_check_public(prime, Bpad);
    if (rc != TGL_OK) return rc;

    rc = TGL_ERR_CRYPTO;
    ctx = BN_CTX_new();
    p = BN_bin2bn(prime, 256, NULL);
    bg = BN_new(); bB = BN_bin2bn(Bpad, 256, NULL);
    gx = BN_new(); t = BN_new(); e = BN_new(); S = BN_new(); gA = BN_new(); z = BN_new();
    if (!ctx || !p || !bg || !bB || !gx || !t || !e || !S || !gA || !z) { rc = TGL_ERR_MEM; goto done; }
    if (!BN_set_word(bg, (unsigned long)g)) goto done;
    memset(gpad, 0, 256); gpad[255] = (uint8_t)g;

    /* x = PH2 */
    if (srp_sh(password, pwlen, salt1, salt1_len, tmp) != TGL_OK) goto done;
    if (srp_sh(tmp, 32, salt2, salt2_len, ph1) != TGL_OK) goto done;
    if (tgl_pbkdf2_sha512(ph1, 32, salt1, salt1_len, 100000, ph2) != TGL_OK) goto done;
    if (srp_sh(ph2, 64, salt2, salt2_len, xb) != TGL_OK) goto done;
    x = BN_bin2bn(xb, 32, NULL);
    /* k = H(p | g) */
    memcpy(pg, prime, 256); memcpy(pg + 256, gpad, 256);
    sl[0].p = pg; sl[0].n = 512;
    if (tgl_sha256(sl, 1, kb) != TGL_OK) goto done;
    k = BN_bin2bn(kb, 32, NULL);
    if (!x || !k) { rc = TGL_ERR_MEM; goto done; }

    /* a and A = g^a, with a range check */
    for (tries = 0;; tries++) {
        const uint8_t *asrc = a_rand;
        if (tries >= 32) { rc = TGL_ERR_CRYPTO; goto done; }
        if (!asrc) {
            if (tgl_random(abuf, 256) != TGL_OK) goto done;
            asrc = abuf;
        }
        BN_clear_free(a);
        a = BN_bin2bn(asrc, 256, NULL);
        if (!a) { rc = TGL_ERR_MEM; goto done; }
        if (!BN_mod_exp_mont_consttime(gA, bg, a, p, ctx, NULL)) goto done;
        if (BN_bn2binpad(gA, A, 256) != 256) goto done;
        if (tgl_dh_check_public(prime, A) == TGL_OK) break;
        if (a_rand) { rc = TGL_ERR_ARG; goto done; }
    }

    /* u = H(A | B) */
    sl[0].p = A; sl[0].n = 256; sl[1].p = Bpad; sl[1].n = 256;
    if (tgl_sha256(sl, 2, ub) != TGL_OK) goto done;
    u = BN_bin2bn(ub, 32, NULL);
    if (!u) { rc = TGL_ERR_MEM; goto done; }
    if (BN_is_zero(u) || BN_is_zero(k)) { rc = TGL_ERR_SECURITY; goto done; }

    /* t = (B - k * g^x) mod p */
    if (!BN_mod_exp_mont_consttime(gx, bg, x, p, ctx, NULL)) goto done;
    if (!BN_mod_mul(z, k, gx, p, ctx)) goto done;
    if (!BN_mod_sub(t, bB, z, p, ctx)) goto done;
    if (BN_is_zero(t)) { rc = TGL_ERR_SECURITY; goto done; }
    /* e = a + u*x (may exceed 256 bytes) */
    if (!BN_mul(e, u, x, ctx) || !BN_add(e, e, a)) goto done;
    if (!BN_mod_exp_mont_consttime(S, t, e, p, ctx, NULL)) goto done;
    if (BN_bn2binpad(S, Sb, 256) != 256) goto done;
    sl[0].p = Sb; sl[0].n = 256;
    if (tgl_sha256(sl, 1, Kb) != TGL_OK) goto done;

    /* M1 = H(H(p) xor H(g) | H(salt1) | H(salt2) | A | B | K) */
    sl[0].p = prime; sl[0].n = 256;
    if (tgl_sha256(sl, 1, hp) != TGL_OK) goto done;
    sl[0].p = gpad; sl[0].n = 256;
    if (tgl_sha256(sl, 1, hg) != TGL_OK) goto done;
    for (i = 0; i < 32; i++) hp[i] ^= hg[i];
    sl[0].p = salt1; sl[0].n = salt1_len;
    if (tgl_sha256(sl, 1, hs1) != TGL_OK) goto done;
    sl[0].p = salt2; sl[0].n = salt2_len;
    if (tgl_sha256(sl, 1, hs2) != TGL_OK) goto done;
    sl[0].p = hp; sl[0].n = 32; sl[1].p = hs1; sl[1].n = 32; sl[2].p = hs2; sl[2].n = 32;
    sl[3].p = A; sl[3].n = 256; sl[4].p = Bpad; sl[4].n = 256; sl[5].p = Kb; sl[5].n = 32;
    if (tgl_sha256(sl, 6, M1) != TGL_OK) goto done;
    rc = TGL_OK;
done:
    BN_free(p); BN_free(bg); BN_free(bB); BN_free(k); BN_free(u); BN_free(t); BN_free(gA);
    BN_clear_free(x); BN_clear_free(a); BN_clear_free(gx); BN_clear_free(e); BN_clear_free(S); BN_clear_free(z);
    BN_CTX_free(ctx);
    tgl_wipe(ph1, sizeof ph1); tgl_wipe(tmp, sizeof tmp); tgl_wipe(ph2, sizeof ph2); tgl_wipe(xb, sizeof xb);
    tgl_wipe(Kb, sizeof Kb); tgl_wipe(Sb, sizeof Sb); tgl_wipe(abuf, sizeof abuf); tgl_wipe(ub, sizeof ub);
    if (rc != TGL_OK) { tgl_wipe(A, 256); tgl_wipe(M1, 32); }
    return rc;
}
