/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Notifications for reactions to our messages: what the server says about them, the settings of the account and the memory of
 * what was already announced. Pure; the chat store (tgl_chats_reactn.inc) decides and queues. Server data is untrusted. */
#ifndef TGL_REACTN_H
#define TGL_REACTN_H
#include "tgl_schema.h"
#include "tgl_react.h"

#define TGL_RN_ITEMS 32            /* reactors looked at in one update (the server lists a few) */
#define TGL_RN_RING 128            /* announced reactions remembered */
enum { TGL_RN_NOBODY = 0, TGL_RN_CONTACTS = 1, TGL_RN_ALL = 2 };

typedef struct {
    int who_type; int64_t who_id;  /* a tgl_peer_type and the id */
    int date;
    int unread, my;
    int kind;                      /* TGL_REACT_UNICODE, _CUSTOM or _PAID */
    int64_t doc;
    char emoji[TGL_REACT_EMOJI];
} tgl_rn_item;

typedef struct { int from, previews, silent, known /* read from the server */; } tgl_rn_settings;

typedef struct { int ctype, atype, msg; int64_t chat, actor; uint64_t rx; } tgl_rn_key;
typedef struct { tgl_rn_key e[TGL_RN_RING]; size_t n, head; } tgl_rn_ring;

/* Before the account's settings are read: reactions of contacts, with preview and sound. */
void tgl_reactn_settings_default(tgl_rn_settings *st);
/* reactionsNotifySettings. A missing messages_notify_from means "disabled" (documented). 0: not that object, st untouched. */
int tgl_reactn_settings_parse(const tgl_value *v, tgl_rn_settings *st);
/* recent_reactions of a messageReactions; entries that make no sense are skipped. *total = reactions counted in all. */
size_t tgl_reactn_recent(const tgl_value *message_reactions, tgl_rn_item *out, size_t max, long *total);
/* How many of this reaction the message has (0: none left). */
long tgl_reactn_count_of(const tgl_value *message_reactions, const tgl_rn_item *like);
uint64_t tgl_reactn_hash(const tgl_rn_item *it);
/* 1: new (and now remembered), 0: announced before. */
int tgl_reactn_ring_add(tgl_rn_ring *r, const tgl_rn_key *k);
#endif
