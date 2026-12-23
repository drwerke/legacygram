/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* SRTP and SRTCP (RFC 3711) for the profiles of DTLS-SRTP (RFC 5764) SRTP_AES128_CM_SHA1_80 and SRTP_AES128_CM_SHA1_32:
 * key derivation (AES-CM PRF, key derivation rate 0), AES-128 counter mode, HMAC-SHA1 authentication, rollover counter
 * estimation (section 3.3.1) and a 64-packet replay window, for RTP and for RTCP (31-bit SRTCP index, E flag). The primitives
 * are OpenSSL's (tgl_crypto); only the construction is ours. One tgl_srtp is ONE direction with ONE master key. No sockets,
 * no clock, no logging; secrets are wiped by tgl_srtp_wipe. Not thread-safe (one thread per context). */
#ifndef TGL_SRTP_H
#define TGL_SRTP_H
#include "tgl_common.h"

enum { TGL_SRTP_AES128_CM_SHA1_80 = 1, TGL_SRTP_AES128_CM_SHA1_32 = 2 };   /* the numbers of the DTLS SRTP profile ids (RFC 5764) */
#define TGL_SRTP_MAX_SSRC 24                /* audio, video, RTX, and new video streams each time it is switched on again */
#define TGL_SRTP_RTCP_TAG 10
#define TGL_SRTP_MAX_TAG 10
enum { TGL_ERR_SRTP_AUTH = -80, TGL_ERR_SRTP_REPLAY = -81 };   /* a forged / corrupted packet, a repeated or too old one: drop silently */

typedef struct { uint32_t ssrc, roc, rtcp_idx; uint16_t last_seq; uint64_t window; int init; uint32_t used; } tgl_srtp_stream;   /* rtcp_idx: next index to send / highest index received */
typedef struct {
    int profile, rtp_tag;
    uint8_t rtp_key[16], rtp_salt[14], rtp_auth[20];
    uint8_t rtcp_key[16], rtcp_salt[14], rtcp_auth[20];
    tgl_srtp_stream rtp[TGL_SRTP_MAX_SSRC], rtcp[TGL_SRTP_MAX_SSRC];
    int ready;
    uint32_t clock;                             /* orders the streams by last use */
} tgl_srtp;

/* Derivation of the six session values from a 16-byte master key and a 14-byte master salt (exposed for the RFC 3711 B.3 vectors).
 * label: 0 RTP key (16), 1 RTP auth (20), 2 RTP salt (14), 3 RTCP key, 4 RTCP auth, 5 RTCP salt. */
int tgl_srtp_kdf(const uint8_t key[16], const uint8_t salt[14], int label, uint8_t *out, size_t n);
int tgl_srtp_init(tgl_srtp *s, int profile, const uint8_t master_key[16], const uint8_t master_salt[14]);
void tgl_srtp_wipe(tgl_srtp *s);

/* RTP: buf holds the plain packet (n bytes, header + payload) and cap >= n + TGL_SRTP_MAX_TAG; on return *outn is the size
 * with the authentication tag. */
int tgl_srtp_protect(tgl_srtp *s, uint8_t *buf, size_t n, size_t cap, size_t *outn);
/* The reverse, in place: *outn is the plain size. TGL_ERR_PROTO malformed, TGL_ERR_SRTP_AUTH, TGL_ERR_SRTP_REPLAY. State only moves on
 * a packet that authenticated. */
int tgl_srtp_unprotect(tgl_srtp *s, uint8_t *buf, size_t n, size_t *outn);
/* RTCP (compound packets, first 8 bytes stay in clear): cap >= n + 4 + TGL_SRTP_RTCP_TAG. */
int tgl_srtp_protect_rtcp(tgl_srtp *s, uint8_t *buf, size_t n, size_t cap, size_t *outn);
int tgl_srtp_unprotect_rtcp(tgl_srtp *s, uint8_t *buf, size_t n, size_t *outn);

/* Header of an RTP packet (RFC 3550): length of the header including CSRCs and the extension; 0 when malformed. */
size_t tgl_rtp_header_len(const uint8_t *p, size_t n);
#endif
