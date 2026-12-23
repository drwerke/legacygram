/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* ICE agent (RFC 8445, full mode, one component, UDP, regular nomination) with the transports a Telegram call uses (tgcalls "7.0.0",
 * see docs/CALLS.md section 6): host candidates, server-reflexive candidates from STUN servers (RFC 8489), TURN relay candidates
 * (RFC 8656: long-term credentials, Allocate / Refresh / CreatePermission, Send and Data indications) and Telegram REFLECTOR relay
 * candidates (peer_tag framing over UDP; a candidate whose "address" is the host name reflector-<id>-<tag>.reflector).
 *
 * The agent does no I/O: it sends through ops.send, is fed datagrams through tgl_ice_recv and is driven by tgl_ice_tick. That is what lets
 * two agents talk in one process in the tests. Application datagrams (DTLS, SRTP: anything that is not STUN) come out of ops.on_data
 * already de-framed from TURN or the reflector, and go in through tgl_ice_send, which uses the selected pair. Roles: the outgoing side
 * of a call is controlling (as tgcalls NativeNetworkingImpl). Consent / keepalive: a Binding request on the selected pair every 500 ms,
 * each with its own transaction id, so the answers also measure the path; a few other working pairs (relays among them) are probed
 * every 2 s. The controlling side leaves a selected pair that turns out bad (docs/CALLS.md section 6, "leaving a bad path").
 * No logging; the agent never prints an address or a credential. Single thread. */
#ifndef TGL_ICE_H
#define TGL_ICE_H
#include "tgl_stun.h"

#define TGL_ICE_MAX_RELAYS 6
#define TGL_ICE_MAX_STUN 3
#define TGL_ICE_MAX_LOCAL 16
#define TGL_ICE_MAX_REMOTE 24
#define TGL_ICE_MAX_PAIRS 96
#define TGL_ICE_MAX_PERMS 8
#define TGL_ICE_SDP_MAX 240

typedef enum { TGL_ICE_NEW = 0, TGL_ICE_CHECKING, TGL_ICE_CONNECTED, TGL_ICE_DISCONNECTED, TGL_ICE_FAILED } tgl_ice_state;
typedef enum { TGL_CAND_HOST = 0, TGL_CAND_SRFLX, TGL_CAND_PRFLX, TGL_CAND_RELAY } tgl_cand_type;

typedef struct { tgl_addr server; uint8_t id; uint8_t tag12[12]; } tgl_ice_reflector;      /* id: 1-based, the same on both phones */
typedef struct { tgl_addr server; char username[64], password[64]; } tgl_ice_turn;

typedef struct {
    int controlling;
    int p2p;                                       /* 0: relay candidates only (the user forbade peer-to-peer): no host, no srflx, remote ones ignored */
    tgl_addr host[2];                              /* the local address AND bound port of socket 0 (IPv4) and socket 1 (IPv6); fam 0 = no such socket */
    tgl_ice_reflector refl[TGL_ICE_MAX_RELAYS]; int nrefl;
    tgl_ice_turn turn[TGL_ICE_MAX_RELAYS]; int nturn;
    tgl_addr stun[TGL_ICE_MAX_STUN]; int nstun;
    int fail_ms;                                   /* never connected, or disconnected, for this long: FAILED (default 25000) */
} tgl_ice_config;

typedef struct {
    void *ctx;
    /* Sends one datagram from local socket `sock` (0 = IPv4, 1 = IPv6) to a plain IP address. Errors are ignored: UDP is lossy. */
    void (*send)(void *ctx, int sock, const tgl_addr *to, const uint8_t *p, size_t n);
    /* A new local candidate, as the SDP line the signalling carries ("candidate:..."). */
    void (*on_candidate)(void *ctx, const char *sdp);
    /* A non-STUN datagram from the peer (DTLS or SRTP), after removing TURN / reflector framing. */
    void (*on_data)(void *ctx, const uint8_t *p, size_t n);
} tgl_ice_ops;

