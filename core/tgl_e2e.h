/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* End-to-end encrypted ("secret") one-to-one chats: the protocol only. No network, no files, no clocks.
 * Spec: https://core.telegram.org/api/end-to-end, /api/end-to-end/seq_no, /api/end-to-end/pfs, /mtproto/security_guidelines.
 * MTProto 2.0 only: nothing of 1.0 is ever sent or accepted (it is only recognised, to be counted).
 *
 * Time is unix seconds passed by the caller. Randomness comes from tgl_random. Everything that comes from the peer or the
 * server is hostile until proven otherwise: all sizes are bounded and nothing of a message is believed before its msg_key.
 * Nothing here logs; keys, texts and plaintext buffers are wiped when they are released. One thread.
 *
 * What is kept, and what happens at a limit:
 *   - at most TGL_E2E_MAX_CHATS chats (an ended chat gives way to a new one) and TGL_E2E_MAX_REQUESTS unanswered incoming
 *     requests (further ones are ignored: another device of the account can still answer them);
 *   - per chat TGL_E2E_MAX_HIST messages / TGL_E2E_HIST_BYTES of history (the oldest is dropped);
 *   - per chat TGL_E2E_MAX_LOG sent but unacknowledged messages / TGL_E2E_LOG_BYTES kept for Resend (the oldest is dropped;
 *     a Resend that needs a dropped one ends the chat, as the specification asks);
 *   - per chat TGL_E2E_MAX_PENDING own messages waiting to be sent (further sends are refused), and a hard cap of
 *     TGL_E2E_MAX_SENDQ / TGL_E2E_SENDQ_BYTES with the service and resent ones (beyond it the chat ends);
 *   - per chat TGL_E2E_MAX_WAIT messages / TGL_E2E_WAIT_BYTES waiting for a gap to be filled (beyond it the chat ends). */
#ifndef TGL_E2E_H
#define TGL_E2E_H
#include "tgl_common.h"
#include "tgl_fmt.h"

#define TGL_E2E_LAYER        101          /* what we announce */
#define TGL_E2E_MIN_LAYER    73           /* a peer that announces less is refused */
#define TGL_E2E_MAX_CHATS    20
#define TGL_E2E_MAX_REQUESTS 8
#define TGL_E2E_MAX_HIST     200
#define TGL_E2E_HIST_BYTES   (96 * 1024)
#define TGL_E2E_MAX_LOG      128
#define TGL_E2E_LOG_BYTES    (96 * 1024)
#define TGL_E2E_MAX_PENDING  64
#define TGL_E2E_MAX_SENDQ    256
#define TGL_E2E_SENDQ_BYTES  (256 * 1024)
#define TGL_E2E_MAX_WAIT     32
#define TGL_E2E_WAIT_BYTES   (96 * 1024)
#define TGL_E2E_MAX_DATA     (128 * 1024) /* one encrypted message on the wire */
#define TGL_E2E_MAX_TEXT     4096         /* UTF-16 units of a message we send */
#define TGL_E2E_REKEY_USES   100          /* messages under one key (both directions) before re-keying */
#define TGL_E2E_REKEY_AGE    (7 * 86400)

typedef enum {
    TGL_E2E_WAITING = 1,   /* we asked, the peer has not accepted yet */
    TGL_E2E_REQUESTED,     /* the peer asked: nothing happens until tgl_e2e_accept */
    TGL_E2E_ACCEPTING,     /* accepted here, the server has not confirmed (receiving already works) */
    TGL_E2E_READY,
    TGL_E2E_ENDED          /* keys wiped; end says why */
} tgl_e2e_state;

