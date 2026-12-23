/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The network layer of a one-to-one call (phase 2): UDP sockets, ICE (tgl_ice), DTLS (tgl_dtls) and SRTP (tgl_srtp) on ONE 5-tuple,
 * demultiplexed as RFC 7983 says (first byte 0..3 STUN, 20..63 DTLS, 128..191 RTP / RTCP). It plugs into the call manager as a
 * tgl_callmedia (tgl_callnet_media): start() reads the connections of phoneCall (reflectors with peer_tag, TURN / STUN servers), sends
 * InitialSetup (ICE ufrag / pwd, sha-256 DTLS fingerprint, setup actpass or passive) and our candidates as Candidates messages; the peer's
 * InitialSetup and candidates come back through on_signal. tick() is the only thing that does I/O: it polls the sockets without waiting,
 * so the client thread calls it often (every 20 ms during a call). Phase 3 (audio) gets the interface at the bottom: send_rtp / on_rtp,
 * the state, and the signalling messages it has to answer (NegotiateChannels). No audio is produced or consumed here. Single thread.
 * Nothing is logged: no address, key or content ever leaves through a log. */
#ifndef TGL_CALLNET_H
#define TGL_CALLNET_H
#include "tgl_callmgr.h"
#include "tgl_ice.h"

typedef struct tgl_callnet tgl_callnet;

typedef struct {
    uint8_t pt; int marker; uint16_t seq; uint32_t ts, ssrc;
    const uint8_t *payload; size_t payload_n;                   /* padding already removed */
    uint16_t ext_profile; const uint8_t *ext; size_t ext_n;     /* header extension elements (RFC 8285), ext_n multiple of 4, ext NULL when absent */
} tgl_rtp_packet;
int tgl_rtp_parse(const uint8_t *p, size_t n, tgl_rtp_packet *out);                      /* TGL_ERR_PROTO when malformed */
int tgl_rtp_build(const tgl_rtp_packet *in, uint8_t *out, size_t cap, size_t *n);        /* CSRC list is never written */

/* RFC 7983 */
typedef enum { TGL_DEMUX_OTHER = 0, TGL_DEMUX_STUN, TGL_DEMUX_DTLS, TGL_DEMUX_RTP, TGL_DEMUX_RTCP } tgl_demux_kind;
tgl_demux_kind tgl_demux(const uint8_t *p, size_t n);

typedef struct {
    void *ctx;
    void (*on_rtp)(void *ctx, const tgl_rtp_packet *pkt);                 /* an authenticated, decrypted RTP packet (pointers valid during the call) */
    void (*on_rtcp)(void *ctx, const uint8_t *pkt, size_t n);             /* an authenticated, decrypted compound RTCP packet */
    void (*on_state)(void *ctx, int tgl_net_state);                       /* TGL_NET_*: whenever it changes */
    void (*on_message)(void *ctx, const tgl_sig_msg *msg);                /* NegotiateChannels and MediaState of the peer, for phase 3 */
    int (*send_signal)(void *ctx, const tgl_sig_msg *msg);                /* optional: replaces tgl_callmgr_send_message (tests) */
} tgl_callnet_cb;

typedef struct {
    const char *bind_ip;          /* NULL: any address, and the address of the default route is advertised (tests: "127.0.0.1" for both) */
    int enable_ipv6;              /* default 0 in the zero-initialized struct: tests stay on IPv4; the app sets 1 */
    int fail_ms;                  /* never connected for this long: FAILED (0 = 25000) */
    int (*test_lose)(void *ctx, int to_port);   /* tests only: 1 = this outgoing datagram is lost on the way */
    void *test_ctx;
} tgl_callnet_opts;

tgl_callnet *tgl_callnet_new(const tgl_callnet_cb *cb, const tgl_callnet_opts *opts);   /* NULL on no memory */
void tgl_callnet_free(tgl_callnet *n);
/* The plug point for tgl_callmgr_set_media: fills *out (ctx = n). */
void tgl_callnet_media(tgl_callnet *n, tgl_callmedia *out);

/* --- phase 3 interface --- */
/* Our RTP SSRC (announced in NegotiateChannels). Required before send_rtp. */
void tgl_callnet_set_ssrc(tgl_callnet *n, uint32_t ssrc);
/* Builds the RTP header (V=2, our SSRC, next sequence number), protects (SRTP) and sends through the selected path. ext / ext_len: optional
 * header extension elements as negotiated, profile 0xBEDE (RFC 8285 one-byte) when ext_len is a multiple of 4. TGL_ERR_NET when media cannot flow yet. */
int tgl_callnet_send_rtp(tgl_callnet *n, const uint8_t *payload, size_t len, uint8_t pt, uint32_t ts, int marker, const uint8_t *ext, size_t ext_len, int64_t now_ms);
/* The same for another stream of ours (video, its retransmissions): the caller numbers its packets itself. */
int tgl_callnet_send_rtp_as(tgl_callnet *n, uint32_t ssrc, uint16_t seq, const uint8_t *payload, size_t len, uint8_t pt, uint32_t ts, int marker,
                            const uint8_t *ext, size_t ext_len, int64_t now_ms);
int tgl_callnet_send_rtcp(tgl_callnet *n, const uint8_t *rtcp, size_t len, int64_t now_ms);   /* a plain compound RTCP packet */
int tgl_callnet_state(const tgl_callnet *n);                                                    /* TGL_NET_* */
/* Polled descriptors (for a select / poll that wants to wake on traffic); returns the count. */
int tgl_callnet_fds(const tgl_callnet *n, int *fds, int max);
typedef struct { unsigned rtp_in, rtp_out, rtcp_in, drop_auth, drop_replay, drop_other, dtls_in, stun_in, drop_early, ready; } tgl_callnet_stats;
void tgl_callnet_stats_get(const tgl_callnet *n, tgl_callnet_stats *out);
/* What the media layer sees of the current path (tgl_ice_media in tgl_ice.h). */
void tgl_callnet_media_hint(tgl_callnet *c, const tgl_ice_media *m);
void tgl_callnet_ice_stats(const tgl_callnet *n, tgl_ice_stats *out);
/* Split step for a media thread: pump = all I/O (sockets, ICE, DTLS, SRTP, state; returns TGL_CALLMEDIA_*), flush_signals = send the candidates
 * (client thread only). The tgl_callmedia tick does both. */
int tgl_callnet_pump(tgl_callnet *n, int64_t now_ms);
void tgl_callnet_flush_signals(tgl_callnet *n);
/* Test hook: the selected path, as tgl_ice_selected. */
int tgl_callnet_selected(const tgl_callnet *n, int *local_type, int *remote_type, int *via_reflector);
#endif
