/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Call signalling channel (library version "7.0.0", "V1" framing of tgcalls): everything the two phones tell each other after the
 * key exchange travels as the opaque `data` of phone.sendSignalingData / updatePhoneCallSignalingData. This file does two jobs and
 * nothing else: (1) seal / open one packet with the call key (msg_key, AES-256-CTR, sequence number, replay window) and
 * (2) build / parse the four JSON messages (InitialSetup, NegotiateChannels, Candidates, MediaState). No sockets, no clock, no
 * logging; secrets are only the call key copy inside tgl_callsig, wiped by tgl_callsig_wipe.
 * Specification and sources: docs/CALLS.md (every rule below carries its tgcalls file and lines there).
 *
 * Packet layout (V1, no resend or ack layer, no compression, no SCTP):
 *     msg_key[16] || AES-CTR( seq[4, big endian] || payload )
 *     msg_key  = SHA256( key[88+x .. 88+x+32] || seq || payload )[8 .. 24]
 *     AES key/iv from SHA256(msg_key || key[x..x+36]) and SHA256(key[40+x..40+x+36] || msg_key)  (tgl_callsig_kdf)
 *     x = 128 + (8 if the SENDER is the callee else 0)   -> each direction has its own key, a reflected packet never verifies.
 * The receiver rejects a bad msg_key before it looks at the sequence number, then rejects a counter already seen or older than the
 * 64 newest. The first packet of a sender has seq 1.
 * Thread rules: one tgl_callsig per call, used from the client thread only. */
#ifndef TGL_CALLSIG_H
#define TGL_CALLSIG_H
#include "tgl_common.h"
#include "tgl_crypto.h"

enum { TGL_ERR_REPLAY = -60 };            /* a valid packet that was already seen, or is older than the replay window: just drop it */

#define TGL_CALLSIG_OVERHEAD 20           /* msg_key + seq */
#define TGL_CALLSIG_MAX_PLAIN (16 * 1024) /* kMaxSignalingPacketSize of tgcalls EncryptedConnection */
#define TGL_CALLSIG_MAX_PACKET (128 * 1024)   /* kMaxIncomingPacketSize: larger packets are not even decrypted */
#define TGL_CALLSIG_WINDOW 64

typedef struct {
    uint8_t key[256];          /* copy of the call key */
    int outgoing;              /* 1 = we are the caller */
    int ready;
    uint32_t counter;          /* last seq used for sending */
    uint32_t last_open;        /* counter of the last packet that opened: tells in which order the peer wrote its messages */
    uint32_t seen[TGL_CALLSIG_WINDOW + 2]; int nseen;      /* sorted, all within the window of the largest */
} tgl_callsig;

int tgl_callsig_init(tgl_callsig *s, const uint8_t key[256], int outgoing);
void tgl_callsig_wipe(tgl_callsig *s);

/* Derives the AES key (32) and iv (16) for one packet. x = 0 / 8 (+128 for signalling). Exposed for the test vectors. */
int tgl_callsig_kdf(const uint8_t key[256], const uint8_t msg_key[16], int x, uint8_t aes_key[32], uint8_t iv[16]);
/* Seals payload (1 .. TGL_CALLSIG_MAX_PLAIN bytes) into out (needs n + TGL_CALLSIG_OVERHEAD). */
int tgl_callsig_seal(tgl_callsig *s, const uint8_t *payload, size_t n, uint8_t *out, size_t cap, size_t *outn);
/* Same with an explicit sequence number and without touching the counter (test vectors). */
int tgl_callsig_seal_seq(const tgl_callsig *s, uint32_t seq, const uint8_t *payload, size_t n, uint8_t *out, size_t cap, size_t *outn);
/* Opens a packet. TGL_ERR_PROTO: wrong size. TGL_ERR_SECURITY: msg_key does not verify (forged, corrupted or wrong key).
 * TGL_ERR_REPLAY: genuine but repeated or too old. The window only advances on a genuine packet. */
int tgl_callsig_open(tgl_callsig *s, const uint8_t *pkt, size_t n, uint8_t *out, size_t cap, size_t *outn);

/* ---- messages (JSON, as tgcalls signaling::Message::serialize) ---- */
typedef enum { TGL_SIG_NONE = 0, TGL_SIG_INITIAL_SETUP, TGL_SIG_NEGOTIATE, TGL_SIG_CANDIDATES, TGL_SIG_MEDIA_STATE } tgl_sig_type;
typedef enum { TGL_SIG_VIDEO_INACTIVE = 0, TGL_SIG_VIDEO_SUSPENDED, TGL_SIG_VIDEO_ACTIVE } tgl_sig_video_state;