typedef enum {
    TGL_E2E_END_NONE = 0,
    TGL_E2E_END_PEER,          /* declined or discarded by the other side */
    TGL_E2E_END_US,
    TGL_E2E_END_SERVER,        /* the server refused (declined, unknown chat, blocked, deleted account) */
    TGL_E2E_END_FINGERPRINT,   /* key fingerprint mismatch */
    TGL_E2E_END_DH,            /* bad g_a / g_b */
    TGL_E2E_END_PARITY,        /* seq_no of the wrong parity (mirrored or forged) */
    TGL_E2E_END_GAP,           /* a second gap, or too many messages waiting for one */
    TGL_E2E_END_IN_SEQ,        /* in_seq_no decreased or acknowledges what was never sent */
    TGL_E2E_END_RESEND,        /* a Resend that cannot be served */
    TGL_E2E_END_PEER_OLD,      /* the peer announced a layer below 73 */
    TGL_E2E_END_OVERFLOW       /* more to send than we hold */
} tgl_e2e_end_reason;

typedef enum { TGL_E2E_MSG_TEXT = 0, TGL_E2E_MSG_UNSUPPORTED, TGL_E2E_MSG_TIMER /* ttl = the new timer */,
               TGL_E2E_MSG_SCREENSHOT } tgl_e2e_kind;

typedef struct {
    int64_t random_id, reply_to;   /* reply_to: random_id of the message replied to, 0 = none */
    int32_t date;
    int32_t ttl;                   /* seconds, 0 = never disappears */
    int64_t expire_at;             /* unix time at which the text is wiped, 0 = timer not started */
    uint8_t out, kind;             /* kind: tgl_e2e_kind */
    uint8_t sent;                  /* own message accepted by the server */
    uint8_t read;                  /* out: read by the peer; in: reported as read by us */
    uint32_t media;                /* UNSUPPORTED: constructor id of the media (or of the unknown message) */
    char *text;                    /* UTF-8, "" when none or wiped */
    tgl_fmt *fmt;                  /* NULL: no formatting */
} tgl_e2e_msg;

typedef struct { int64_t rid; int32_t out_seq, in_seq; uint8_t service; uint8_t *p; uint32_t n; } tgl_e2e_item;
typedef struct { int32_t out_seq, in_seq, layer, date; uint8_t resend_done; uint8_t *p; uint32_t n; } tgl_e2e_wait;

enum { TGL_E2E_RK_NONE = 0, TGL_E2E_RK_REQUESTED, TGL_E2E_RK_WANT_ACCEPT, TGL_E2E_RK_ACCEPTED };

typedef struct {
    int32_t id;
    int64_t access_hash, peer_id;
    uint8_t originator;            /* we started the chat */
    uint8_t state, end;            /* tgl_e2e_state, tgl_e2e_end_reason */
    uint8_t discard_pending;       /* messages.discardEncryption still to be sent */
    uint8_t discard_history;       /* ... with delete_history */
    uint8_t remove_after;          /* forget the chat once the server was told */
    int32_t date;
    /* key exchange. p, g: the chat's Diffie-Hellman group, also used for re-keying. x: a (waiting). peer_g: g_a of a request */
    uint8_t p[256];
    int32_t g;
    uint8_t x[256];
    uint8_t peer_g[256];
    uint8_t my_g[256];             /* g_b while ACCEPTING */
    uint8_t key[256];
    uint64_t key_fp;
    int64_t key_date;
    uint32_t key_uses;
    uint8_t old_key[256];
    uint64_t old_fp;
    uint8_t have_old, peer_uses_new;
    uint8_t accept_tried;          /* acceptEncryption went out at least once */
    uint8_t vis[36];               /* key visualisation: SHA1(first key)[0..16] + SHA256(first key)[0..20], kept forever */
    /* re-keying */
    uint8_t rk;                    /* TGL_E2E_RK_* */
    int64_t rk_id;
    uint8_t rk_x[256];             /* REQUESTED: our exponent */
    uint8_t rk_g[256];             /* WANT_ACCEPT: the peer's g_a */
    uint8_t rk_key[256];           /* ACCEPTED: the next key */
    uint64_t rk_fp;
    /* sequence numbers, raw */
    int32_t in_next;               /* messages of the peer processed: the out_seq expected next */
    int32_t out_next;              /* own messages created */
    int32_t peer_in;               /* highest in_seq of a processed message: what the peer has of ours */
    int32_t gap_top;               /* a gap is open: highest out_seq seen, -1: none */
    int32_t peer_layer;            /* highest layer the peer showed, 0: none yet */
    int32_t ttl;                   /* the chat's timer for what we send */
    int32_t read_date;             /* date of the newest incoming message reported as read, not yet told to the server */
    uint8_t read_pending;
    int32_t screenshot_date;       /* last ScreenshotMessages of the peer, 0: never */
    int64_t typing_until;
    uint8_t newer_layer;           /* the peer sent something we cannot read: the app is out of date */
    tgl_e2e_msg *msg; uint32_t nmsg;
    tgl_e2e_item *log; uint32_t nlog;
    tgl_e2e_item *sq; uint32_t nsq;
    tgl_e2e_wait *wq; uint32_t nwq;
} tgl_e2e_chat;

