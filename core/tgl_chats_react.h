/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Choosing reactions and asking who reacted, on top of the chat store. Client thread only; [net] blocks like tgl_client_call. */
#ifndef TGL_CHATS_REACT_H
#define TGL_CHATS_REACT_H
#include "tgl_chats.h"

#define TGL_ALLOWED_MAX 96
#define TGL_REACT_INFLIGHT 4
typedef struct {                  /* lives inside the store (zeroed = empty) */
    char all[TGL_ALLOWED_MAX][TGL_REACT_EMOJI]; uint8_t premium[TGL_ALLOWED_MAX]; int nall;
    tgl_peer chat;                /* the group or channel whose setting is below */
    int chat_all;                 /* every reaction */
    char some[TGL_ALLOWED_MAX][TGL_REACT_EMOJI]; int nsome;
    struct { tgl_peer p; int id, used; tgl_react *before; } fly[TGL_REACT_INFLIGHT];
    unsigned fly_at;
    tgl_peer poll_peer; int64_t poll_at;
} tgl_react_state;
void tgl_react_state_clear(tgl_react_state *st);
tgl_react_state *tgl_chats_x_react_state(tgl_chats *s);       /* tgl_chats.c */

/* [net] Reads the reactions that exist (once) and, for a group or channel, the ones its settings allow. */
int tgl_chats_react_load(tgl_chats *s, tgl_peer p);
/* What may be offered in chat p as far as loaded: -1 nothing known yet, else how many were written to out (0: reactions
 * are off there). Reactions for paying accounts only are not offered. */
int tgl_chats_react_allowed(tgl_chats *s, tgl_peer p, char out[][TGL_REACT_EMOJI], int max);
/* Local: taps `emoji` on message msg_id and shows the result at once. TGL_ERR_ARG: no such message. */
int tgl_chats_react_begin(tgl_chats *s, tgl_peer p, int msg_id, const char *emoji);
/* [net] messages.sendReaction with what begin left; on an error the earlier state comes back. */
int tgl_chats_react_send(tgl_chats *s, tgl_peer p, int msg_id);
/* Local: the request never went out (offline): back to the earlier state. Nothing to do after send answered. */
void tgl_chats_react_undo(tgl_chats *s, tgl_peer p, int msg_id);
/* [net] In groups and channels the counts are not always pushed: asks for the newest messages of the open chat, at most
 * every 20 s. Returns 1 when a request was made. */
int tgl_chats_react_poll(tgl_chats *s);

#define TGL_REACTORS_MAX 100
typedef struct { tgl_peer who; int date; int kind; char emoji[TGL_REACT_EMOJI]; } tgl_reactor;
typedef struct { int total, count; tgl_reactor e[TGL_REACTORS_MAX]; } tgl_reactor_list;
/* [net] messages.getMessageReactionsList, the newest TGL_REACTORS_MAX. Who they are is merged into the store. */
int tgl_chats_react_list(tgl_chats *s, tgl_peer p, int msg_id, tgl_reactor_list *out);
#endif
