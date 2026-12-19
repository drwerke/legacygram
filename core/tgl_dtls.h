/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* DTLS 1.2 endpoint for DTLS-SRTP (RFC 5764 / 6347) on OpenSSL 1.1.1 with memory BIOs: it never touches a socket. The owner feeds
 * received datagrams in and sends the datagrams it pops. One self-signed ECDSA P-256 certificate per object (so per call); the
 * peer is authenticated ONLY by the SHA-256 fingerprint it announced in the signalling (InitialSetup), checked when the handshake
 * ends; the certificate chain is not otherwise validated (as in WebRTC). Offers use_srtp SRTP_AES128_CM_SHA1_80 and _32 and exports
 * the keying material of RFC 5764 section 4.2. Retransmission timers run from tgl_dtls_tick. No logging. Single thread. */
#ifndef TGL_DTLS_H
#define TGL_DTLS_H
#include "tgl_common.h"

typedef struct tgl_dtls tgl_dtls;
enum { TGL_DTLS_HANDSHAKING = 0, TGL_DTLS_ESTABLISHED = 1, TGL_DTLS_FAILED = -1 };
#define TGL_DTLS_MTU 1200
#define TGL_DTLS_FP_LEN 96            /* "AB:CD:...": 95 characters + NUL */

tgl_dtls *tgl_dtls_new(int is_client);                       /* NULL on failure (no RNG, no memory) */
void tgl_dtls_free(tgl_dtls *d);
/* Our certificate fingerprint, "sha-256" in upper-case colon-separated hex (RFC 4572), as the signalling carries it. */
const char *tgl_dtls_fingerprint(const tgl_dtls *d);
/* What the peer announced. hash must be "sha-256" (case-insensitive); fp is 32 hex pairs separated by ':' (any case). Must be set before
 * the handshake can finish; changing it later is refused. TGL_ERR_ARG / TGL_ERR_PROTO otherwise. */
int tgl_dtls_set_peer_fingerprint(tgl_dtls *d, const char *hash, const char *fp);
int tgl_dtls_start(tgl_dtls *d);                             /* client: queues the ClientHello; server: no-op */
int tgl_dtls_input(tgl_dtls *d, const uint8_t *p, size_t n); /* one received datagram (garbage is dropped silently) */
int tgl_dtls_tick(tgl_dtls *d, int64_t now_ms);              /* retransmission timer; call at least every 50 ms while handshaking */
/* Pops one datagram of at most TGL_DTLS_MTU bytes (whole records only). 1 = produced, 0 = nothing queued. */
int tgl_dtls_pop(tgl_dtls *d, uint8_t *out, size_t cap, size_t *n);
int tgl_dtls_state(const tgl_dtls *d);
/* After ESTABLISHED and a verified fingerprint: the negotiated profile (TGL_SRTP_*) and both directions' master key and salt. */
int tgl_dtls_srtp_keys(tgl_dtls *d, int *profile, uint8_t local_key[16], uint8_t local_salt[14], uint8_t remote_key[16], uint8_t remote_salt[14]);
#endif
