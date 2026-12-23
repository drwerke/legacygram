/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Signalling core for one-to-one Telegram calls (phone.* methods). No sockets, no audio, no UI, no clocks:
 * every function takes "now" (ms, any monotonic base) and writes the serialized request into a tgl_wbuf that the
 * caller sends through the normal session. Updates are fed in as decoded tgl_value objects.
 * Spec: https://core.telegram.org/api/end-to-end/voice-calls (DH, g_a_hash, fingerprint, emoji),
 *       https://core.telegram.org/api/calls (phoneCallProtocol, connections, signalling).
 * Secrets (DH exponents, key) live only inside tgl_call and are wiped on every terminal state and by tgl_call_wipe.
 * Nothing here logs. One tgl_call per call; the caller routes updates by call id (tgl_call_id). Not thread-safe: use one tgl_call from the client thread only. */
#ifndef TGL_CALL_H
#define TGL_CALL_H
#include "tgl_schema.h"
#include "tgl_crypto.h"
#include "tgl_call_emoji.h"

enum { TGL_ERR_UNSUPPORTED_VERSION = -61 };   /* no library version in common with the peer */

typedef enum {
    TGL_CALL_IDLE = 0,
    TGL_CALL_OUTGOING,     /* phone.requestCall built, no reply yet */
    TGL_CALL_RINGING,      /* phoneCallWaiting with receive_date: the peer device got it and rings */
    TGL_CALL_INCOMING,     /* phoneCallRequested received; phone.receivedCall to send; waiting for the user */
    TGL_CALL_ACCEPTING,    /* incoming: phone.acceptCall built, waiting for the final phoneCall */
    TGL_CALL_ACCEPTED,     /* outgoing: phoneCallAccepted received, phone.confirmCall built */
    TGL_CALL_CONFIRMED,    /* key verified both sides, connections known: media may start */
    TGL_CALL_DISCARDED,    /* ended: hangup / disconnect / peer discarded */
    TGL_CALL_BUSY,         /* ended: peer busy */
    TGL_CALL_MISSED,       /* ended: not answered (timeout or peer cancelled) */
    TGL_CALL_FAILED        /* ended: security check failed or malformed data (a discardCall is produced when possible) */
} tgl_call_state;

typedef enum {                 /* phoneCallDiscardReason */
    TGL_CALL_REASON_MISSED = 0, TGL_CALL_REASON_DISCONNECT, TGL_CALL_REASON_HANGUP, TGL_CALL_REASON_BUSY
} tgl_call_reason;

enum {                         /* *act bit mask returned by handle/tick */
    TGL_CALL_ACT_SEND = 1,     /* a request was written to req: send it */
    TGL_CALL_ACT_STATE = 2,    /* state changed */
    TGL_CALL_ACT_KEY = 4,      /* key and connections are final */
    TGL_CALL_ACT_END = 8,      /* terminal state reached */
    TGL_CALL_ACT_SIGNAL = 16   /* a signalling packet is waiting (tgl_call_signal_pop) */
};

/* Timeouts from phone.getCallConfig (DataJSON). Default values are ASSUMPTIONS taken from official clients. */
/* A 7.0.0 peer never repeats a signalling message, so the queue is deep: a burst of candidates must not push its offer out. */
#define TGL_CALL_SIG_QUEUE 96

typedef struct { int receive_timeout_ms, ring_timeout_ms, connect_timeout_ms, packet_timeout_ms; } tgl_call_config;
void tgl_call_config_default(tgl_call_config *cfg);
/* Reads call_receive_timeout_ms, call_ring_timeout_ms, call_connect_timeout_ms, call_packet_timeout_ms from the JSON
 * text of the DataJSON; missing/absurd values keep the current ones. Accepts the dataJSON object too. */
int tgl_call_config_parse(tgl_call_config *cfg, const char *json, size_t n);
int tgl_call_config_from_value(tgl_call_config *cfg, const tgl_value *data_json);

/* ---- plain requests ---- */
int tgl_call_build_get_call_config(const tgl_schema *s, tgl_wbuf *req);
int tgl_call_build_get_dh_config(const tgl_schema *s, int version, tgl_wbuf *req);

/* DH parameters (messages.getDhConfig): validated with tgl_dh_check_params, never trusted unchecked. */
typedef struct { uint8_t prime[256]; int g; int version; uint8_t random[256]; int have_random; int valid; } tgl_call_dh;
/* v: messages.dhConfig (full) or dhConfigNotModified (only refreshes random; needs an earlier valid config). */
int tgl_call_dh_from_value(tgl_call_dh *dh, const tgl_value *v);

#define TGL_CALL_MAX_CONN 8
#define TGL_CALL_MAX_VERS 8
typedef struct {
    int webrtc;                /* phoneConnectionWebrtc (turn/stun) versus phoneConnection (reflector) */
    int tcp, turn, stun;
    int64_t id;
    char ip[48], ipv6[48];
    int port;
    uint8_t peer_tag[32]; int peer_tag_len;   /* reflector peer_tag (phoneConnection) */
    char username[64], password[64];          /* TURN credentials (webrtc); sensitive */
} tgl_call_conn;

