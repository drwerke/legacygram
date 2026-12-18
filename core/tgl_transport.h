/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TCP with "abridged" framing. POSIX sockets, I/O with timeouts through poll(). One owner thread per connection; blocking calls. */
#ifndef TGL_TRANSPORT_H
#define TGL_TRANSPORT_H
#include "tgl_common.h"

typedef struct { int fd; int sent_init; int32_t last_error; } tgl_conn;  /* last_error: codice trasporto, es. -404 */
/* host: numeric IPv4/v6 address. Non-blocking connect with a timeout; TCP_NODELAY; SO_NOSIGPIPE on Apple, MSG_NOSIGNAL on Linux. */
int tgl_conn_open(tgl_conn *c, const char *host, int port, int timeout_ms);
void tgl_conn_close(tgl_conn *c);
/* n is a multiple of 4. The first packet is preceded by 0xef. */
int tgl_conn_send(tgl_conn *c, const uint8_t *p, size_t n, int timeout_ms);
/* *out must be free()d. TGL_ERR_TIMEOUT only if no byte of the packet has arrived yet; a timeout in the middle of a
 * packet -> TGL_ERR_NET. A 4-byte packet -> TGL_ERR_TRANSPORT and last_error. Maximum 16 MiB. */
int tgl_conn_recv(tgl_conn *c, uint8_t **out, size_t *n, int timeout_ms);
#endif
