/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Chat list and chat extras on top of the chat store: typing, drafts, pinned chats and messages,
 * the unread mark, search in messages. Same rules as tgl_chats.h: one thread, [net] functions block,
 * strings are valid until the next tgl_chats_* call. The implementation (tgl_chats_more.inc) is part of tgl_chats.c. */
#ifndef TGL_CHATS_MORE_H
#define TGL_CHATS_MORE_H
#include "tgl_chats.h"
#include "tgl_typing.h"

#define TGL_CHATS_MAX_DRAFTS 128
#define TGL_CHATS_MAX_PINS   50          /* pinned messages of the open chat that are loaded */
#define TGL_CHATS_PIN_TEXT   200         /* bytes of text kept for the bar */
#define TGL_CHATS_ERR_PIN_LIMIT (-60)    /* as many chats are pinned as the server allows */
#define TGL_CHATS_ERR_SEARCH_WAIT (-61)  /* the server asked to wait before searching again */
#define TGL_CHATS_ERR_NOT_FOUND   (-62)  /* the message to jump to is gone */
#define TGL_CHATS_MAX_HITS 200

typedef struct { int id; uint8_t kind, service; char *text, *media; } tgl_pin_t;

/* What the store keeps per chat on top of the dialog row (and writes into the snapshot). */
typedef struct {
    tgl_peer peer;
    char *text;                    /* the unsent text, NULL: none */
    int reply_id;                  /* message the draft answers, 0: none */
    int date;                      /* unix time of the last change */
    uint8_t dirty;                 /* changed here and not yet accepted by the server */
    int hidden_pin;                /* the pinned-messages bar was closed up to this message id, 0: never */
    unsigned touch;                /* store sequence of the last change */
} tgl_chat_extra;

/* Part of struct tgl_chats. */
typedef struct {
    tgl_typing_table typing;
    tgl_chat_extra x[TGL_CHATS_MAX_DRAFTS];
    size_t nx;
    int64_t draft_retry_ms;        /* no saveDraft before this (tgl_client_now_ms) */
    /* the pinned messages of one chat, newest first; memory only */
    tgl_peer pin_peer;
    tgl_pin_t pin[TGL_CHATS_MAX_PINS];
    size_t npin;
    int pin_stale;
    /* help.getAppConfig: pinned chats allowed in the list and in the archive (0: not read yet) */
    int pin_limit[2], pin_limit_premium[2];
    uint8_t premium;
    /* search: memory only */
    char *query;
    tgl_peer search_peer;                      /* TGL_PEER_NONE: all chats */
    size_t nhit;
    int search_total, search_has_more, next_rate;
    int64_t search_wait_until;
    unsigned search_rev;                       /* the results changed */
    uint8_t detached;                          /* the open history is a window that does not reach the newest message */
    unsigned rev;
} tgl_more;

/* Changes whenever something of this file that a screen shows changed. */
unsigned tgl_chats_more_rev(const tgl_chats *s);

/* ---- typing ---- */
typedef struct {
    tgl_peer peer;                 /* the chat */
    int count;                     /* people doing something there, >= 1 */
    int action;                    /* tgl_typing_action of the latest */
    int left_ms;                   /* until the last of them expires */
    const char *name;              /* the latest one's first name, "" in a private chat or when unknown */
} tgl_typing_view;
/* 1 and *out filled when somebody is doing something in the chat. */
int tgl_chats_typing(const tgl_chats *s, tgl_peer p, tgl_typing_view *out);
/* The chats with activity now; returns how many were written. */
size_t tgl_chats_typing_peers(const tgl_chats *s, tgl_peer *out, size_t max);
/* [net] messages.setTyping. Nothing is sent (TGL_OK) for Saved Messages, TGL_CHATS_ERR_RIGHTS where we may not write. */
int tgl_chats_send_typing(tgl_chats *s, tgl_peer p, int action);

/* ---- drafts ----
 * One unsent text per chat. It is changed here when a chat is left, saved to the server by tgl_chats_sync (messages.saveDraft),
 * and follows the other devices (updateDraftMessage, Dialog.draft) as long as no local change is waiting. A sent text message
 * clears it. Part of the snapshot, which the app seals; never anywhere else. */
