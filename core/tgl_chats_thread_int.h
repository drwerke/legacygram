/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The pure part of the threads (tgl_chats_thread.c): the messageReplies a message carries. For the store and its unit test;
 * not for the UI. Server data and snapshot bytes are untrusted. */
#ifndef TGL_CHATS_THREAD_INT_H
#define TGL_CHATS_THREAD_INT_H
#include "tgl_chats_thread.h"

typedef struct {
    uint8_t comments, n_faces;
    int count, max_id, read_max;          /* max_id / read_max: ids in the group, 0 unknown */
    int64_t channel_id;                   /* the discussion group of a channel post; 0 for ordinary replies */
    tgl_peer face[TGL_THREAD_FACES];      /* newest first */
} tgl_replies;

/* messageReplies -> a new value, NULL when there is nothing to show: not a messageReplies, no replies, or comments without a
 * usable group. */
tgl_replies *tgl_replies_parse(const tgl_value *v);
tgl_replies *tgl_replies_dup(const tgl_replies *r);
/* Reading only moves forward: what `old` knows as read stays so in `fresh`, which may come without it. */
void tgl_replies_keep(tgl_replies *fresh, const tgl_replies *old);
/* Reply `id` by `from` (type NONE: unknown) arrived. 1: counted; 0: max_id says it already was. */
int tgl_replies_add(tgl_replies *r, int id, tgl_peer from);
int tgl_replies_unread(const tgl_replies *r);
/* The snapshot form. pack: bytes needed (0 for NULL); writes them when out != NULL. unpack: *bad = 1 on anything odd. */
size_t tgl_replies_pack(const tgl_replies *r, uint8_t *out);
tgl_replies *tgl_replies_unpack(const uint8_t *p, size_t n, int *bad);
/* The thread a message of chat `chat` belongs to by its reply header: reply_to_top_id, else reply_to_msg_id; 0: none (no
 * reply, a story, or a reply into another chat). */
int tgl_thread_top(const tgl_value *header, tgl_peer chat);
#endif
