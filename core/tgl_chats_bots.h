/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* What a bot's buttons do, on top of the chat store: callback answers, sharing our own number, the list of commands. Client
 * thread only; [net] blocks like tgl_client_call. */
#ifndef TGL_CHATS_BOTS_H
#define TGL_CHATS_BOTS_H
#include "tgl_chats.h"

#define TGL_BOT_CMDS_MAX 100
#define TGL_BOT_CMD_NAME 33            /* bytes, NUL included */
#define TGL_BOT_CMD_DESC 129
typedef struct {
    int64_t bot;
    char command[TGL_BOT_CMD_NAME], description[TGL_BOT_CMD_DESC];
    char suffix[34];                   /* "@name" when several bots share the chat, else "" */
} tgl_bot_command;

typedef struct {                       /* lives inside the store (zeroed = empty) */
    tgl_peer chat;                     /* whose commands these are */
    tgl_bot_command *cmds; int ncmds, loaded;
} tgl_bots_state;
void tgl_bots_state_clear(tgl_bots_state *st);
tgl_bots_state *tgl_chats_x_bots_state(tgl_chats *s);         /* tgl_chats.c */

#define TGL_BOT_ANSWER_TEXT 801
typedef struct {
    int timeout;                       /* the bot did not answer in time: normal, nothing to show */
    int alert;                         /* message wants a box, not a passing notice */
    char message[TGL_BOT_ANSWER_TEXT]; /* "" = none */
    char url[TGL_MK_MAX_URL + 1];      /* "" = none; to be asked about before it is opened */
} tgl_bot_answer;

/* [net] messages.getBotCallbackAnswer for the callback button at (row, col) of message msg_id; the data is the store's own.
 * TGL_ERR_ARG: no such button. */
int tgl_chats_bot_callback(tgl_chats *s, tgl_peer p, int msg_id, int row, int col, tgl_bot_answer *out);
/* [net] Sends our own contact card to chat p (answering reply_id, 0 = none). Only after the user agreed. */
int tgl_chats_bot_share_phone(tgl_chats *s, tgl_peer p, int reply_id);
/* [net] Reads the commands of the bots of chat p (once per chat until another is asked for). */
int tgl_chats_bot_commands_load(tgl_chats *s, tgl_peer p);
/* Local: how many commands are known for p, -1 not read yet; up to max copied to out (may be NULL with max 0). */
int tgl_chats_bot_commands(const tgl_chats *s, tgl_peer p, tgl_bot_command *out, int max);
/* The public name of a bot the store knows, "" otherwise. */
const char *tgl_chats_bot_username(const tgl_chats *s, int64_t bot_id);
#endif
