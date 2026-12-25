/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The one file of the secret chats: sealed with tgl_cache (AES-256-GCM) and replaced atomically (temporary file, fsync,
 * rename, fsync of the directory). The path is the caller's: it must be somewhere neither a "clear cache" nor the system
 * empties. Stateless; POSIX. */
#ifndef TGL_E2E_STORE_H
#define TGL_E2E_STORE_H
#include "tgl_cache.h"

#define TGL_E2E_FILE_MAX (16u * 1024 * 1024)

/* TGL_OK only when the new contents are on disk. The old file survives every failure. */
int tgl_e2e_store_save(const char *path, const uint8_t key[TGL_CACHE_KEY_LEN], const char *context, const uint8_t *plain, size_t n);
/* 1: *plain (malloc'ed, wipe after use). 0: there is no file. TGL_ERR_SECURITY: it does not open with this key and context
 * (it is left as it is). Other negative: it cannot be read now. */
int tgl_e2e_store_load(const char *path, const uint8_t key[TGL_CACHE_KEY_LEN], const char *context, uint8_t **plain, size_t *n);
/* 1: there is a file, 0: none, <0: unknown. */
int tgl_e2e_store_exists(const char *path);
void tgl_e2e_store_remove(const char *path);    /* the file and a leftover temporary */
#endif
