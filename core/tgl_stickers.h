/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The sticker library of the logged in account: installed sets, the contents of the sets that were opened, recent and favourite
 * stickers, and installing a set. It sits next to the chat store (it needs its client), sending goes through the store
 * (tgl_chats_send_sticker_begin) so that pending, retry and random_id behave like any other message. Downloads go through tgl_media.
 *
 * Client thread only. [net] functions block like tgl_client_call and return its error codes; their refusals never arm the chat
 * store's flood timer. "Not modified" answers (by the server's hashes) keep what is held. Masks and custom emoji sets are left out. */
#ifndef TGL_STICKERS_H
#define TGL_STICKERS_H
#include "tgl_media.h"

struct tgl_chats;

#define TGL_STK_MAX_SETS     200
#define TGL_STK_MAX_PER_SET  200
#define TGL_STK_MAX_RECENT   60     /* recents and favourites shown */
#define TGL_STK_LOADED_SETS  6      /* contents of this many sets stay in memory, the least recently opened one goes first */

/* Everything about one sticker document: plain data. It holds an access hash and a file reference: never log it. */
typedef struct {
    int64_t id, access_hash;
    int64_t set_id, set_hash;              /* its set (access hash of the set), 0 when unknown */
    int dc, size, file_ref_len, w, h;
    int thumb_w, thumb_h;
    int kind;                              /* 1 static WebP, 2 Lottie, 3 video (WebM), 0 other: 2 and 3 are shown by their thumbnail only */
    int mask;
    char thumb_type[4];                    /* downloadable thumbnail size, "" = none */
    char alt[32];                          /* the emoji it stands for */
    char set_name[48];                     /* short name when the server gave it instead of the id */
    uint8_t file_ref[TGL_MEDIA_MAX_FILEREF];
} tgl_sticker_doc;

typedef struct {
    int64_t id, access_hash;
    int count, installed;
    int loaded;                            /* its contents are in memory */
    int has_thumb, thumb_version;          /* the set's own icon (inputStickerSetThumb) */
    int64_t cover_id;                      /* first sticker, known once the set was opened (0 before) */
    const char *title, *short_name;        /* valid until the next call into the library */
} tgl_sticker_set_view;

typedef enum { TGL_STK_RECENT = 0, TGL_STK_FAVED, TGL_STK_SET } tgl_stk_source;

typedef struct tgl_stickers tgl_stickers;

tgl_stickers *tgl_stickers_new(struct tgl_chats *chats);     /* borrows chats; free before it */
void tgl_stickers_free(tgl_stickers *l);
void tgl_stickers_clear(tgl_stickers *l);                    /* also done by the store on logout */
unsigned tgl_stickers_rev(const tgl_stickers *l);            /* anything listed changed */

int tgl_stickers_load_sets(tgl_stickers *l);                 /* [net] messages.getAllStickers with its hash */
int tgl_stickers_load_recent(tgl_stickers *l);               /* [net] messages.getRecentStickers */
int tgl_stickers_load_faved(tgl_stickers *l);                /* [net] messages.getFavedStickers */
int tgl_stickers_load_set(tgl_stickers *l, int64_t set_id);  /* [net] messages.getStickerSet of one installed set */
int tgl_stickers_sets_loaded(const tgl_stickers *l);         /* the list was received once (also from the cache) */

size_t tgl_stickers_set_count(const tgl_stickers *l);
int tgl_stickers_set_at(const tgl_stickers *l, size_t i, tgl_sticker_set_view *out);
/* set_id is only used with TGL_STK_SET. */
size_t tgl_stickers_count(const tgl_stickers *l, tgl_stk_source src, int64_t set_id);
int tgl_stickers_at(const tgl_stickers *l, tgl_stk_source src, int64_t set_id, size_t i, tgl_sticker_doc *out);
int tgl_stickers_find(const tgl_stickers *l, int64_t doc_id, tgl_sticker_doc *out);

/* Download references. thumb != 0: the real thumbnail. TGL_ERR_ARG: unknown, none, or (file) not a static WebP within the limit. */
int tgl_stickers_ref(const tgl_stickers *l, int64_t doc_id, int thumb, tgl_media_ref *ref);
int tgl_stickers_set_thumb_ref(const tgl_stickers *l, int64_t set_id, tgl_media_ref *ref);

/* [net] The set a received sticker belongs to (doc->set_id / set_hash or set_name): title, count, installed or not. An installed
 * set is answered without a request. TGL_ERR_ARG: the sticker names no set. out's strings live until the next call. */
int tgl_stickers_resolve(tgl_stickers *l, const tgl_sticker_doc *doc, tgl_sticker_set_view *out);
int tgl_stickers_install(tgl_stickers *l, int64_t set_id, int64_t access_hash);   /* [net] messages.installStickerSet, then the list */

/* Set list, recents and favourites (never set contents) as a plaintext blob: seal it (tgl_cache.h) before writing. */
int tgl_stickers_export(const tgl_stickers *l, uint8_t **out, size_t *n);
int tgl_stickers_import(tgl_stickers *l, const uint8_t *p, size_t n);       /* only into an empty library; hostile input */
#endif
