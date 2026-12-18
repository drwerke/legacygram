/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TL serialisation: a write buffer and a read cursor with a "sticky" error. Plain structs, no globals; one owner thread per buffer. */
#ifndef TGL_TL_H
#define TGL_TL_H
#include "tgl_common.h"

typedef struct { uint8_t *data; size_t len, cap; int err; } tgl_wbuf;
void tgl_w_init(tgl_wbuf *w);
void tgl_w_free(tgl_wbuf *w);               /* azzera (tgl_wipe) e libera */
void tgl_w_raw(tgl_wbuf *w, const void *p, size_t n);
void tgl_w_u32(tgl_wbuf *w, uint32_t v);    /* little-endian */
void tgl_w_u64(tgl_wbuf *w, uint64_t v);
void tgl_w_bytes(tgl_wbuf *w, const void *p, size_t n);  /* TL string/bytes with padding to 4 */
void tgl_w_str(tgl_wbuf *w, const char *s);

/* After an overrun err != 0 and every later read returns 0/NULL. */
typedef struct { const uint8_t *p, *end; int err; } tgl_rbuf;
void tgl_r_init(tgl_rbuf *r, const void *p, size_t n);
size_t tgl_r_left(const tgl_rbuf *r);
uint32_t tgl_r_u32(tgl_rbuf *r);
uint64_t tgl_r_u64(tgl_rbuf *r);
const uint8_t *tgl_r_raw(tgl_rbuf *r, size_t n);              /* pointer into the buffer */
const uint8_t *tgl_r_bytes(tgl_rbuf *r, size_t *n);           /* also consumes the padding */

/* Inflates gzip/zlib (gzip_packed). *out must be free()d. Refuses output > max_out (TGL_ERR_PROTO). */
int tgl_gunzip(const uint8_t *in, size_t n, size_t max_out, uint8_t **out, size_t *out_n);
#endif
