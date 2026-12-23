/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Message formatting (MessageEntity): a compact, validated copy of the entities of one text, the markers the composer
 * accepts (**bold**, __italic__, `code`), and the adjustment of entities when a text is edited.
 *
 * Offsets and lengths are UTF-16 code units, as on the wire and in NSString. Every list is built against its text: an
 * entity is inside the text, never empty and never splits a surrogate pair. Server data is untrusted. Pure, no globals. */
#ifndef TGL_FMT_H
#define TGL_FMT_H
#include "tgl_schema.h"

typedef enum {
    TGL_FMT_BOLD = 1, TGL_FMT_ITALIC, TGL_FMT_UNDERLINE, TGL_FMT_STRIKE, TGL_FMT_CODE, TGL_FMT_PRE /* str = language */,
    TGL_FMT_QUOTE /* flags 1 = collapsed */, TGL_FMT_SPOILER, TGL_FMT_TEXT_URL /* str = address */, TGL_FMT_URL,
    TGL_FMT_EMAIL, TGL_FMT_PHONE, TGL_FMT_MENTION, TGL_FMT_HASHTAG, TGL_FMT_MENTION_NAME /* id = user */,
    TGL_FMT_CUSTOM_EMOJI /* id = document */, TGL_FMT_DATE /* id = unix time, flags = the wire flags */, TGL_FMT_TYPES
} tgl_fmt_type;

#define TGL_FMT_MAX 100            /* entities kept of one text (the server's own limit) */
#define TGL_FMT_MAX_STR 2048       /* bytes of one address or language */

typedef struct {
    uint8_t type, flags;
    uint16_t slen;
    uint32_t off, len;
    uint32_t str;                  /* into the pool that follows the entries */
    int64_t id;
} tgl_fmt_ent;

/* One allocation of `bytes` bytes: copy it with memcpy (tgl_fmt_dup), release it with free. NULL = no formatting. */
typedef struct {
    uint32_t n, bytes;
    tgl_fmt_ent e[];
} tgl_fmt;

const char *tgl_fmt_str(const tgl_fmt *f, size_t i);          /* NUL terminated, "" when the entity has none */
tgl_fmt *tgl_fmt_dup(const tgl_fmt *f);
int tgl_fmt_equal(const tgl_fmt *a, const tgl_fmt *b);

/* Validates `n` entities (strs[i] may be NULL) against `text` (UTF-8): clips to the text, widens a boundary that falls
 * inside a surrogate pair, drops what is empty or unknown, keeps at most TGL_FMT_MAX, ordered by offset then longest first. */
tgl_fmt *tgl_fmt_make(const tgl_fmt_ent *list, const char *const *strs, size_t n, const char *text);
/* Vector<MessageEntity> as received -> tgl_fmt. Unknown kinds are dropped. */
tgl_fmt *tgl_fmt_parse(const tgl_value *vec, const char *text);

/* InputUser of a mentioned user (ownership passes on), NULL when unknown: the mention is then dropped. */
typedef tgl_value *(*tgl_fmt_user_fn)(void *ctx, int64_t user_id);
/* Vector<MessageEntity> to send: what the server cannot find in plain text by itself. NULL when there is nothing. */
tgl_value *tgl_fmt_to_tl(const tgl_fmt *f, const tgl_schema *sc, tgl_fmt_user_fn user, void *ctx);

/* Turns **bold**, __italic__ and `code` into entities. A marker counts only at a word boundary (so URLs and identifiers
 * survive) and around text that neither starts nor ends with a space; nothing is read inside code. Returns the text
 * without the markers (malloc'ed, caller frees; NULL: out of memory) and *out = their entities or NULL. */
char *tgl_fmt_markers(const char *text, tgl_fmt **out);

/* The entities of `old_text` carried over to `new_text` (an edit): what was not touched keeps its formatting, text typed
 * inside an entity extends it, a piece that moved is followed, the rest of a partly rewritten entity is kept. */
tgl_fmt *tgl_fmt_adjust(const tgl_fmt *f, const char *old_text, const char *new_text);
/* Both lists (either may be NULL) over `text`; b's entities shifted by `shift` units. */
tgl_fmt *tgl_fmt_merge(const tgl_fmt *a, const tgl_fmt *b, uint32_t shift, const char *text);
/* Copy of `text` with every hidden (spoiler) character replaced by a block; NULL when there is no spoiler. */
char *tgl_fmt_mask(const char *text, const tgl_fmt *f);
uint32_t tgl_fmt_units(const char *text, size_t n);           /* UTF-16 length of n bytes of UTF-8 */

/* Flat form for the snapshot. tgl_fmt_pack with out = NULL returns the size. tgl_fmt_unpack is strict: it returns NULL
 * and sets *bad on any malformed byte or entity outside the text (n = 0 is a valid "none"). */
size_t tgl_fmt_pack(const tgl_fmt *f, uint8_t *out);
tgl_fmt *tgl_fmt_unpack(const uint8_t *p, size_t n, const char *text, int *bad);
#endif
