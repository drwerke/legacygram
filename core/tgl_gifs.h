/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Sending GIFs: the account's saved GIFs and the search through the server's GIF bot. Like the sticker library it sits next to the
 * chat store (which it borrows and hooks into) and sends through it (tgl_chats_send_gif_begin), so that pending, retry and random_id
 * behave like any other message. A GIF is never uploaded and nothing comes from other servers: only documents Telegram already has.
 *
 * Client thread only. [net] functions block like tgl_client_call and return its error codes; their refusals never arm the chat
 * store's flood timer. Everything is memory only and bounded. */
#ifndef TGL_GIFS_H
#define TGL_GIFS_H
#include "tgl_chats.h"

#define TGL_GIFS_MAX_SAVED    200
#define TGL_GIFS_MAX_RESULTS  120          /* of one query, all pages */
#define TGL_GIFS_PAGE         24           /* new results taken from one page */
#define TGL_GIFS_MAX_QUERY    128          /* bytes */
#define TGL_GIFS_MAX_THUMB    384          /* stripped thumbnail, as elsewhere in the store */
#define TGL_GIFS_STALE_S      3600         /* the saved list is read again when older than this */
#define TGL_GIFS_ERR_BOT      (-90)        /* the search bot's name is unknown or is not a bot */

/* One GIF document: plain data. It holds an access hash and a file reference: never log it. */
typedef struct {
    tgl_sticker_doc doc;                   /* id, access_hash, file reference, dc, size, pixels, real thumbnail (kind unused) */
    uint8_t mp4;                           /* 1: video/mp4, 0: image/gif */
    uint16_t nthumb;
    uint8_t thumb[TGL_GIFS_MAX_THUMB];     /* stripped thumbnail */
} tgl_gif_doc;

typedef enum { TGL_GIFS_SAVED = 0, TGL_GIFS_RESULTS } tgl_gifs_src;

typedef struct tgl_gifs tgl_gifs;
tgl_gifs *tgl_gifs_new(tgl_chats *chats);              /* borrows chats; free before it */
void tgl_gifs_free(tgl_gifs *g);
void tgl_gifs_clear(tgl_gifs *g);                      /* also done by the store on logout */
unsigned tgl_gifs_rev(const tgl_gifs *g);              /* anything listed changed */

size_t tgl_gifs_count(const tgl_gifs *g, tgl_gifs_src src);
int tgl_gifs_at(const tgl_gifs *g, tgl_gifs_src src, size_t i, tgl_gif_doc *out);
int tgl_gifs_find(const tgl_gifs *g, int64_t doc_id, tgl_gif_doc *out);        /* saved first, then results */
int tgl_gifs_thumb_ref(const tgl_gifs *g, int64_t doc_id, tgl_media_ref *ref); /* the small JPEG; TGL_ERR_ARG: unknown or none */

/* ---- saved GIFs ---- */
int tgl_gifs_saved_loaded(const tgl_gifs *g);
int tgl_gifs_saved_stale(const tgl_gifs *g);           /* never read, changed elsewhere (updateSavedGifs) or old */
int tgl_gifs_load_saved(tgl_gifs *g);                  /* [net] messages.getSavedGifs with its hash; nothing to do unless stale */
int tgl_gifs_is_saved(const tgl_gifs *g, int64_t doc_id);
int tgl_gifs_save(tgl_gifs *g, int64_t doc_id, int unsave);   /* [net] messages.saveGif of a GIF of either list */
/* [net] The same for the GIF of message i of the open chat. TGL_CHATS_ERR_RIGHTS: protected or view-once content. */
int tgl_gifs_save_message(tgl_gifs *g, size_t i, int unsave);

/* ---- search ---- */
/* No network. Sets what is searched for in chat `peer`; returns the query's number (> 0). The same query in the same chat keeps its
 * results while the bot's cache_time lasts; anything else drops them. Fewer than 2 characters: nothing is searched. */
unsigned tgl_gifs_query(tgl_gifs *g, tgl_peer peer, const char *query);
/* [net] The first page of query `gen` when it has none yet, else (more != 0) the next one. A number that is not the current query
 * does nothing, and an answer arriving for one is dropped (TGL_OK in both cases). */
int tgl_gifs_search(tgl_gifs *g, unsigned gen, int more);
int tgl_gifs_searched(const tgl_gifs *g);              /* the first page of the current query is there (or nothing is to be searched) */
int tgl_gifs_complete(const tgl_gifs *g);              /* no further page */
const char *tgl_gifs_bot_name(const tgl_gifs *g);      /* the configured name ("gif" by default), valid until the next call */

/* A PENDING GIF in the OPEN chat (and thread): local_id, then tgl_chats_send_set_reply / _perform / _discard like any message. A
 * saved GIF goes as a document; a search result through the bot (messages.sendInlineBotResult), falling back to the document
 * when the bot's answer has expired. */
int64_t tgl_gifs_send_begin(tgl_gifs *g, tgl_gifs_src src, int64_t doc_id);

/* ---- the store's side (tgl_chats_gifs.inc) ---- */
int64_t tgl_chats_send_gif_begin(tgl_chats *s, const tgl_gif_doc *doc, int64_t query_id, const char *result_id);
/* The GIF of message i of the open chat. TGL_ERR_ARG: no GIF there; TGL_CHATS_ERR_RIGHTS: it may not be saved. */
int tgl_chats_message_gif_doc(const tgl_chats *s, size_t i, tgl_gif_doc *out);
/* A Document of an animation -> out. 0: not a GIF we can send (or hostile). */
int tgl_chats_x_gif_doc(const tgl_value *document, tgl_gif_doc *out);
typedef struct {
    void *ctx;
    int (*refresh)(void *ctx, tgl_sticker_doc *doc);   /* a file reference expired; TGL_ERR_ARG: not one of ours */
    void (*changed)(void *ctx);                        /* updateSavedGifs */
    void (*clear)(void *ctx);
} tgl_gif_hooks;
void tgl_chats_x_set_gif_hooks(tgl_chats *s, const tgl_gif_hooks *h);
#endif
