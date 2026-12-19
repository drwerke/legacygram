/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Primitives (on OpenSSL libcrypto) and MTProto 2.0 cryptographic constructions. Pure functions, thread-safe.
 * All bignums are big-endian. All int functions return TGL_OK or TGL_ERR_*. */
#ifndef TGL_CRYPTO_H
#define TGL_CRYPTO_H
#include "tgl_common.h"

/* iOS: SecRandomCopyBytes. Host: getrandom. Mai rand(). */
int tgl_random(void *out, size_t n);

typedef struct { const void *p; size_t n; } tgl_slice;
/* Hash of the concatenation of count pieces. */
int tgl_sha1(const tgl_slice *parts, int count, uint8_t out[20]);
int tgl_sha256(const tgl_slice *parts, int count, uint8_t out[32]);
int tgl_pbkdf2_sha512(const uint8_t *pw, size_t pwlen, const uint8_t *salt, size_t saltlen,
                      int iters, uint8_t out[64]);

/* AES-256-IGE built on AES-256-ECB. n is a multiple of 16; in==out is allowed.
 * iv = 32 bytes: the first 16 are the XOR with the previous ciphertext block (c0),
 * the other 16 the previous plaintext block (p0), as in OpenSSL/Telegram. iv is not modified. */
int tgl_aes_ige_encrypt(const uint8_t *in, uint8_t *out, size_t n, const uint8_t key[32], const uint8_t iv[32]);
int tgl_aes_ige_decrypt(const uint8_t *in, uint8_t *out, size_t n, const uint8_t key[32], const uint8_t iv[32]);

/* AES-256-CTR as OpenSSL does it: the 16-byte iv is a big-endian 128-bit counter that is incremented per block. Used by the
 * call signalling cipher (tgl_callsig). Stream cipher: no padding, n may be anything, in == out is allowed. */
int tgl_aes256_ctr(const uint8_t key[32], const uint8_t iv[16], const uint8_t *in, uint8_t *out, size_t n);

/* AES-128-CTR, same counter rule (a 16-byte big-endian counter): the SRTP cipher "AES-CM" (RFC 3711 section 4.1.1) and its key derivation. */
int tgl_aes128_ctr(const uint8_t key[16], const uint8_t iv[16], const uint8_t *in, uint8_t *out, size_t n);
/* HMAC-SHA1 over the concatenation of count pieces (STUN MESSAGE-INTEGRITY, SRTP authentication). */
int tgl_hmac_sha1(const uint8_t *key, size_t keylen, const tgl_slice *parts, int count, uint8_t out[20]);
/* MD5, only for the TURN long-term credential key MD5(user:realm:password) of RFC 5389; never for anything else. */
int tgl_md5(const tgl_slice *parts, int count, uint8_t out[16]);

/* Fattorizza pq (< 2^63) in p < q. */
int tgl_factor_pq(uint64_t pq, uint32_t *p, uint32_t *q);

typedef struct { uint8_t n[256]; uint32_t e; uint64_t fingerprint; } tgl_rsa_key;
/* fp = low 64 bits (last 8 bytes read little-endian) of SHA1(tl_bytes(n)+tl_bytes(e)). */
int tgl_rsa_fingerprint(const uint8_t n[256], uint32_t e, uint64_t *fp);
/* MTProto RSA_PAD (data <= 144 bytes), retried if the number is >= n. */
int tgl_rsa_pad_encrypt(const tgl_rsa_key *key, const uint8_t *data, size_t n, uint8_t out[256]);

/* Validazione DH completa: dh_prime 2048 bit esatti, p e (p-1)/2 primi, g in {2..7} e
 * the quadratic residue condition mod 4p from the spec. Telegram's known prime may use a fast path
 * ONLY with a full byte-for-byte comparison. Failure -> TGL_ERR_SECURITY. */
int tgl_dh_check_params(const uint8_t prime[256], int g);
/* allow_known = 0: no fast path, always the full primality test (used by the tests). */
int tgl_dh_check_params_full(const uint8_t prime[256], int g, int allow_known);
extern const uint8_t tgl_known_prime[256];
/* 1 < x < p-1 e 2^(2048-64) <= x <= p - 2^(2048-64). Fallimento -> TGL_ERR_SECURITY. */
int tgl_dh_check_public(const uint8_t prime[256], const uint8_t x[256]);
/* out = base^exp mod prime, 256 bytes with leading zeros. Secret exponent: constant time. */
int tgl_modexp(const uint8_t *base, size_t base_len, const uint8_t exp[256],
               const uint8_t prime[256], uint8_t out[256]);

/* MTProto 2.0 msg_key and AES keys. x = 0 client->server, 8 server->client. */
int tgl_msg_key(const uint8_t auth_key[256], const uint8_t *padded_plain, size_t n, int x, uint8_t msg_key[16]);
int tgl_msg_aes(const uint8_t auth_key[256], const uint8_t msg_key[16], int x, uint8_t key[32], uint8_t iv[32]);

/* 2FA SRP (https://core.telegram.org/api/srp). g_b is the raw value from the server (srp_B). Output A (256) and M1 (32).
 * Must validate p,g (tgl_dh_check_params) and B (tgl_dh_check_public), and refuse u == 0. a_rand: 256 random secret bytes;
 * NULL = generated internally (non-NULL only for the tests). */
int tgl_srp_compute(const uint8_t *password, size_t pwlen,
                    const uint8_t *salt1, size_t salt1_len, const uint8_t *salt2, size_t salt2_len,
                    int g, const uint8_t prime[256], const uint8_t *srp_B, size_t srp_B_len,
                    const uint8_t *a_rand, uint8_t A[256], uint8_t M1[32]);
#endif
