/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* What a bot puts under a message or in place of the keyboard (ReplyMarkup). Pure. Server data is untrusted: the parser keeps
 * only what fits the caps below, in one flat block that is also its snapshot form. */
#ifndef TGL_MARKUP_H
#define TGL_MARKUP_H
#include "tgl_schema.h"

#define TGL_MK_MAX_ROWS 24
#define TGL_MK_MAX_PER_ROW 8
#define TGL_MK_MAX_BUTTONS 100
#define TGL_MK_MAX_TEXT 128            /* bytes of a label or placeholder */
#define TGL_MK_MAX_CALLBACK 64         /* bytes of callback data, as the protocol allows */
#define TGL_MK_MAX_URL 1024
#define TGL_MK_MAX_COPY 1024
#define TGL_MK_MAX_QUERY 512
#define TGL_MK_MAX_BYTES 12288         /* the whole block: what does not fit is left out */

enum { TGL_MK_INLINE = 1, TGL_MK_KEYBOARD = 2, TGL_MK_HIDE = 3, TGL_MK_FORCE = 4 };
enum { TGL_MKF_RESIZE = 1, TGL_MKF_SINGLE_USE = 2, TGL_MKF_SELECTIVE = 4, TGL_MKF_PERSISTENT = 8,
       TGL_MKF_FORCE_REPLY = 16, TGL_MKF_FOR_ME = 32 /* the message mentions us or answers us: selective applies */ };
enum { TGL_BTN_TEXT = 1,               /* reply keyboard: the label is sent */
       TGL_BTN_CALLBACK, TGL_BTN_URL,
       TGL_BTN_URL_AUTH,               /* opened like a plain address: no login is ever granted */
       TGL_BTN_COPY, TGL_BTN_SWITCH, TGL_BTN_PHONE, TGL_BTN_PROFILE /* data: user id, 8 bytes */, TGL_BTN_DISABLED,
       TGL_BTN_UNSUPPORTED };          /* web apps, games, payments, password callbacks, location, polls...; also too long data */
enum { TGL_BTNF_SAME_PEER = 1, TGL_BTNF_PRIMARY = 2, TGL_BTNF_DANGER = 4, TGL_BTNF_SUCCESS = 8 };

/* One allocation (tgl_markup_size): copy with tgl_markup_dup, release with free. NULL = none. */
typedef struct { uint16_t len; uint8_t d[]; } tgl_markup;

typedef struct {
    int type, flags;
    const char *text;                  /* NUL-terminated, inside the block */
    const uint8_t *data; size_t len;   /* callback data, address, text to copy or inline query; data[len] is 0 */
} tgl_button;

/* bot_id: the bot behind the message (via_bot_id, else the sender). Unknown or empty markup gives NULL. */
tgl_markup *tgl_markup_parse(const tgl_value *reply_markup, int64_t bot_id, int mentioned);
size_t tgl_markup_size(const tgl_markup *m);
tgl_markup *tgl_markup_dup(const tgl_markup *m);
int tgl_markup_equal(const tgl_markup *a, const tgl_markup *b);
int tgl_markup_kind(const tgl_markup *m);                 /* 0 for NULL */
int tgl_markup_flags(const tgl_markup *m);
int64_t tgl_markup_bot(const tgl_markup *m);
/* The placeholder of the input field (not NUL-terminated in the block: copied into out). */
void tgl_markup_placeholder(const tgl_markup *m, char out[TGL_MK_MAX_TEXT + 1]);
int tgl_markup_rows(const tgl_markup *m);
int tgl_markup_row_count(const tgl_markup *m, int row);
int tgl_markup_button(const tgl_markup *m, int row, int col, tgl_button *out);     /* 0: no such button */
/* Snapshot form: the block itself. unpack is strict (*bad), n = 0 is "none". */
size_t tgl_markup_pack(const tgl_markup *m, uint8_t *out);
tgl_markup *tgl_markup_unpack(const uint8_t *p, size_t n, int *bad);

/* May an address given by a bot be opened? 0: no. 1: a web address (http/https). 2: a public name (tg://resolve?domain=x),
 * written to name (33 bytes). Anything with blanks or control characters is refused. */
int tgl_markup_url_ok(const char *url, char name[33]);

/* What the chat's messages ask of the input area. msg(ctx, i) gives message i of n (oldest first): its server id (0: not sent
 * yet), whether it is ours, and its markup. group: selective markups count only when meant for us. */
typedef const tgl_markup *(*tgl_markup_msg_fn)(void *ctx, size_t i, int *id, int *out);
typedef struct {
    int kb_id;                         /* message whose reply keyboard is in force, 0 = none */
    int force_id;                      /* message to answer (force reply) that nothing of ours followed, 0 = none */
} tgl_markup_state;
void tgl_markup_scan(tgl_markup_msg_fn msg, void *ctx, size_t n, int group, tgl_markup_state *out);
#endif
