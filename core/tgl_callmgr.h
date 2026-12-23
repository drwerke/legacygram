/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Call manager: owns THE one call of the app (a second one is answered "busy"), routes updatePhoneCall and
 * updatePhoneCallSignalingData to it by call id, runs the phone.* requests through a blocking rpc callback, fetches
 * messages.getDhConfig / phone.getCallConfig lazily, keeps the signalling cipher (tgl_callsig) and is the plug point for the
 * media layer of phases 2 and 3 (struct tgl_callmedia below). No sockets, no clocks (every function takes "now" in ms on any
 * monotonic base), no logging, no UI. Thread rules: ONE thread (the client thread) calls everything, with one exception: nothing.
 *
 * Re-entrancy: tgl_client_call may deliver updates while a request is in flight. tgl_callmgr_on_updates therefore only copies the
 * interesting update into a small inbox; everything is processed by tgl_callmgr_step, at a moment the manager chose. Likewise the
 * rpc callback is only ever invoked from tgl_callmgr_step / _start / _accept / _hangup.
 *
 * Life cycle seen by the UI (tgl_callmgr_info.phase):
 *   outgoing: CALLING -> RINGING_OUT -> CONNECTING -> ACTIVE -> ENDED
 *   incoming: RINGING_IN -> CONNECTING -> ACTIVE -> ENDED
 * ENDED stays until the next call starts (the UI reads cause / duration once); a new call may start from ENDED at any time.
 * Without a media layer CONNECTING lasts until the connect timeout (30 s by default) and the call ends with cause NO_MEDIA. */
#ifndef TGL_CALLMGR_H
#define TGL_CALLMGR_H
#include "tgl_call.h"
#include "tgl_callsig.h"

enum { TGL_ERR_CALL_BUSY = -70, TGL_ERR_CALL_STATE = -71 };

/* Blocking request on the client thread. Returns TGL_OK with *out (free with tgl_value_free) or an error; for TGL_ERR_RPC err holds the
 * server's message ("PARTICIPANT_VERSION_OUTDATED"), otherwise "". */
typedef int (*tgl_callmgr_rpc_fn)(void *ctx, const tgl_wbuf *req, int timeout_ms, tgl_value **out, char *err, size_t errn);

typedef enum { TGL_CM_IDLE = 0, TGL_CM_CALLING, TGL_CM_RINGING_OUT, TGL_CM_RINGING_IN, TGL_CM_CONNECTING, TGL_CM_ACTIVE, TGL_CM_ENDED } tgl_cm_phase;
typedef enum {
    TGL_CM_END_NONE = 0,
    TGL_CM_END_LOCAL_HANGUP,   /* we hung up (or cancelled an outgoing call) */
    TGL_CM_END_DECLINED,       /* we declined an incoming call */
    TGL_CM_END_REMOTE_HANGUP,  /* the other side hung up or declined */
    TGL_CM_END_MISSED,         /* nobody answered in time (either direction) */
    TGL_CM_END_BUSY,           /* the other side is in a call */
    TGL_CM_END_FAILED,         /* security check or malformed data */
    TGL_CM_END_UNSUPPORTED,    /* no library version in common, or the server said PARTICIPANT_VERSION_OUTDATED */
    TGL_CM_END_PRIVACY,        /* USER_PRIVACY_RESTRICTED / USER_IS_BLOCKED */
    TGL_CM_END_NETWORK,        /* no connection, rpc failure or media connect timeout */
    TGL_CM_END_NO_MEDIA        /* signalling worked but this build has no media layer yet */
} tgl_cm_end;

/* Numbers only: how the signalling of the current (or last) call fared. A 7.0.0 peer never repeats a message. */
typedef struct {
    unsigned received, rejected, dropped, send_failed;   /* dropped: a queue of ours was full; send_failed: failed attempts */
    unsigned sent, resent, acked;                        /* messages given to the server, further attempts, confirmed by it */
    unsigned duplicate, unparsed, gave_up;               /* a repeated packet, an unknown message, a send abandoned */
} tgl_callmgr_sig_stats;

typedef struct {
    tgl_cm_phase phase;
    int outgoing, video;
    int64_t peer_id, call_id;
    int have_emoji; uint16_t emoji[4];     /* key verification emoji, valid from CONNECTING on */
    int muted, peer_muted;
    int low_battery, peer_low_battery;     /* MediaState both ways */
    int camera, peer_camera;               /* our camera is on; the peer said its camera is on */
    int net_state;                         /* TGL_NET_*, meaningful in CONNECTING and ACTIVE */
    tgl_cm_end cause;                      /* ENDED */
    int duration_s;                        /* ACTIVE / ENDED: seconds of talking time */
    int elapsed_s;                         /* seconds since the call began (any phase), for the UI; 0 when idle */
    unsigned rev;                          /* changes whenever anything above changes */
} tgl_callmgr_info;

/* ---- media plug point (phases 2 and 3) ---- */
typedef struct {
    int64_t call_id;
    int outgoing, video, p2p_allowed;
    const uint8_t *key;                    /* 256 bytes, valid only during start(): copy what you need, wipe your copy */
    const char *version;                   /* the library version that was agreed: "7.0.0" */
    const char *custom_parameters;         /* DataJSON text from the server, "" if none (e.g. network_kcp_experiment) */
    const tgl_call_conn *conn; int nconn;  /* reflectors (phoneConnection) and TURN/STUN servers (phoneConnectionWebrtc) */
} tgl_callmedia_params;