/* Why messages were dropped or chats ended: numbers only, not saved. */
enum {
    TGL_E2E_STAT_BAD_LENGTH = 0, TGL_E2E_STAT_UNKNOWN_KEY, TGL_E2E_STAT_BAD_MSG_KEY,
    TGL_E2E_STAT_MTPROTO1,          /* msg_key matches MTProto 1.0: the peer used the old protocol */
    TGL_E2E_STAT_BAD_INNER, TGL_E2E_STAT_BAD_PADDING, TGL_E2E_STAT_BAD_TL, TGL_E2E_STAT_DUPLICATE, TGL_E2E_STAT_UNKNOWN_CHAT,
    TGL_E2E_STAT_GAP, TGL_E2E_STAT_ABORTED,
    TGL_E2E_STAT_DISCARD_OK, TGL_E2E_STAT_DISCARD_REFUSED,      /* the server's answers to messages.discardEncryption */
    TGL_E2E_STAT_DISCARD_ALREADY,   /* refused because the chat had ended before */
    TGL_E2E_STAT_END_SERVER,        /* of the aborted: the server refused a message or an acceptance */
    TGL_E2E_STAT_COUNT
};

typedef struct {
    tgl_e2e_chat **chat;
    uint32_t n;
    int32_t qts, date;              /* of the secret chats queue, as processed */
    int have_qts;
    unsigned stat[TGL_E2E_STAT_COUNT];
    unsigned rev;                   /* bumps on every change worth saving */
} tgl_e2e;

tgl_e2e *tgl_e2e_new(void);
void tgl_e2e_free(tgl_e2e *e);      /* wipes everything */
tgl_e2e_chat *tgl_e2e_find(const tgl_e2e *e, int32_t id);

/* ---- creating a chat. p, g: fresh messages.dhConfig; rnd: its random bytes (mixed into the local ones, never used alone).
 * TGL_ERR_SECURITY: parameters or values refused. ---- */
int tgl_e2e_dh_make(const uint8_t p[256], int g, const uint8_t *rnd, size_t rnd_len, uint8_t x[256], uint8_t gx[256]);
/* After the answer to messages.requestEncryption. */
tgl_e2e_chat *tgl_e2e_add_waiting(tgl_e2e *e, int32_t id, int64_t hash, int64_t peer, int32_t date, const uint8_t p[256], int g,
                                  const uint8_t x[256]);
/* encryptedChatRequested. NULL: cap reached, known id or bad size. */
tgl_e2e_chat *tgl_e2e_add_requested(tgl_e2e *e, int32_t id, int64_t hash, int64_t peer, int32_t date, const uint8_t *g_a, size_t n);
/* The user agreed. Computes the key; c->my_g and c->key_fp go to messages.acceptEncryption. State ACCEPTING. */
int tgl_e2e_accept(tgl_e2e *e, tgl_e2e_chat *c, const uint8_t p[256], int g, const uint8_t *rnd, size_t rnd_len, int64_t now);
int tgl_e2e_accepted(tgl_e2e *e, tgl_e2e_chat *c, int64_t now);   /* the server confirmed: READY, announces our layer */
/* encryptedChat for our request. A wrong fingerprint or g_b ends the chat (discard_pending set). */
int tgl_e2e_confirm(tgl_e2e *e, tgl_e2e_chat *c, const uint8_t *g_b, size_t n, uint64_t fingerprint, int64_t now);
/* Ends the chat: keys wiped, queues dropped, history kept. tell_server: discardEncryption is owed. */
void tgl_e2e_end(tgl_e2e *e, tgl_e2e_chat *c, tgl_e2e_end_reason why, int tell_server);
void tgl_e2e_remove(tgl_e2e *e, int32_t id);   /* forgets the chat and wipes it */
void tgl_e2e_forget_history(tgl_e2e *e, tgl_e2e_chat *c);   /* wipes the texts kept here; tells nobody */

