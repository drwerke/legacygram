/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See tgl_reactn.h. */
#include "tgl_reactn.h"
#include "tgl_chats.h"
#include <limits.h>
#include <string.h>

void tgl_reactn_settings_default(tgl_rn_settings *st)
{
    st->from = TGL_RN_CONTACTS;
    st->previews = 1;
    st->silent = 0;
    st->known = 0;
}

static int named(const tgl_value *v, const char *name)
{
    return v && v->name && strcmp(v->name, name) == 0;
}

int tgl_reactn_settings_parse(const tgl_value *v, tgl_rn_settings *st)
{
    const tgl_value *from, *pv;
    if (!named(v, "reactionsNotifySettings"))
        return 0;
    from = tgl_get(v, "messages_notify_from");
    st->from = named(from, "reactionNotificationsFromAll") ? TGL_RN_ALL :
               named(from, "reactionNotificationsFromContacts") ? TGL_RN_CONTACTS : TGL_RN_NOBODY;
    pv = tgl_get(v, "show_previews");
    st->previews = !(pv && (named(pv, "boolFalse") || (pv->kind == TGL_V_BOOL && !pv->i)));
    st->silent = named(tgl_get(v, "sound"), "notificationSoundNone");
    st->known = 1;
    return 1;
}

static size_t count_of(const tgl_value *v, size_t cap)
{
    return v && v->kind == TGL_V_VECTOR && v->items ? (v->count < cap ? v->count : cap) : 0;
}

static int64_t int_of(const tgl_value *v)
{
    return v && v->kind == TGL_V_INT ? v->i : 0;
}

static int flag_of(const tgl_value *v, const char *name)
{
    const tgl_value *f = tgl_get(v, name);
    return f && f->i;
}

/* Reaction -> kind, emoji or document. 0: nothing we can tell apart. */
static int reaction_of(const tgl_value *r, tgl_rn_item *it)
{
    const tgl_value *e;
    if (named(r, "reactionEmoji")) {
        e = tgl_get(r, "emoticon");
        if (!e || e->kind != TGL_V_BYTES || !e->nbytes || e->nbytes >= TGL_REACT_EMOJI || memchr(e->bytes, 0, e->nbytes))
            return 0;
        it->kind = TGL_REACT_UNICODE;
        memcpy(it->emoji, e->bytes, e->nbytes);
    } else if (named(r, "reactionCustomEmoji")) {
        it->kind = TGL_REACT_CUSTOM;
        it->doc = int_of(tgl_get(r, "document_id"));
    } else if (named(r, "reactionPaid")) {
        it->kind = TGL_REACT_PAID;
    } else {
        return 0;
    }
    return 1;
}

size_t tgl_reactn_recent(const tgl_value *mr, tgl_rn_item *out, size_t max, long *total)
{
    const tgl_value *res = tgl_get(mr, "results"), *rec = tgl_get(mr, "recent_reactions");
    size_t i, n = count_of(res, 64), k = 0;
    long sum = 0;
    for (i = 0; i < n; i++) {
        int64_t c = int_of(tgl_get(res->items[i], "count"));
        if (c > 0)
            sum += c > 1000000 ? 1000000 : (long)c;
    }
    if (total)
        *total = sum;
    n = count_of(rec, 256);
    for (i = 0; i < n && k < max; i++) {
        const tgl_value *e = rec->items[i], *p = tgl_get(e, "peer_id");
        tgl_rn_item *it = &out[k];
        int64_t date = int_of(tgl_get(e, "date"));
        memset(it, 0, sizeof *it);
        if (named(p, "peerUser")) {
            it->who_type = TGL_PEER_USER; it->who_id = int_of(tgl_get(p, "user_id"));
        } else if (named(p, "peerChat")) {
            it->who_type = TGL_PEER_GROUP; it->who_id = int_of(tgl_get(p, "chat_id"));
        } else if (named(p, "peerChannel")) {
            it->who_type = TGL_PEER_CHANNEL; it->who_id = int_of(tgl_get(p, "channel_id"));
        }
        if (it->who_id <= 0 || date <= 0 || date > INT_MAX || !reaction_of(tgl_get(e, "reaction"), it))
            continue;
        it->date = (int)date;
        it->unread = flag_of(e, "unread");
        it->my = flag_of(e, "my");
        k++;
    }
    return k;
}

long tgl_reactn_count_of(const tgl_value *mr, const tgl_rn_item *like)
{
    const tgl_value *res = tgl_get(mr, "results");
    size_t i, n = count_of(res, 64);
    for (i = 0; i < n; i++) {
        tgl_rn_item it;
        int64_t c = int_of(tgl_get(res->items[i], "count"));
        memset(&it, 0, sizeof it);
        if (reaction_of(tgl_get(res->items[i], "reaction"), &it) && tgl_reactn_hash(&it) == tgl_reactn_hash(like))
            return c > 0 ? (c > 1000000 ? 1000000 : (long)c) : 0;
    }
    return 0;
}

uint64_t tgl_reactn_hash(const tgl_rn_item *it)
{
    uint64_t h = 1469598103934665603ULL ^ (uint64_t)it->kind;
    size_t i;
    h *= 1099511628211ULL;
    for (i = 0; i < sizeof it->emoji && it->emoji[i]; i++)
        h = (h ^ (uint8_t)it->emoji[i]) * 1099511628211ULL;
    for (i = 0; i < 8; i++)
        h = (h ^ (uint8_t)((uint64_t)it->doc >> (8 * i))) * 1099511628211ULL;
    return h;
}

int tgl_reactn_ring_add(tgl_rn_ring *r, const tgl_rn_key *k)
{
    size_t i;
    for (i = 0; i < r->n; i++) {
        const tgl_rn_key *e = &r->e[i];
        if (e->ctype == k->ctype && e->chat == k->chat && e->msg == k->msg && e->atype == k->atype && e->actor == k->actor && e->rx == k->rx)
            return 0;
    }
    if (r->n < TGL_RN_RING) {
        r->e[r->n++] = *k;
    } else {
        r->e[r->head] = *k;
        r->head = (r->head + 1) % TGL_RN_RING;
    }
    return 1;
}
