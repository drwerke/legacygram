/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The reactions of one message as the store keeps them: counts per reaction and which of them are ours. Pure. */
#ifndef TGL_REACT_H
#define TGL_REACT_H
#include "tgl_schema.h"

#define TGL_REACT_MAX 16           /* distinct reactions kept per message */
#define TGL_REACT_EMOJI 32         /* bytes of one emoji reaction, NUL included */
enum { TGL_REACT_UNICODE = 1, TGL_REACT_CUSTOM = 2, TGL_REACT_PAID = 3 };

typedef struct {
    uint8_t kind;
    uint8_t mine;                  /* 0 not ours, else 1 + the order we chose it in */
    int32_t count;
    int64_t doc;                   /* custom emoji document */
    char emoji[TGL_REACT_EMOJI];   /* TGL_REACT_UNICODE only */
} tgl_reaction;

/* One allocation (tgl_react_size): copy with tgl_react_dup, release with free. NULL = no reactions. */
typedef struct {
    uint8_t n, can_list;           /* can_list: the server lets us ask who reacted */
    uint8_t min;                   /* the server left our own choice out of this copy */
    tgl_reaction r[];
} tgl_react;

size_t tgl_react_size(const tgl_react *x);
tgl_react *tgl_react_dup(const tgl_react *x);
int tgl_react_equal(const tgl_react *a, const tgl_react *b);
tgl_react *tgl_react_parse(const tgl_value *message_reactions);
/* A "min" copy says nothing about our choice: take it over from what was known. */
void tgl_react_keep_mine(tgl_react *fresh, const tgl_react *old);
/* What x looks like after we tap `emoji`: removed if it was ours; otherwise added, replacing our previous one (when we
 * already have several, which only paying accounts can, it is added to them). *changed = 0 when nothing can be done. */
tgl_react *tgl_react_toggle(const tgl_react *x, const char *emoji, int *changed);
/* Our chosen unicode and custom reactions as Vector<Reaction> for messages.sendReaction (empty = remove all). */
tgl_value *tgl_react_mine_tl(const tgl_react *x, const tgl_schema *sc);
/* Snapshot form; out = NULL returns the size. unpack is strict (*bad), n = 0 is "none". */
size_t tgl_react_pack(const tgl_react *x, uint8_t *out);
tgl_react *tgl_react_unpack(const uint8_t *p, size_t n, int *bad);
#endif
