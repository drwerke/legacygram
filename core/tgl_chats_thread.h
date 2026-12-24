/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Comments under channel posts, and reply threads of supergroups.
 * A post of a channel with a linked discussion group is copied by the server into that group; the comments are the messages of the
 * GROUP that answer the copy (the "root"). An open thread is therefore the group's chat, opened with a filter: tgl_chats_opened()
 * returns the GROUP, and everything keyed by (group, message id) - media, reactions, edit, delete, forward, polls, bots - works as in
 * any chat. Only loading, live updates, reading and the reply header of what is sent know about the root.
 * Client thread only, like the rest of the chat store. Server data is untrusted. */
#ifndef TGL_CHATS_THREAD_H
#define TGL_CHATS_THREAD_H
#include "tgl_chats.h"

#define TGL_THREAD_FACES 3
/* tgl_chats_thread_join: the group admits members only after an administrator approves; the request was sent (or has to be
 * made in the official way, a web form), writing is not possible yet. */
#define TGL_CHATS_ERR_JOIN_REQUEST (-80)
/* The counter under a message. */
typedef struct {
    int comments;                      /* 1: post of a channel with comments; 0: ordinary replies in a supergroup */
    int count;                         /* >= 0 */
    int unread;                        /* 1: there are comments newer than the last one read (only when the server says what was read) */
    int n_faces;
    tgl_peer face[TGL_THREAD_FACES];   /* latest commenters */
} tgl_thread_info;
/* No network. 1: message msg_id of p has a comment counter (count may be 0 for a channel post) or replies; 0: nothing to show. */
int tgl_chats_thread_info(const tgl_chats *s, tgl_peer p, int msg_id, tgl_thread_info *out);

typedef struct {
    tgl_peer group;                    /* where the comments live: a supergroup, perhaps one the user has not joined */
    int root;                          /* id of the root message in `group` */
    tgl_peer post_peer;                /* the channel and post it was opened from; the same as group/root for a reply thread */
    int post_id;
    int count;                         /* comments known to the server */
    int read_max, max;                 /* last read comment and newest comment, 0 unknown */
    int joined;                        /* the user is a member of the group */
    int can_write;                     /* comments may be written now (join_to_send, bans and default rights considered) */
    int must_join;                     /* writing needs tgl_chats_thread_join first */
} tgl_thread;
/* [net] messages.getDiscussionMessage: finds the root of post msg_id of p. TGL_ERR_*: see tgl_chats.h; a post without comments or
 * whose copy was deleted is TGL_ERR_ARG. */
int tgl_chats_thread_find(tgl_chats *s, tgl_peer p, int msg_id, tgl_thread *out);
/* While a thread is open: tgl_chats_mark_read reads the thread, not the group; tgl_chats_draft / tgl_chats_set_draft of the
 * group answer "no draft" and change nothing; tgl_chats_jump only finds loaded messages (else TGL_CHATS_ERR_NOT_FOUND);
 * tgl_sched_send refuses (TGL_CHATS_ERR_RIGHTS); tgl_chats_opened returns the group and tgl_chats_open (of the group, another
 * chat or NONE) leaves the thread. */
/* Opens the thread like tgl_chats_open opens a chat (which closes it again, as does another thread): history empty, then
 * tgl_chats_load_older loads the comments; the root itself is always the first message of the complete history. `t` must come from
 * tgl_chats_thread_find. Messages sent while it is open go to the thread, also when retried after it was closed. */
int tgl_chats_thread_open(tgl_chats *s, const tgl_thread *t);
/* 1 and a copy of the open thread (count, read_max, joined... up to date); 0: no thread is open. root == 0 (and can_write 0):
 * the thread ended, its root was deleted or the group closed to us; what was loaded stays, nothing more is asked or sent. */
int tgl_chats_thread_opened(const tgl_chats *s, tgl_thread *out);
/* [net] messages.readDiscussion up to the newest loaded comment; nothing to do = 0. */
int tgl_chats_thread_read(tgl_chats *s);
/* [net] Call it now and then while a thread is open: a group the user has not joined pushes no updates, so new comments are fetched
 * here, at most every 10 seconds. 1: something changed, 0: nothing to do. */
int tgl_chats_thread_poll(tgl_chats *s);
/* [net] channels.joinChannel for the open thread's group. */
int tgl_chats_thread_join(tgl_chats *s);
#endif
