/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The only place that includes libcrypto. Use only APIs present in both OpenSSL 1.1.1 and 3.x and not deprecated.
 * On device: the real OpenSSL headers (3.5 LTS). On a host without the -dev package (TGL_OPENSSL_MIN): minimal prototypes, same ABI. */
#ifndef TGL_OPENSSL_H
#define TGL_OPENSSL_H
#ifndef TGL_OPENSSL_MIN
#define OPENSSL_SUPPRESS_DEPRECATED          /* HMAC_CTX and BN_is_prime_ex: deprecated in 3.x, the only form that 1.1.1 has too */
#include <openssl/evp.h>
#include <openssl/bn.h>
#include <openssl/hmac.h>
#else
#include <stddef.h>
typedef struct evp_md_ctx_st EVP_MD_CTX; typedef struct evp_md_st EVP_MD; typedef struct engine_st ENGINE;
typedef struct evp_cipher_ctx_st EVP_CIPHER_CTX; typedef struct evp_cipher_st EVP_CIPHER;
typedef struct bignum_st BIGNUM; typedef struct bignum_ctx BN_CTX; typedef struct bn_gencb_st BN_GENCB; typedef struct bn_mont_ctx_st BN_MONT_CTX;
EVP_MD_CTX *EVP_MD_CTX_new(void); void EVP_MD_CTX_free(EVP_MD_CTX *);
const EVP_MD *EVP_sha1(void); const EVP_MD *EVP_sha256(void); const EVP_MD *EVP_sha512(void);
int EVP_DigestInit_ex(EVP_MD_CTX *, const EVP_MD *, ENGINE *);
int EVP_DigestUpdate(EVP_MD_CTX *, const void *, size_t);
int EVP_DigestFinal_ex(EVP_MD_CTX *, unsigned char *, unsigned int *);
int PKCS5_PBKDF2_HMAC(const char *, int, const unsigned char *, int, int, const EVP_MD *, int, unsigned char *);
EVP_CIPHER_CTX *EVP_CIPHER_CTX_new(void); void EVP_CIPHER_CTX_free(EVP_CIPHER_CTX *);
const EVP_CIPHER *EVP_aes_256_ecb(void); const EVP_CIPHER *EVP_aes_256_ctr(void);
int EVP_CipherInit_ex(EVP_CIPHER_CTX *, const EVP_CIPHER *, ENGINE *, const unsigned char *, const unsigned char *, int);
int EVP_CIPHER_CTX_set_padding(EVP_CIPHER_CTX *, int);
const EVP_CIPHER *EVP_aes_256_gcm(void);
int EVP_CIPHER_CTX_ctrl(EVP_CIPHER_CTX *, int, int, void *);
int EVP_CipherFinal_ex(EVP_CIPHER_CTX *, unsigned char *, int *);
int EVP_CipherUpdate(EVP_CIPHER_CTX *, unsigned char *, int *, const unsigned char *, int);
BIGNUM *BN_new(void); void BN_free(BIGNUM *); void BN_clear_free(BIGNUM *);
BN_CTX *BN_CTX_new(void); void BN_CTX_free(BN_CTX *);
BIGNUM *BN_bin2bn(const unsigned char *, int, BIGNUM *); int BN_bn2binpad(const BIGNUM *, unsigned char *, int);
int BN_num_bits(const BIGNUM *); int BN_cmp(const BIGNUM *, const BIGNUM *); int BN_set_word(BIGNUM *, unsigned long);
int BN_is_zero(const BIGNUM *); int BN_is_one(const BIGNUM *); int BN_is_odd(const BIGNUM *); void BN_set_negative(BIGNUM *, int);
int BN_add(BIGNUM *, const BIGNUM *, const BIGNUM *); int BN_sub(BIGNUM *, const BIGNUM *, const BIGNUM *);
int BN_mul(BIGNUM *, const BIGNUM *, const BIGNUM *, BN_CTX *); int BN_nnmod(BIGNUM *, const BIGNUM *, const BIGNUM *, BN_CTX *);
int BN_mod_mul(BIGNUM *, const BIGNUM *, const BIGNUM *, const BIGNUM *, BN_CTX *);
int BN_mod_sub(BIGNUM *, const BIGNUM *, const BIGNUM *, const BIGNUM *, BN_CTX *);
int BN_sub_word(BIGNUM *, unsigned long); int BN_rshift1(BIGNUM *, const BIGNUM *); int BN_lshift(BIGNUM *, const BIGNUM *, int);
unsigned long BN_mod_word(const BIGNUM *, unsigned long);
int BN_mod_exp(BIGNUM *, const BIGNUM *, const BIGNUM *, const BIGNUM *, BN_CTX *);
int BN_mod_exp_mont_consttime(BIGNUM *, const BIGNUM *, const BIGNUM *, const BIGNUM *, BN_CTX *, BN_MONT_CTX *);
const EVP_MD *EVP_md5(void); const EVP_CIPHER *EVP_aes_128_ctr(void);
typedef struct hmac_ctx_st HMAC_CTX;
HMAC_CTX *HMAC_CTX_new(void); void HMAC_CTX_free(HMAC_CTX *);
int HMAC_Init_ex(HMAC_CTX *, const void *, int, const EVP_MD *, ENGINE *);
int HMAC_Update(HMAC_CTX *, const unsigned char *, size_t); int HMAC_Final(HMAC_CTX *, unsigned char *, unsigned int *);
int BN_is_prime_ex(const BIGNUM *, int, BN_CTX *, BN_GENCB *);  /* deprecated in 3.x but still exported; the only option in 1.1.1 */
#endif
#endif
