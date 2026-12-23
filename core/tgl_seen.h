/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* "Seen by": who has read one of our messages in a group (or heard it, for voice and round video messages: the same request),
 * and when a message of a private chat was read. Nothing is kept: every list is asked again. Client thread only, like the store. */
#ifndef TGL_SEEN_H
#define TGL_SEEN_H
#include "tgl_chats.h"

/* Limits of help.getAppConfig; the documented defaults until the first answer (loaded = 0). */
typedef struct {
    int size_threshold;          /* chat_read_mark_size_threshold: largest group that reports readers */
    int expire_period;           /* chat_read_mark_expire_period, seconds */
    int pm_expire_period;        /* pm_read_date_expire_period, seconds */
    int loaded;
} tgl_seen_limits;
void tgl_seen_defaults(tgl_seen_limits *out);

typedef enum { TGL_SEEN_OFFER_NONE = 0, TGL_SEEN_OFFER_SEEN, TGL_SEEN_OFFER_LISTENED, TGL_SEEN_OFFER_READ_DATE } tgl_seen_offer_kind;

/* What the menu of a message may offer, from what is known without any request. `members` 0 = unknown: the server decides.
 * `sent`: our message has a server id and is not pending or failed. */
typedef struct {
    tgl_peer_type type;
    int broadcast, self_chat, bot, members;
    int out, sent, service, read, voice;
    int64_t date, now;
} tgl_seen_query;
tgl_seen_offer_kind tgl_seen_offer(const tgl_seen_limits *l, const tgl_seen_query *q);

typedef enum {
    TGL_SEEN_OK = 0,
    TGL_SEEN_TOO_BIG,            /* CHAT_TOO_BIG */
    TGL_SEEN_TOO_OLD,            /* MSG_TOO_OLD / MESSAGE_TOO_OLD */
    TGL_SEEN_NOT_READ,           /* private chat: MESSAGE_NOT_READ_YET */
    TGL_SEEN_YOUR_PRIVACY,       /* we hide our own read time, so we may not see the other's */
    TGL_SEEN_THEIR_PRIVACY
} tgl_seen_status;

#define TGL_SEEN_MAX 200
typedef struct { int64_t user_id; int date; } tgl_seen_entry;
typedef struct {
    tgl_seen_status status;
    int count;                   /* entries, newest first; in a private chat the one entry is the other user */
    tgl_seen_entry e[TGL_SEEN_MAX];
} tgl_seen_list;

/* [net] Reads the app configuration once per run (failures are harmless and retried next time). */
void tgl_seen_load_limits(tgl_chats *s);
void tgl_seen_get_limits(tgl_chats *s, tgl_seen_limits *out);
/* [net] Fills `out` for message msg_id of chat p. A refusal that means something is TGL_OK with out->status set. Readers the
 * store does not know are looked up among the group's members. */
int tgl_seen_load(tgl_chats *s, tgl_peer p, int msg_id, tgl_seen_list *out);

#endif
