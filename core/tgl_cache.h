/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Authenticated encryption for the local chat cache: AES-256-GCM from OpenSSL, random 96-bit nonce for every seal.
 * File layout: "LGC1" | nonce[12] | ciphertext | tag[16]; the magic and `context` are authenticated. The 32-byte key is
 * created by tgl_random and lives in the Keychain (iOS) or in the secret store of the host tools, never next to the file. Stateless: safe from any thread. */
#ifndef TGL_CACHE_H
#define TGL_CACHE_H
#include "tgl_common.h"
#include <stddef.h>
#include <stdint.h>
#define TGL_CACHE_KEY_LEN 32
#define TGL_CACHE_OVERHEAD 32
/* context: short string bound to the data (environment and account). *out: malloc'ed. */
int tgl_cache_seal(const uint8_t key[TGL_CACHE_KEY_LEN], const char *context, const uint8_t *plain, size_t n, uint8_t **out, size_t *outn);
/* TGL_ERR_SECURITY when the data is not authentic; nothing is returned then. Wipe *out after use. */
int tgl_cache_open(const uint8_t key[TGL_CACHE_KEY_LEN], const char *context, const uint8_t *box, size_t n, uint8_t **out, size_t *outn);
#endif