typedef struct tgl_ice tgl_ice;
tgl_ice *tgl_ice_new(const tgl_ice_config *cfg, const tgl_ice_ops *ops);   /* NULL on error or no memory */
void tgl_ice_free(tgl_ice *ice);                                           /* wipes the credentials */
const char *tgl_ice_ufrag(const tgl_ice *ice);
const char *tgl_ice_pwd(const tgl_ice *ice);
/* Starts gathering (host candidates are announced now; servers are contacted by tgl_ice_tick). */
void tgl_ice_start(tgl_ice *ice, int64_t now_ms);
/* The peer's credentials from InitialSetup. Once only; TGL_ERR_ARG on a second call or a bad length. */
int tgl_ice_set_remote(tgl_ice *ice, const char *ufrag, const char *pwd, int64_t now_ms);
/* One SDP candidate line of the peer. Unsupported ones (TCP, host names that are not reflectors, unknown types) are ignored: TGL_OK. */
int tgl_ice_add_remote(tgl_ice *ice, const char *sdp, int64_t now_ms);
void tgl_ice_recv(tgl_ice *ice, int sock, const tgl_addr *from, const uint8_t *p, size_t n, int64_t now_ms);
void tgl_ice_tick(tgl_ice *ice, int64_t now_ms);
/* Application data through the selected pair (or the best verified pair while none is selected). TGL_ERR_NET when there is no path yet. */
int tgl_ice_send(tgl_ice *ice, const uint8_t *p, size_t n, int64_t now_ms);

/* 1 when tgl_ice_send would have a path right now (a selected pair, or a verified one). */
int tgl_ice_can_send(tgl_ice *ice, int64_t now_ms);
tgl_ice_state tgl_ice_get_state(const tgl_ice *ice);
int tgl_ice_selected(const tgl_ice *ice, tgl_cand_type *local, tgl_cand_type *remote, int *via_reflector);  /* 1 when a pair is selected */
/* Counters for the call diagnostics (numbers only). */
typedef struct { unsigned pair_switches, consent_sent, consent_fail, turn_refresh, perm_refresh, answers;
                 unsigned pairs, last_switch_ms, data_unknown;                        /* switch time: ms after the start, 0 = none */
                 unsigned quality_switches, quality_reason, quality_loss_pct;
                 unsigned shunned; } tgl_ice_stats;  /* TGL_ICE_BAD_*, loss seen before the last one */
enum { TGL_ICE_BAD_NONE = 0, TGL_ICE_BAD_CHECKS, TGL_ICE_BAD_PEER_LOSS, TGL_ICE_BAD_IN_LOSS, TGL_ICE_BAD_SILENT, TGL_ICE_BAD_MUTE };
/* What the media layer sees of the current path. It cannot judge alone what STUN answers show, and the other way round. */
typedef struct {
    int peer_loss_pct;      /* sustained loss of OUR voice in the peer's reports, 0 = none sustained */
    int in_loss_pct;        /* sustained loss of the peer's voice, 0 = none sustained */
    int in_silent;          /* the peer is not muted and its voice has stopped */
    int in_quiet_ms;        /* how long an unmuted peer that was heard has now been quiet, 0 = it is not */
    int rtcp_silent;        /* a peer that sent RTCP (or reported on our voice) regularly has stopped */
    int loss_now_pct;       /* the latest figure, whether sustained or not */
} tgl_ice_media;
void tgl_ice_media_hint(tgl_ice *ice, const tgl_ice_media *m);
void tgl_ice_stats_get(const tgl_ice *ice, tgl_ice_stats *out);
/* Test hooks / diagnostics without addresses. */
int tgl_ice_nlocal(const tgl_ice *ice);
int tgl_ice_nremote(const tgl_ice *ice);
int tgl_ice_local_text(const tgl_ice *ice, int i, char *out, size_t cap);   /* the SDP line of local candidate i */
#endif