typedef struct {
    tgl_call_state state;
    const tgl_schema *schema;
    tgl_call_config cfg;
    tgl_call_dh dh;
    int outgoing, video, bound;
    int64_t id, access_hash, peer_id;
    int32_t random_id;
    int64_t t_state_ms, t_start_ms, t_confirm_ms, t_connected_ms;
    int connected;
    int32_t start_date, duration;
    int need_rating, need_debug, discard_reason;   /* discard_reason: tgl_call_reason or -1 */
    /* our protocol announcement */
    int min_layer, max_layer, nvers; char versions[TGL_CALL_MAX_VERS][16];
    /* the version both sides use (set when the exchange allows it) and the server's custom parameters (JSON, "" if none) */
    char sel_version[16]; char custom[512]; int p2p_allowed, version_mismatch;
    /* the peer's */
    int peer_min_layer, peer_max_layer, peer_nvers; char peer_versions[TGL_CALL_MAX_VERS][16];
    /* secrets */
    uint8_t x[256];            /* own DH exponent (a for the caller, b for the callee) */
    uint8_t g_a[256], g_b[256];
    uint8_t g_a_hash[32];
    uint8_t key[256];
    uint64_t key_fingerprint;
    int have_key;
    tgl_call_conn conn[TGL_CALL_MAX_CONN]; int nconn;
    uint8_t *sig[TGL_CALL_SIG_QUEUE]; size_t sig_n[TGL_CALL_SIG_QUEUE]; int sig_head, sig_count;
    unsigned sig_dropped;                /* packets lost to a full queue: the peer never repeats them */
} tgl_call;

void tgl_call_init(tgl_call *c, const tgl_schema *s, const tgl_call_config *cfg, const tgl_call_dh *dh);
void tgl_call_wipe(tgl_call *c);    /* wipes secrets and drops queued signalling; the state is kept */
void tgl_call_free(tgl_call *c);    /* wipe + free; back to IDLE */
/* Announced protocol. Default: min 65, max 92 (as every official client), {"7.0.0"}: the oldest tgcalls version that official clients still
 * register and the one with the simplest signalling (docs/CALLS.md). The caller confirms with the FIRST of its own versions that the
 * peer also lists; none in common ends the call (FAILED, version_mismatch = 1). The callee uses library_versions[0] of the final
 * phoneCall and fails the same way if it is not one of ours. */
int tgl_call_set_protocol(tgl_call *c, int min_layer, int max_layer, const char *const *versions, int n);
int tgl_call_peer_supports(const tgl_call *c, const char *version);

/* ---- outgoing ---- */
/* phone.requestCall with g_a_hash = SHA256(g_a). */
int tgl_call_request(tgl_call *c, int64_t user_id, int64_t access_hash, int video, int64_t now_ms, tgl_wbuf *req);
/* ---- incoming ---- */
/* After INCOMING: phone.acceptCall with g_b. */
int tgl_call_accept(tgl_call *c, int64_t now_ms, tgl_wbuf *req);
/* ---- both ---- */
/* phone.discardCall; also moves the state (missed->MISSED, busy->BUSY, else DISCARDED). Works from any non-ended
 * state that has an id; OUTGOING without id (reply not yet received) cannot be discarded: returns TGL_ERR_ARG. */
int tgl_call_discard(tgl_call *c, tgl_call_reason reason, int64_t now_ms, tgl_wbuf *req);
/* v: PhoneCall, phone.PhoneCall (reply of requestCall/acceptCall/confirmCall) or updatePhoneCall. Updates for another
 * call id and duplicates are ignored (act = 0, TGL_OK). A security failure returns TGL_ERR_SECURITY, state FAILED, and
 * (when the id is known) a discardCall in req with TGL_CALL_ACT_SEND. */
int tgl_call_handle(tgl_call *c, const tgl_value *v, int64_t now_ms, tgl_wbuf *req, int *act);
/* Timeouts. */
int tgl_call_tick(tgl_call *c, int64_t now_ms, tgl_wbuf *req, int *act);
void tgl_call_set_connected(tgl_call *c, int64_t now_ms);   /* media is flowing: stops the connect timeout */

/* ---- signalling data ---- */
int tgl_call_build_signal(tgl_call *c, const void *data, size_t n, tgl_wbuf *req);   /* phone.sendSignalingData */
/* updatePhoneCallSignalingData for this call: queued (max 16 packets of <= 128 KiB). */
int tgl_call_handle_signal(tgl_call *c, const tgl_value *update, int *act);
int tgl_call_signal_pop(tgl_call *c, uint8_t **data, size_t *n);    /* 1 = popped (free() it), 0 = empty */

/* ---- key material ---- */
int64_t tgl_call_id(const tgl_call *c);
const uint8_t *tgl_call_key(const tgl_call *c);          /* 256 bytes, NULL if no key yet */
int tgl_call_key_fingerprint(const uint8_t key[256], uint64_t *fp);   /* bytes 12..19 of SHA1(key), little-endian */
/* Emoji indexes (each < 333): SHA256(key || g_a); four 8-byte chunks, big-endian, first byte & 0x7F, modulo 333.
 * Confirmed by https://core.telegram.org/api/end-to-end/video-calls (SHA256(key || g_a)) and /group-calls (chunks, clear the top
 * bit of each chunk's first byte, big-endian, modulo the table length); the glyphs are in tgl_call_emoji.h. */

int tgl_call_emoji_indexes(const uint8_t key[256], const uint8_t g_a[256], uint16_t idx[4]);
int tgl_call_emoji(const tgl_call *c, uint16_t idx[4]);
#endif