#define TGL_SIG_MAX_FP 4
#define TGL_SIG_MAX_CAND 8
#define TGL_SIG_CAND_LEN 240
typedef struct { char hash[16], setup[16], fingerprint[160]; } tgl_sig_fp;     /* "sha-256", "actpass"|"passive"|"active", "AB:CD:..." */

typedef struct {
    tgl_sig_type type;
    uint32_t seq;              /* received messages only: the sender's packet counter, 0 = unknown */
    /* InitialSetup: ICE credentials and the DTLS fingerprint(s) of the sender (filled by phase 2) */
    char ufrag[64], pwd[128];
    int renomination;
    int nfp; tgl_sig_fp fp[TGL_SIG_MAX_FP];
    /* NegotiateChannels: the media description is kept as the JSON text of the "contents" array, parsed by phase 3 */
    uint32_t exchange_id;
    char *contents; size_t contents_n;        /* owned (malloc, NUL terminated); NULL = no "contents" */
    /* Candidates: one SDP candidate line each ("candidate:... "), extra ones beyond TGL_SIG_MAX_CAND are ignored */
    int ncand; char cand[TGL_SIG_MAX_CAND][TGL_SIG_CAND_LEN];
    /* MediaState */
    int muted, low_battery, video_state, screencast_state, video_rotation;   /* rotation 0/90/180/270 */
} tgl_sig_msg;

void tgl_sig_init(tgl_sig_msg *m, tgl_sig_type type);
void tgl_sig_free(tgl_sig_msg *m);                                   /* frees contents; the struct can be reused */
/* Serializes with the key order and separators of tgcalls (json11::Json::dump): keys sorted, ", " and ": ". */
int tgl_sig_build(const tgl_sig_msg *m, uint8_t *out, size_t cap, size_t *outn);
/* Strict where tgcalls is strict (missing ufrag / pwd / fingerprints / candidates, wrong types); unknown "@type" or keys are
 * errors / ignored as there. TGL_ERR_PROTO on any failure (m is left empty). */
int tgl_sig_parse(const uint8_t *in, size_t n, tgl_sig_msg *m);

/* ---- NegotiateChannels contents (the media descriptions) ----
 * Wire shape (tgcalls signaling::MediaContent, keys sorted as json11 does): {"payloadTypes": [{"channels": 2, "clockrate": 48000,
 * "feedbackTypes": [{"subtype": "", "type": "transport-cc"}], "id": 111, "name": "opus", "parameters": {"minptime": "10",
 * "useinbandfec": "1"}}], "rtpExtensions": [{"id": 2, "uri": "..."}], "ssrc": "123456", "type": "audio"}. */
#define TGL_SIG_MAX_CONTENTS 4
#define TGL_SIG_MAX_PT 40                /* a video offer lists several codecs, each with its RTX */
#define TGL_SIG_MAX_EXT 8
#define TGL_SIG_MAX_FB 8
#define TGL_SIG_MAX_GROUP 2
#define TGL_SIG_MAX_GROUP_SSRC 4
typedef struct { char semantics[8]; int n; uint32_t ssrc[TGL_SIG_MAX_GROUP_SSRC]; } tgl_sig_group;     /* "FID": media, retransmission */
typedef struct { char type[24], subtype[24]; } tgl_sig_fb;
typedef struct { char key[24], value[40]; } tgl_sig_param;
typedef struct { int id; char name[24]; int clockrate, channels, nfb; tgl_sig_fb fb[TGL_SIG_MAX_FB]; int nparam; tgl_sig_param param[6]; } tgl_sig_pt;
typedef struct { int id; char uri[96]; } tgl_sig_ext;
typedef struct { int video; uint32_t ssrc; int npt; tgl_sig_pt pt[TGL_SIG_MAX_PT]; int next; tgl_sig_ext ext[TGL_SIG_MAX_EXT]; int ngroup; tgl_sig_group group[TGL_SIG_MAX_GROUP]; } tgl_sig_content;
/* Serializes n contents into a malloc'd JSON array (for tgl_sig_msg.contents, which then owns it). TGL_ERR_ARG / TGL_ERR_MEM. */
int tgl_sig_contents_build(const tgl_sig_content *c, int n, char **out);
/* Reads up to max contents (extra ones are ignored; items that are not objects, or lack type or ssrc, make it fail like in tgcalls).
 * Payload types beyond TGL_SIG_MAX_PT, extensions beyond TGL_SIG_MAX_EXT and unusable (over-long) names or parameters are skipped.
 * TGL_ERR_PROTO on malformed input. */
int tgl_sig_contents_parse(const char *contents, tgl_sig_content *out, int max, int *n);
#endif
