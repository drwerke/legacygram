/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Shared types and error codes. C99, no platform dependency. Header only; no state, safe from any thread. */
#ifndef TGL_COMMON_H
#define TGL_COMMON_H
#include <stddef.h>
#include <stdint.h>

enum {
    TGL_OK = 0,
    TGL_ERR_ARG = -1,        /* invalid argument */
    TGL_ERR_MEM = -2,
    TGL_ERR_CRYPTO = -3,     /* fallimento primitiva o RNG */
    TGL_ERR_NET = -4,        /* connection closed / socket error */
    TGL_ERR_TIMEOUT = -5,
    TGL_ERR_PROTO = -6,      /* risposta malformata o inattesa */
    TGL_ERR_SECURITY = -7,   /* security check failed: close the connection */
    TGL_ERR_RPC = -8,        /* rpc_error from the server */
    TGL_ERR_TRANSPORT = -9   /* 4-byte transport error code (-404, -429...) */
};

/* Zeroes sensitive memory in a way the compiler cannot optimise away. */
void tgl_wipe(void *p, size_t n);
/* Constant-time comparison: 1 if equal, 0 otherwise. */
int tgl_ct_equal(const void *a, const void *b, size_t n);
#endif