/* ---- messages ---- */
/* One encrypted message of the queue. *fresh grows by the number of new texts that appeared (for the notification).
 * A message that fails a check is dropped and counted; a protocol violation ends the chat. Returns TGL_OK, or TGL_ERR_MEM /
 * TGL_ERR_CRYPTO when it could not be processed (nothing is then acknowledged). */
int tgl_e2e_receive(tgl_e2e *e, tgl_e2e_chat *c, const uint8_t *data, size_t n, int32_t date, int64_t now, int *fresh);
/* text is UTF-8, already without markers; fmt may be NULL. *rid: the new message. TGL_ERR_ARG: not ready, empty, too long or
 * too many pending. */
int tgl_e2e_send_text(tgl_e2e *e, tgl_e2e_chat *c, const char *text, const tgl_fmt *fmt, int64_t reply_to, int64_t now, int64_t *rid);
int tgl_e2e_set_ttl(tgl_e2e *e, tgl_e2e_chat *c, int32_t ttl, int64_t now);
/* "Deleting unacknowledged messages": own messages the peer may not have are turned into their own deletion. */
int tgl_e2e_delete(tgl_e2e *e, tgl_e2e_chat *c, const int64_t *rid, size_t n, int64_t now);
int tgl_e2e_flush(tgl_e2e *e, tgl_e2e_chat *c, int64_t now);
void tgl_e2e_read(tgl_e2e *e, tgl_e2e_chat *c, int64_t now);           /* the user read it: incoming timers start */
void tgl_e2e_peer_read(tgl_e2e *e, tgl_e2e_chat *c, int32_t max_date, int64_t now);   /* updateEncryptedMessagesRead */
void tgl_e2e_tick(tgl_e2e *e, int64_t now);                            /* wipes expired texts */
int64_t tgl_e2e_next_expiry(const tgl_e2e *e);                         /* 0: no timer runs */
const tgl_e2e_msg *tgl_e2e_msg_find(const tgl_e2e_chat *c, int64_t rid);

/* ---- sending. The queue is strictly ordered; an item is identical however often it is sent. ---- */
const tgl_e2e_item *tgl_e2e_next_out(const tgl_e2e_chat *c);           /* NULL: nothing (or not READY) */
void tgl_e2e_sent(tgl_e2e *e, tgl_e2e_chat *c, int64_t rid, int32_t date);   /* the server took the head of the queue */

/* ---- re-keying ---- */
enum { TGL_E2E_DH_NONE = 0, TGL_E2E_DH_START, TGL_E2E_DH_ANSWER };
/* What needs fresh DH parameters now: a new exchange is due, or the peer's waits for our answer. */
int tgl_e2e_wants_dh(const tgl_e2e_chat *c, int64_t now);
/* rnd: fresh server random (the group stays the chat's own, as the specification says). */
int tgl_e2e_rekey_start(tgl_e2e *e, tgl_e2e_chat *c, const uint8_t *rnd, size_t rnd_len, int64_t now);
int tgl_e2e_rekey_answer(tgl_e2e *e, tgl_e2e_chat *c, const uint8_t *rnd, size_t rnd_len, int64_t now);

/* ---- state ---- */
/* Plaintext of the whole state (seal it before it touches a disk). *out: malloc'ed, wipe after use. */
int tgl_e2e_export(const tgl_e2e *e, uint8_t **out, size_t *n);
/* Strict: any malformed byte -> NULL. */
tgl_e2e *tgl_e2e_import(const uint8_t *p, size_t n);
#endif
