/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* auth_key creation: req_pq_multi -> req_DH_params -> set_client_DH_params. Blocking, runs on the caller's thread; nothing is logged except through the optional log callback (never secrets). */
#ifndef TGL_AUTH_H
#define TGL_AUTH_H
#include "tgl_crypto.h"
#include "tgl_transport.h"

typedef struct {
    uint8_t key[256];
    uint64_t key_id;        /* last 8 bytes of SHA1(key), little-endian */
    uint64_t server_salt;
    int32_t time_offset;    /* server time minus local time, seconds */
} tgl_auth_key;

/* Embedded public keys: [0] production, [1] test DC. */
extern const tgl_rsa_key tgl_telegram_keys[2];

/* dc: DC number to put in p_q_inner_data_dc (test: 10000 + dc). log may be NULL; secrets are never logged. */
int tgl_auth_create(tgl_conn *c, int dc, const tgl_rsa_key *keys, int nkeys, int timeout_ms,
                    tgl_auth_key *out, void (*log)(const char *msg));
#endif
