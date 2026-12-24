/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Voting, asking for results and voters, creating and stopping polls, on top of the chat store. Client thread only; [net]
 * blocks like tgl_client_call. */
#ifndef TGL_CHATS_POLL_H
#define TGL_CHATS_POLL_H
#include "tgl_chats.h"

#define TGL_POLL_INFLIGHT 4
#define TGL_POLL_SEEN 8
#define TGL_POLL_VOTERS 50
#define TGL_POLL_OFFSET 256
#define TGL_POLL_NEW_MIN 2
#define TGL_POLL_NEW_MAX 10
#define TGL_POLL_NEW_QUESTION 255     /* characters (UTF-16 code units), Telegram's limits */
#define TGL_POLL_NEW_OPTION 100
#define TGL_POLL_NEW_SOLUTION 200

typedef struct {                      /* lives inside the store (zeroed = empty) */
    struct { tgl_peer p; int id, used; tgl_poll *before; } fly[TGL_POLL_INFLIGHT];
    unsigned fly_at;
    struct { int id; int64_t at; } seen[TGL_POLL_SEEN];
    unsigned seen_at;
    tgl_peer peer;                    /* the chat `seen` belongs to */
    int64_t quiet_until;
} tgl_poll_state;
void tgl_poll_state_clear(tgl_poll_state *st);
tgl_poll_state *tgl_chats_x_poll_state(tgl_chats *s);        /* tgl_chats.c */

/* Local: the vote is shown at once. mask: bit i = option i, 0 = retract. TGL_ERR_ARG: no such poll or not allowed. */
int tgl_chats_poll_begin(tgl_chats *s, tgl_peer p, int msg_id, unsigned mask);
/* [net] messages.sendVote with what begin left; on an error the earlier state comes back. */
int tgl_chats_poll_send(tgl_chats *s, tgl_peer p, int msg_id);
/* Local: the request never went out: back to the earlier state. Nothing to do after send answered. */
void tgl_chats_poll_undo(tgl_chats *s, tgl_peer p, int msg_id);
/* updateMessagePoll: every message that holds the poll is updated. */
void tgl_chats_poll_on_update(tgl_chats *s, const tgl_value *update);
/* [net] Results are not always pushed: asks for one of the polls among the newest messages of the open chat, each at most
 * once a minute and never a closed one whose results are known. Returns 1 when a request was made. */
int tgl_chats_poll_refresh(tgl_chats *s);

typedef struct { tgl_peer who; int date; } tgl_poll_voter;
typedef struct { int total, count; tgl_poll_voter e[TGL_POLL_VOTERS]; char next[TGL_POLL_OFFSET] /* "" = no more */; } tgl_poll_voter_list;
/* [net] messages.getPollVotes for one option of a public poll; offset "" or the `next` of the page before. */
int tgl_chats_poll_votes(tgl_chats *s, tgl_peer p, int msg_id, int option, const char *offset, tgl_poll_voter_list *out);

typedef struct {
    const char *question;
    const char *option[TGL_POLL_NEW_MAX];
    int n;
    int anonymous, multiple, quiz, correct;    /* correct: index of the right option of a quiz */
    const char *solution;                      /* quiz only, may be NULL or "" */
} tgl_poll_new;
/* Groups, channels we may post to, bots and Saved Messages, unless the chat forbids polls. */
int tgl_chats_poll_can_create(tgl_chats *s, tgl_peer p);
/* [net] messages.sendMedia. reply_to 0 = none. *random_id: 0 the first time; pass the same value again when retrying, so
 * that a poll is never sent twice. TGL_ERR_ARG: the text does not fit the limits. */
int tgl_chats_poll_create(tgl_chats *s, tgl_peer p, const tgl_poll_new *n, int reply_to, int64_t *random_id);
/* [net] Closes an own poll of the open chat (messages.editMessage). */
int tgl_chats_poll_stop(tgl_chats *s, tgl_peer p, int msg_id);
#endif