typedef struct tgl_callmgr tgl_callmgr;
typedef struct {
    void *ctx;
    /* The call is confirmed and the key is final. Returns TGL_OK, or an error that ends the call. Send InitialSetup with
     * tgl_callmgr_send_message from here or from tick(). */
    int (*start)(void *ctx, tgl_callmgr *m, const tgl_callmedia_params *p, int64_t now_ms);
    /* A packet of the other side that opened and parsed correctly. msg is NULL when the JSON was not one of the four known
     * messages (raw / n still hold the plaintext). Called from tgl_callmgr_step. */
    void (*on_signal)(void *ctx, tgl_callmgr *m, const tgl_sig_msg *msg, const uint8_t *raw, size_t n);
    /* Called every step while the call is confirmed. Returns TGL_CALLMEDIA_CONNECTING, _CONNECTED (media flows: stops the connect
     * timeout and starts the talking clock) or _FAILED (ends the call with cause NETWORK). */
    int (*tick)(void *ctx, tgl_callmgr *m, int64_t now_ms);
    void (*set_muted)(void *ctx, int muted);
    void (*stop)(void *ctx);               /* once, after start(), whenever the call ends; the key must be gone afterwards */
    /* Optional: the network state for the call screen, TGL_NET_* below (a call that was connected and lost its path reports RECONNECTING while
     * tick() keeps answering CONNECTED: the talking clock does not restart). NULL = derived from tick(). */
    int (*net_state)(void *ctx);
    /* Optional: the user turned the camera on or off (before start() too, for a call that begins with video). */
    void (*set_video)(void *ctx, int on);
} tgl_callmedia;
enum { TGL_NET_CONNECTING = 0, TGL_NET_CONNECTED = 1, TGL_NET_RECONNECTING = 2, TGL_NET_FAILED = 3, TGL_NET_WEAK = 4 /* connected, but a sixth or more of the audio is lost or concealed */ };
enum { TGL_CALLMEDIA_CONNECTING = 0, TGL_CALLMEDIA_CONNECTED = 1, TGL_CALLMEDIA_FAILED = -1 };

tgl_callmgr *tgl_callmgr_new(const tgl_schema *schema, tgl_callmgr_rpc_fn rpc, void *rpc_ctx);
void tgl_callmgr_free(tgl_callmgr *m);                       /* wipes everything; an active call is dropped WITHOUT telling the server */
void tgl_callmgr_set_media(tgl_callmgr *m, const tgl_callmedia *media);     /* NULL = none (the default); copied */
/* Library versions announced and accepted (default {"7.0.0"}). Only before the first call. */
int tgl_callmgr_set_versions(tgl_callmgr *m, const char *const *versions, int n);

/* Feeds a decoded Updates / updateShort / update object (only updatePhoneCall and updatePhoneCallSignalingData are taken, the rest
 * is ignored); the value is copied. Safe to call from inside the rpc callback. */
void tgl_callmgr_on_updates(tgl_callmgr *m, const tgl_value *updates);

/* Processes the inbox, runs due requests and timers, forwards signalling. Call at least every 250 ms while a call exists, and
 * after every poll of the connection; cheap when idle. Returns 1 when tgl_callmgr_info changed since the last call, else 0. */
int tgl_callmgr_step(tgl_callmgr *m, int64_t now_ms);

/* Local actions. All are blocking-rpc based and return when the request is done. */
int tgl_callmgr_start(tgl_callmgr *m, int64_t user_id, int64_t access_hash, int video, int64_t now_ms);   /* TGL_ERR_CALL_BUSY when a call exists */
int tgl_callmgr_accept(tgl_callmgr *m, int64_t now_ms);          /* TGL_ERR_CALL_STATE unless RINGING_IN */
int tgl_callmgr_hangup(tgl_callmgr *m, int64_t now_ms);          /* decline when RINGING_IN, cancel when outgoing, hang up otherwise */
int tgl_callmgr_set_muted(tgl_callmgr *m, int muted, int64_t now_ms);
/* Camera on or off (kept and told to the peer in MediaState, with the rotation in degrees it has to apply). Also for the call that
 * is just being placed or answered. */
int tgl_callmgr_set_video(tgl_callmgr *m, int on, int rotation, int64_t now_ms);
int tgl_callmgr_set_low_battery(tgl_callmgr *m, int low, int64_t now_ms);   /* told to the peer in MediaState (the peer shows "battery is low") */

/* For the media layer */
int tgl_callmgr_send_message(tgl_callmgr *m, const tgl_sig_msg *msg);                 /* build + seal + phone.sendSignalingData (queued) */
void tgl_callmgr_get(const tgl_callmgr *m, int64_t now_ms, tgl_callmgr_info *out);
void tgl_callmgr_sig_stats_get(const tgl_callmgr *m, tgl_callmgr_sig_stats *out);
const char *tgl_cm_end_name(tgl_cm_end e);                       /* short English identifier, for tests and diagnostics (never shown) */
#endif
