/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See tgl_react.h. */
#include "tgl_react.h"
#include <stdlib.h>
#include <string.h>

size_t tgl_react_size(const tgl_react *x) { return x ? sizeof *x + x->n * sizeof x->r[0] : 0; }

tgl_react *tgl_react_dup(const tgl_react *x)
{
    tgl_react *d;
    if (!x || !(d = (tgl_react *)malloc(tgl_react_size(x))))
        return NULL;
    memcpy(d, x, tgl_react_size(x));
    return d;
}

int tgl_react_equal(const tgl_react *a, const tgl_react *b)
{
    if (!a || !b)
        return a == b;
    return a->n == b->n && memcmp(a, b, tgl_react_size(a)) == 0;
}

static tgl_react *make(const tgl_reaction *r, size_t n, int can_list, int min)
{
    tgl_react *x;
    if (!n || !(x = (tgl_react *)calloc(1, sizeof *x + n * sizeof x->r[0])))
        return NULL;
    x->n = (uint8_t)n; x->can_list = can_list != 0; x->min = min != 0;
    memcpy(x->r, r, n * sizeof *r);
    return x;
}

static int same(const tgl_reaction *a, const tgl_reaction *b)
{
    return a->kind == b->kind && a->doc == b->doc && strcmp(a->emoji, b->emoji) == 0;
}

static int flag(const tgl_value *o, const char *k)
{
    const tgl_value *v = tgl_get(o, k);
    return v && (v->kind == TGL_V_BOOL || v->kind == TGL_V_INT) && v->i != 0;
}

tgl_react *tgl_react_parse(const tgl_value *mr)
{
    tgl_reaction r[TGL_REACT_MAX];
    const tgl_value *vec = tgl_get(mr, "results");
    size_t i, k = 0, n, j;
    if (!vec || vec->kind != TGL_V_VECTOR || !vec->items)
        return NULL;
    n = vec->count < 256 ? vec->count : 256;
    for (i = 0; i < n; i++) {
        const tgl_value *rc = vec->items[i], *re = tgl_get(rc, "reaction"), *c = tgl_get(rc, "count"),
                        *order = tgl_get(rc, "chosen_order"), *s;
        tgl_reaction x;
        if (!re || re->kind != TGL_V_OBJECT || !re->name || !c || c->i <= 0 || c->i > 0x7fffffff)
            continue;
        memset(&x, 0, sizeof x);
        x.count = (int32_t)c->i;
        if (order && order->i >= 0 && order->i < 100)
            x.mine = (uint8_t)(order->i + 1);
        if (strcmp(re->name, "reactionEmoji") == 0) {
            s = tgl_get(re, "emoticon");
            if (!s || s->kind != TGL_V_BYTES || !s->nbytes || s->nbytes >= TGL_REACT_EMOJI || memchr(s->bytes, 0, s->nbytes))
                continue;
            x.kind = TGL_REACT_UNICODE;
            memcpy(x.emoji, s->bytes, s->nbytes);
        } else if (strcmp(re->name, "reactionCustomEmoji") == 0) {
            s = tgl_get(re, "document_id");
            x.kind = TGL_REACT_CUSTOM;
            x.doc = s ? s->i : 0;
        } else if (strcmp(re->name, "reactionPaid") == 0) {
            x.kind = TGL_REACT_PAID;
        } else {
            continue;
        }
        for (j = 0; j < k && !same(&r[j], &x); j++)
            ;
        if (j < k)
            continue;
        if (k < TGL_REACT_MAX) {
            r[k++] = x;
        } else if (x.mine) {                        /* ours is always shown */
            for (j = k; j > 0; j--)
                if (!r[j - 1].mine) { r[j - 1] = x; break; }
        }
    }
    return make(r, k, flag(mr, "can_see_list"), flag(mr, "min"));
}

void tgl_react_keep_mine(tgl_react *fresh, const tgl_react *old)
{
    size_t i, j;
    if (!fresh || !fresh->min)
        return;
    for (i = 0; i < fresh->n; i++) {
        fresh->r[i].mine = 0;
        for (j = 0; old && j < old->n; j++)
            if (same(&fresh->r[i], &old->r[j]))
                fresh->r[i].mine = old->r[j].mine;
    }
    fresh->min = 0;
    if (old && old->can_list)
        fresh->can_list = 1;
}

