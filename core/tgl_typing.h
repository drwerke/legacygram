/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* "typing...": who is doing what in which chat (incoming), and when our own messages.setTyping is due (outgoing).
 * Pure logic with a caller supplied monotonic clock in milliseconds; no network, no allocation. One thread per object. */
#ifndef TGL_TYPING_H
#define TGL_TYPING_H
#include <stddef.h>
#include <stdint.h>

typedef enum {
    TGL_TYPING_NONE = 0 /* cancelled */, TGL_TYPING_TEXT, TGL_TYPING_REC_VOICE, TGL_TYPING_REC_VIDEO, TGL_TYPING_SEND_PHOTO,
    TGL_TYPING_SEND_FILE, TGL_TYPING_SEND_VOICE, TGL_TYPING_SEND_VIDEO
} tgl_typing_action;

#define TGL_TYPING_TTL_MS     6000      /* an action not repeated within this time is over */
#define TGL_TYPING_RESEND_MS  5000      /* ours is repeated at most this often */
#define TGL_TYPING_MAX        32        /* entries kept; the one that expires first makes room */

typedef struct { int type; int64_t chat, user; int action; int64_t until; } tgl_typing_entry;
typedef struct { tgl_typing_entry e[TGL_TYPING_MAX]; size_t n; unsigned rev; } tgl_typing_table;

/* `type` is a tgl_peer_type. action NONE removes the entry. */
void tgl_typing_set(tgl_typing_table *t, int type, int64_t chat, int64_t user, int action, int64_t now_ms);
/* A message from `user` arrived in the chat: what they were doing is done. */
void tgl_typing_message(tgl_typing_table *t, int type, int64_t chat, int64_t user);
/* The live entries of one chat, the most recently started first; returns how many there are (may exceed max). */
size_t tgl_typing_get(const tgl_typing_table *t, int type, int64_t chat, int64_t now_ms, tgl_typing_entry *out, size_t max);

/* What we last told the server. */
typedef struct { int type; int64_t chat; int action; int64_t sent_ms; } tgl_typing_out;
/* 1: messages.setTyping with `action` is due now (and is remembered as sent). NONE (cancel) is due only when something we
 * sent for this chat is still being shown to the others. */
int tgl_typing_due(tgl_typing_out *o, int type, int64_t chat, int action, int64_t now_ms);
/* A message went out: the server has ended the action by itself. */
void tgl_typing_out_reset(tgl_typing_out *o);
#endif
