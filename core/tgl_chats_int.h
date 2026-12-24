/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Internal door of the chat store for tgl_book.c (address book sync). Not for the UI.
 * Why a door and not a copy: the book must merge users and contact flags through the SAME store the UI reads, and its
 * RPC errors must NOT arm the store's global flood timer (a long FLOOD_WAIT on contacts must not freeze chat sync). Client thread only, like the rest of the chat store. */
#ifndef TGL_CHATS_INT_H
#define TGL_CHATS_INT_H
#include "tgl_chats.h"
#include "tgl_seen.h"
#include "tgl_sched.h"
tgl_client *tgl_chats_x_client(const tgl_chats *s);
/* Like tgl_client_call (consumes q) but without the flood timer; TGL_ERR_LOGGED_OUT clears the store. */
int tgl_chats_x_call(tgl_chats *s, tgl_value *q, tgl_value **out);
int tgl_chats_x_call_ms(tgl_chats *s, tgl_value *q, int most_ms, tgl_value **out);    /* waits at most most_ms */
void tgl_chats_x_merge_users(tgl_chats *s, const tgl_value *users);      /* Vector<User> from a server answer */
int tgl_chats_x_is_contact(const tgl_chats *s, int64_t user_id);          /* as the store knows it now */
void tgl_chats_x_set_contact(tgl_chats *s, int64_t user_id, int on);
/* For tgl_seen.c: InputPeer / InputChannel of a known chat (NULL: unknown or no access_hash) and its cached app configuration. */
tgl_value *tgl_chats_x_input_peer(const tgl_chats *s, tgl_peer p);
tgl_value *tgl_chats_x_input_channel(const tgl_chats *s, tgl_peer p);
tgl_seen_limits *tgl_chats_x_seen_limits(tgl_chats *s);
/* For tgl_chats_react.c: the reactions of a stored message (history, remembered chats, dialog row). */
const tgl_react *tgl_chats_x_reactions(const tgl_chats *s, tgl_peer p, int msg_id);
void tgl_chats_x_set_reactions(tgl_chats *s, tgl_peer p, int msg_id, const tgl_react *rx);
/* For tgl_chats_poll.c: the poll of a stored message; every stored copy of poll `poll_id` is replaced by what fn returns
 * (a new allocation, or NULL to leave it); whether the chat takes a new poll. */
const tgl_poll *tgl_chats_x_poll(const tgl_chats *s, tgl_peer p, int msg_id);
void tgl_chats_x_map_polls(tgl_chats *s, int64_t poll_id, tgl_poll *(*fn)(const tgl_poll *old, void *ctx), void *ctx);
int tgl_chats_x_can_poll(const tgl_chats *s, tgl_peer p);
/* The sticker library (tgl_stickers.c) hooks into the store: a sticker's expired file reference, a sticker that was sent (it
 * becomes recent) and the wipe on logout. NULL removes them. */
typedef struct {
    void *ctx;
    int (*refresh)(void *ctx, tgl_sticker_doc *doc);
    void (*sent)(void *ctx, const tgl_sticker_doc *doc);
    void (*clear)(void *ctx);
} tgl_sticker_hooks;
void tgl_chats_x_set_sticker_hooks(tgl_chats *s, const tgl_sticker_hooks *h);
/* A Document with a sticker attribute -> doc. 0: not a sticker document. */
int tgl_chats_x_sticker_doc(const tgl_value *document, tgl_sticker_doc *out);
/* For tgl_groups.c. A group or channel as the store knows it (0: unknown or not a group). Strings valid until the next call. */
#define TGL_ADM_NAMES "change_info", "post_messages", "edit_messages", "delete_messages", "ban_users", "invite_users", \
                      "pin_messages", "add_admins"
typedef struct {
    const char *title, *username, *invite;
    int creator, admin, broadcast, megagroup, left, forbidden, deactivated, def_no_info, def_no_invite;
    uint32_t adm;                              /* bits in the order of TGL_ADM_NAMES */
    int64_t migrated;
} tgl_x_group;
int tgl_chats_x_group(const tgl_chats *s, tgl_peer p, tgl_x_group *out);
const char *tgl_chats_x_title(const tgl_chats *s, tgl_peer p);
tgl_value *tgl_chats_x_input_user(const tgl_chats *s, int64_t id);
int64_t tgl_chats_x_self(const tgl_chats *s);
/* For tgl_chats_bots.c: the markup of a stored message, and a user's public name ("" unknown). */
const tgl_markup *tgl_chats_x_markup(const tgl_chats *s, tgl_peer p, int msg_id);
const char *tgl_chats_x_username(const tgl_chats *s, int64_t user_id);
void tgl_chats_x_merge(tgl_chats *s, const tgl_value *users, const tgl_value *chats);
void tgl_chats_x_merge_chat(tgl_chats *s, const tgl_value *chat);
void tgl_chats_x_apply(tgl_chats *s, const tgl_value *updates);          /* an Updates object answered by the server */
void tgl_chats_x_reload(tgl_chats *s, tgl_peer p);                       /* the list (and p's history, if open) must be read again */
void tgl_chats_x_forget_dialog(tgl_chats *s, tgl_peer p, int left);      /* we left or deleted it: the row goes */
void tgl_chats_x_set_profile(tgl_chats *s, tgl_peer p, const char *about, const char *invite);   /* NULL: keep */
void tgl_chats_x_preview_photo(tgl_chats *s, tgl_peer key, const tgl_value *photo);   /* makes it downloadable like a profile picture */
void tgl_chats_x_add_mentions(tgl_chats *s, tgl_peer p, int delta, int msg_id);
/* For tgl_sched.c, whose messages the store itself never holds. */
tgl_sched_state *tgl_chats_x_sched_state(tgl_chats *s);
int tgl_chats_x_peer(const tgl_value *peer, tgl_peer *out);
/* A Message -> out (which owns its strings) and the chat it belongs to. 0: empty, a service message or invalid. */
int tgl_chats_x_parse_message(tgl_chats *s, const tgl_value *v, tgl_peer *p, tgl_sched_item *out);
void tgl_chats_x_touch_open(tgl_chats *s, tgl_peer p);                  /* if p is the open chat: "something changed" */
/* Typed text -> trimmed text without markers and their entities (both malloc'ed). TGL_ERR_ARG: empty or too long. */
int tgl_chats_x_compose(const char *utf8, size_t max_units, int may_be_empty, char **text, tgl_fmt **fmt);
tgl_value *tgl_chats_x_add_entities(tgl_chats *s, tgl_value *q, const tgl_fmt *f);     /* takes q; NULL on failure */
void tgl_chats_x_draft_sent(tgl_chats *s, tgl_peer p);
/* For tgl_chats_thread.inc: is a thread of p open; reply_to (and the thread) of a send that keeps no pending message. */
int tgl_chats_x_in_thread(const tgl_chats *s, tgl_peer p);
tgl_value *tgl_chats_x_reply(tgl_chats *s, tgl_value *q, tgl_peer p, int reply_to, int64_t random_id);   /* takes q */
#endif