typedef struct {
    tgl_peer peer;
    const char *text;              /* "" when the draft is only a reply */
    int reply_id, date;
    int unsynced;
} tgl_draft_view;
/* text NULL or blank with reply_id 0 removes the draft. Longer texts are cut at TGL_CHATS_MAX_TEXT. No network. Nothing changes
 * when it is what the store already has. TGL_ERR_ARG: unknown chat or invalid UTF-8. */
int tgl_chats_set_draft(tgl_chats *s, tgl_peer p, const char *utf8, int reply_id);
int tgl_chats_draft(const tgl_chats *s, tgl_peer p, tgl_draft_view *out);      /* 1: there is one */
size_t tgl_chats_draft_count(const tgl_chats *s);
int tgl_chats_draft_at(const tgl_chats *s, size_t i, tgl_draft_view *out);

/* ---- pinned chats and the unread mark ---- (all [net]; nothing changes before the server agreed) */
/* messages.toggleDialogPin. The limit comes from help.getAppConfig (read once): TGL_CHATS_ERR_PIN_LIMIT before asking, or the
 * server's PINNED_DIALOGS_TOO_MUCH. */
int tgl_chats_set_pinned(tgl_chats *s, tgl_peer p, int pinned);
int tgl_chats_pin_limit(const tgl_chats *s, int archived);          /* 0: unknown */
/* unread = 1: messages.markDialogUnread. unread = 0: reads the history up to the newest message and removes the mark. */
int tgl_chats_set_unread(tgl_chats *s, tgl_peer p, int unread);

/* ---- pinned messages ---- */
typedef struct {
    int id;
    int kind, service;             /* tgl_msg_kind, tgl_service_kind */
    const char *text, *media_name; /* text or caption, cut */
} tgl_pin_view;
/* 1: pins and unpins are offered in this chat (our rights as the store knows them; the server has the last word). */
int tgl_chats_can_pin(const tgl_chats *s, tgl_peer p);
/* [net] Loads the pinned messages of the open chat (messages.search); tgl_chats_sync reloads them when they change. */
int tgl_chats_pins_load(tgl_chats *s);
size_t tgl_chats_pin_count(const tgl_chats *s, tgl_peer p);       /* 0: none loaded for this chat */
int tgl_chats_pin_at(const tgl_chats *s, tgl_peer p, size_t i, tgl_pin_view *out);       /* 0 = newest */
int tgl_chats_pins_hidden(const tgl_chats *s, tgl_peer p);        /* the user closed the bar and nothing newer was pinned */
void tgl_chats_hide_pins(tgl_chats *s, tgl_peer p);                /* for us only, no network */
/* [net] messages.updatePinnedMessage. silent: the members are not notified. */
int tgl_chats_pin_message(tgl_chats *s, tgl_peer p, int msg_id, int pin, int silent);

/* ---- search in messages ---- (TGL_CHATS_ERR_SEARCH_WAIT: see tgl_chats_search_wait) */
typedef struct {
    tgl_peer peer;                     /* the chat it is in */
    const char *chat_title;
    tgl_message_view msg;              /* text, media, date, sender */
} tgl_hit_view;
/* [net] A new search, newest first: in one chat (messages.search) or, with chat.type TGL_PEER_NONE, in all of them
 * (messages.searchGlobal). utf8: 1..512 bytes. */
int tgl_chats_search(tgl_chats *s, tgl_peer chat, const char *utf8);
int tgl_chats_search_more(tgl_chats *s);                          /* [net] the next older page */
void tgl_chats_search_clear(tgl_chats *s);
size_t tgl_chats_search_count(const tgl_chats *s);
unsigned tgl_chats_search_rev(const tgl_chats *s);              /* changes with the results */
int tgl_chats_search_total(const tgl_chats *s);                   /* what the server says exists */
int tgl_chats_search_has_more(const tgl_chats *s);
int tgl_chats_search_wait(const tgl_chats *s);                    /* seconds left of a flood wait, 0: none */
tgl_peer tgl_chats_search_chat(const tgl_chats *s);
int tgl_chats_search_at(const tgl_chats *s, size_t i, tgl_hit_view *out);

/* ---- jump ---- on the open chat */
int tgl_chats_jump(tgl_chats *s, int msg_id);                     /* [net] loads the history around the message */
int tgl_chats_load_newer(tgl_chats *s);                           /* [net] while detached */
int tgl_chats_latest(tgl_chats *s);                               /* [net] back to the newest messages */
int tgl_chats_history_detached(const tgl_chats *s);
#endif
