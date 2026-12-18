/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* AES-256-GCM box for the local chat cache (see tgl_cache.h). Only OpenSSL EVP through tgl_openssl.h. */
#include "tgl_cache.h"
#include "tgl_crypto.h"
#include "tgl_openssl.h"
#include <stdlib.h>
#include <string.h>

#define MAGIC "LGC1"
#define NONCE_LEN 12
#define TAG_LEN 16
#define CTRL_SET_IVLEN 0x9      /* EVP_CTRL_AEAD_SET_IVLEN (same value as EVP_CTRL_GCM_SET_IVLEN in 1.0.x/1.1.x) */
#define CTRL_GET_TAG 0x10
#define CTRL_SET_TAG 0x11
#define MAX_PLAIN (64u << 20)

/* test hook: when set, used as the nonce of the next seals instead of random bytes */
const uint8_t *tgl_cache_test_nonce;

/* aad = "LGC1" | context, built by the callers; the raw functions are exposed for the published test vector */
int tgl_cache_gcm_raw(int enc, const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t aadn,
                      const uint8_t *in, size_t n, uint8_t *out, uint8_t tag[16])
{
    EVP_CIPHER_CTX *ctx;
    int rc = TGL_ERR_CRYPTO, l = 0;
    if (n > MAX_PLAIN || aadn > 0x7fffffff) return TGL_ERR_ARG;
    ctx = EVP_CIPHER_CTX_new();
    if (ctx == NULL) return TGL_ERR_MEM;
    if (EVP_CipherInit_ex(ctx, EVP_aes_256_gcm(), NULL, NULL, NULL, enc) != 1) goto done;
    if (EVP_CIPHER_CTX_ctrl(ctx, CTRL_SET_IVLEN, NONCE_LEN, NULL) != 1) goto done;
    if (EVP_CipherInit_ex(ctx, NULL, NULL, key, nonce, enc) != 1) goto done;
    if (!enc && EVP_CIPHER_CTX_ctrl(ctx, CTRL_SET_TAG, TAG_LEN, tag) != 1) goto done;
    if (aadn > 0 && (EVP_CipherUpdate(ctx, NULL, &l, aad, (int)aadn) != 1)) goto done;
    if (n > 0) {
        size_t off = 0;
        while (off < n) {                                   /* int-sized chunks */
            size_t k = n - off > (1u << 24) ? (1u << 24) : n - off;
            l = 0;
            if (EVP_CipherUpdate(ctx, out + off, &l, in + off, (int)k) != 1 || (size_t)l != k) goto done;
            off += k;
        }
    }
    l = 0;
    if (EVP_CipherFinal_ex(ctx, out + n, &l) != 1) {
        rc = enc ? TGL_ERR_CRYPTO : TGL_ERR_SECURITY;       /* decrypt: tag mismatch */
        goto done;
    }
    if (enc && EVP_CIPHER_CTX_ctrl(ctx, CTRL_GET_TAG, TAG_LEN, tag) != 1) goto done;
    rc = TGL_OK;
done:
    EVP_CIPHER_CTX_free(ctx);
    return rc;
}

static int build_aad(const char *context, uint8_t **aad, size_t *n)
{
    size_t cl = context ? strlen(context) : 0;
    if (cl > 4096) return TGL_ERR_ARG;
    *aad = malloc(4 + cl + 1);
    if (!*aad) return TGL_ERR_MEM;
    memcpy(*aad, MAGIC, 4);
    if (cl) memcpy(*aad + 4, context, cl);
    *n = 4 + cl;
    return TGL_OK;
}

int tgl_cache_seal(const uint8_t key[TGL_CACHE_KEY_LEN], const char *context, const uint8_t *plain, size_t n, uint8_t **out, size_t *outn)
{
    uint8_t *aad = NULL, *box;
    size_t an;
    int rc;
    if (!key || !out || !outn || (n && !plain) || n > MAX_PLAIN) return TGL_ERR_ARG;
    *out = NULL; *outn = 0;
    rc = build_aad(context, &aad, &an);
    if (rc != TGL_OK) return rc;
    box = malloc(n + TGL_CACHE_OVERHEAD + 1);
    if (!box) { free(aad); return TGL_ERR_MEM; }
    memcpy(box, MAGIC, 4);
    if (tgl_cache_test_nonce) memcpy(box + 4, tgl_cache_test_nonce, NONCE_LEN);
    else if ((rc = tgl_random(box + 4, NONCE_LEN)) != TGL_OK) goto fail;
    rc = tgl_cache_gcm_raw(1, key, box + 4, aad, an, plain, n, box + 4 + NONCE_LEN, box + 4 + NONCE_LEN + n);
    if (rc != TGL_OK) goto fail;
    free(aad);
    *out = box; *outn = n + TGL_CACHE_OVERHEAD;
    return TGL_OK;
fail:
    free(aad); free(box);
    return rc;
}

int tgl_cache_open(const uint8_t key[TGL_CACHE_KEY_LEN], const char *context, const uint8_t *box, size_t n, uint8_t **out, size_t *outn)
{
    uint8_t *aad = NULL, *pl, tag[TAG_LEN];
    size_t an, pn;
    int rc;
    if (!key || !out || !outn || !box) return TGL_ERR_ARG;
    *out = NULL; *outn = 0;
    if (n < TGL_CACHE_OVERHEAD || n - TGL_CACHE_OVERHEAD > MAX_PLAIN || memcmp(box, MAGIC, 4) != 0) return TGL_ERR_SECURITY;
    pn = n - TGL_CACHE_OVERHEAD;
    rc = build_aad(context, &aad, &an);
    if (rc != TGL_OK) return rc;
    pl = malloc(pn + 1);
    if (!pl) { free(aad); return TGL_ERR_MEM; }
    memcpy(tag, box + 4 + NONCE_LEN + pn, TAG_LEN);
    /* the plaintext buffer is only handed out after the tag was verified (EVP final); on failure it is wiped */
    rc = tgl_cache_gcm_raw(0, key, box + 4, aad, an, box + 4 + NONCE_LEN, pn, pl, tag);
    free(aad);
    if (rc != TGL_OK) {
        tgl_wipe(pl, pn + 1);
        free(pl);
        return rc == TGL_ERR_SECURITY || rc == TGL_ERR_CRYPTO ? TGL_ERR_SECURITY : rc;
    }
    *out = pl; *outn = pn;
    return TGL_OK;
}
