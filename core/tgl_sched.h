/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Scheduled messages (and reminders in Saved Messages), on top of the chat store. Client thread only; [net] blocks like
 * tgl_client_call.
 *
 * They live HERE and nowhere else: never in the history, the chat list, the unread counts, the notifications or the snapshot.
 * Their ids are a space of their own (a scheduled message 5 and message 5 of the same chat are unrelated), so nothing that
 * reaches this module may be handed to the ordinary message code. When one goes out the server sends an ordinary new-message
 * update with a new id, which the store handles like any other. */
#ifndef TGL_SCHED_H
#define TGL_SCHED_H
#include "tgl_chats.h"

#define TGL_SCHED_MAX     100          /* per chat: the server's limit */
#define TGL_SCHED_CHATS   4            /* chats whose list is kept (memory only, least recently used goes) */
#define TGL_SCHED_ONLINE  0x7ffffffe   /* schedule_date meaning "when the other side is online" */
#define TGL_SCHED_MIN_AHEAD 10                  /* seconds: sooner is sent at once by the server */
#define TGL_SCHED_MAX_AHEAD (365 * 86400)

#define TGL_SCHED_ERR_TIME (-70)       /* the date is in the past or more than a year ahead: nothing was sent */
#define TGL_SCHED_ERR_FULL (-71)       /* this chat already has TGL_SCHED_MAX scheduled messages */
#define TGL_SCHED_ERR_GONE (-72)       /* no such scheduled message (any more) */

typedef struct {
    int id, date, edit_date;           /* id of the SCHEDULED space; date = when it goes out, or TGL_SCHED_ONLINE */
    uint8_t kind;                      /* tgl_msg_kind */
    char *text, *media;                /* text or caption; file name and the like. NULL = none */
    tgl_fmt *fmt;
} tgl_sched_item;

typedef struct {
    tgl_peer peer;
    int loaded, stale, n;
    unsigned used;
    tgl_sched_item v[TGL_SCHED_MAX];   /* by date, then id */
} tgl_sched_chat;

typedef struct {                       /* lives inside the store (zeroed = empty) */
    tgl_sched_chat *chat[TGL_SCHED_CHATS];
    unsigned clock;
    /* the last send whose outcome is unknown: the same request again keeps its random_id, so it cannot be scheduled twice */
    tgl_peer retry_peer; int retry_date, retry_reply; int64_t retry_id; char *retry_text;
} tgl_sched_state;

void tgl_sched_state_clear(tgl_sched_state *st);
void tgl_sched_mark_stale(tgl_sched_state *st);                  /* updates may have been missed */
/* Hook of the update handling: 1 = u is about scheduled messages and was consumed. */
int tgl_sched_update(tgl_chats *s, const tgl_value *u);

/* The server's clock (unix time). The device clock of an old phone is often wrong: every date here is compared with this. */
int64_t tgl_sched_now(const tgl_chats *s);
int tgl_sched_check_date(const tgl_chats *s, int date);           /* 0 or TGL_SCHED_ERR_TIME */

/* 1: the list of p should be read (never read, or stale) and we may post there. */
int tgl_sched_needs_load(const tgl_chats *s, tgl_peer p);
/* [net] messages.getScheduledHistory with the hash of what is held. No request for chats we cannot write to. */
int tgl_sched_load(tgl_chats *s, tgl_peer p);
size_t tgl_sched_count(const tgl_chats *s, tgl_peer p);
/* NULL past the end. Valid until the next tgl_* call. */
const tgl_sched_item *tgl_sched_at(const tgl_chats *s, tgl_peer p, size_t i);
/* "Send when online" may be offered: a person (not us, not a bot) whose status we can see. */
int tgl_sched_can_when_online(const tgl_chats *s, tgl_peer p);

/* [net] messages.sendMessage with schedule_date (text only). reply_to = 0: not a reply. */
int tgl_sched_send(tgl_chats *s, tgl_peer p, const char *utf8, int date, int reply_to);
/* [net] messages.sendScheduledMessages / deleteScheduledMessages. */
int tgl_sched_send_now(tgl_chats *s, tgl_peer p, int id);
int tgl_sched_delete(tgl_chats *s, tgl_peer p, int id);
/* [net] messages.editMessage with schedule_date. utf8 = NULL keeps the text, date = 0 keeps the time. */
int tgl_sched_edit(tgl_chats *s, tgl_peer p, int id, const char *utf8, int date);
#endif