tgl_react *tgl_react_toggle(const tgl_react *x, const char *emoji, int *changed)
{
    tgl_reaction r[TGL_REACT_MAX + 1];
    size_t i, k = 0, at = (size_t)-1, len;
    int mine = 0, was = 0, top = 0;
    *changed = 0;
    if (!emoji || !(len = strlen(emoji)) || len >= TGL_REACT_EMOJI)
        return tgl_react_dup(x);
    for (i = 0; x && i < x->n; i++) {
        r[k] = x->r[i];
        if (r[k].mine && r[k].kind != TGL_REACT_PAID) {
            mine++;
            if (r[k].mine > top)
                top = r[k].mine;
        }
        if (r[k].kind == TGL_REACT_UNICODE && strcmp(r[k].emoji, emoji) == 0) {
            at = k;
            was = r[k].mine != 0;
        }
        k++;
    }
    if (at == (size_t)-1) {
        if (k >= TGL_REACT_MAX)
            return tgl_react_dup(x);
        memset(&r[k], 0, sizeof r[k]);
        r[k].kind = TGL_REACT_UNICODE;
        memcpy(r[k].emoji, emoji, len);
        at = k++;
    }
    if (was) {
        r[at].mine = 0;
        r[at].count--;
    } else {
        if (mine == 1)                              /* one reaction: the new one takes the place of the old */
            for (i = 0; i < k; i++)
                if (r[i].mine && r[i].kind != TGL_REACT_PAID) {
                    r[i].mine = 0;
                    r[i].count--;
                    top = 0;
                }
        r[at].mine = (uint8_t)(top + 1);
        r[at].count++;
    }
    for (i = 0, len = 0; i < k; i++)
        if (r[i].count > 0)
            r[len++] = r[i];
    *changed = 1;
    return make(r, len, x ? x->can_list : 0, 0);
}

tgl_value *tgl_react_mine_tl(const tgl_react *x, const tgl_schema *sc)
{
    tgl_value *vec = tgl_v_vector(), *o;
    int order;
    size_t i;
    for (order = 1; vec && x && order < 101; order++)
        for (i = 0; i < x->n; i++) {
            const tgl_reaction *r = &x->r[i];
            if (r->mine != order || r->kind == TGL_REACT_PAID)
                continue;
            o = tgl_v_object(sc, r->kind == TGL_REACT_CUSTOM ? "reactionCustomEmoji" : "reactionEmoji");
            if (!o || (r->kind == TGL_REACT_CUSTOM ? tgl_v_set(o, "document_id", tgl_v_int(r->doc))
                                                   : tgl_v_set(o, "emoticon", tgl_v_str(r->emoji))) != TGL_OK ||
                tgl_v_push(vec, o) != TGL_OK) {
                tgl_value_free(vec);
                return NULL;
            }
        }
    return vec;
}

#define REC (1 + 1 + 4 + 8 + TGL_REACT_EMOJI)

size_t tgl_react_pack(const tgl_react *x, uint8_t *out)
{
    size_t i, j;
    if (!x)
        return 0;
    if (out) {
        out[0] = x->can_list;
        for (i = 0; i < x->n; i++) {
            uint8_t *d = out + 1 + i * REC;
            const tgl_reaction *r = &x->r[i];
            d[0] = r->kind; d[1] = r->mine;
            for (j = 0; j < 4; j++)
                d[2 + j] = (uint8_t)((uint32_t)r->count >> (8 * j));
            for (j = 0; j < 8; j++)
                d[6 + j] = (uint8_t)((uint64_t)r->doc >> (8 * j));
            memcpy(d + 14, r->emoji, TGL_REACT_EMOJI);
        }
    }
    return 1 + (size_t)x->n * REC;
}

tgl_react *tgl_react_unpack(const uint8_t *p, size_t n, int *bad)
{
    tgl_reaction r[TGL_REACT_MAX];
    size_t i, j, k;
    if (!n)
        return NULL;
    if (n < 1 + REC || (n - 1) % REC || (k = (n - 1) / REC) > TGL_REACT_MAX || p[0] > 1)
        goto fail;
    memset(r, 0, sizeof r);
    for (i = 0; i < k; i++) {
        const uint8_t *d = p + 1 + i * REC;
        uint32_t c = 0;
        uint64_t doc = 0;
        for (j = 0; j < 4; j++)
            c |= (uint32_t)d[2 + j] << (8 * j);
        for (j = 0; j < 8; j++)
            doc |= (uint64_t)d[6 + j] << (8 * j);
        if (d[0] < TGL_REACT_UNICODE || d[0] > TGL_REACT_PAID || c == 0 || c > 0x7fffffffu || d[14 + TGL_REACT_EMOJI - 1])
            goto fail;
        r[i].kind = d[0]; r[i].mine = d[1]; r[i].count = (int32_t)c; r[i].doc = (int64_t)doc;
        memcpy(r[i].emoji, d + 14, TGL_REACT_EMOJI);
    }
    return make(r, k, p[0], 0);
fail:
    if (bad)
        *bad = 1;
    return NULL;
}
