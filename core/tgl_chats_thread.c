/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See tgl_chats_thread_int.h. Server data is untrusted. The store part of tgl_chats_thread.h is tgl_chats_thread.inc. */
#include "tgl_chats_thread_int.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define HEAD 22          /* flags, faces, count, max, read, channel */
#define FACE 9

static int64_t num(const tgl_value *o, const char *key)
{
    const tgl_value *v = tgl_get(o, key);
    return v && (v->kind == TGL_V_INT || v->kind == TGL_V_LONG || v->kind == TGL_V_BOOL) ? v->i : 0;
}

static int id_of(const tgl_value *o, const char *key)
{
    int64_t v = num(o, key);
    return v > 0 && v < INT_MAX ? (int)v : 0;
}

static int named(const tgl_value *o, const char *name)
{
    return o && o->kind == TGL_V_OBJECT && o->name && strcmp(o->name, name) == 0;
}

static int peer(const tgl_value *v, tgl_peer *out)
{
    if (named(v, "peerUser")) { out->type = TGL_PEER_USER; out->id = num(v, "user_id"); }
    else if (named(v, "peerChat")) { out->type = TGL_PEER_GROUP; out->id = num(v, "chat_id"); }
    else if (named(v, "peerChannel")) { out->type = TGL_PEER_CHANNEL; out->id = num(v, "channel_id"); }
    else return 0;
    return out->id > 0;
}

tgl_replies *tgl_replies_parse(const tgl_value *v)
{
    tgl_replies *r;
    const tgl_value *f;
    int64_t count;
    size_t i;
    if (!named(v, "messageReplies") || !(r = (tgl_replies *)calloc(1, sizeof *r)))
        return NULL;
    r->comments = num(v, "comments") != 0;
    count = num(v, "replies");
    r->count = count < 0 ? 0 : count > INT_MAX ? INT_MAX : (int)count;
    r->max_id = id_of(v, "max_id");
    r->read_max = id_of(v, "read_max_id");
    if (r->comments)
        r->channel_id = num(v, "channel_id");
    if (r->comments ? r->channel_id <= 0 : r->count == 0) {
        free(r);
        return NULL;
    }
    f = tgl_get(v, "recent_repliers");
    if (f && f->kind == TGL_V_VECTOR && f->items)
        for (i = 0; i < f->count && i < 16 && r->n_faces < TGL_THREAD_FACES; i++)
            if (peer(f->items[i], &r->face[r->n_faces]))
                r->n_faces++;
    return r;
}

tgl_replies *tgl_replies_dup(const tgl_replies *r)
{
    tgl_replies *d = r ? (tgl_replies *)malloc(sizeof *d) : NULL;
    if (d)
        *d = *r;
    return d;
}

void tgl_replies_keep(tgl_replies *fresh, const tgl_replies *old)
{
    if (fresh && old && old->read_max > fresh->read_max)
        fresh->read_max = old->read_max;
}

int tgl_replies_add(tgl_replies *r, int id, tgl_peer from)
{
    int i, at;
    if (!r || id <= 0 || id <= r->max_id)
        return 0;
    r->max_id = id;
    if (r->count < INT_MAX)
        r->count++;
    if (from.type != TGL_PEER_NONE && from.id > 0) {
        for (at = 0; at < r->n_faces; at++)
            if (r->face[at].type == from.type && r->face[at].id == from.id)
                break;
        if (at == r->n_faces) {
            if (r->n_faces < TGL_THREAD_FACES)
                r->n_faces++;
            else
                at--;
        }
        for (i = at; i > 0; i--)
            r->face[i] = r->face[i - 1];
        r->face[0] = from;
    }
    return 1;
}

int tgl_replies_unread(const tgl_replies *r) { return r && r->read_max > 0 && r->max_id > r->read_max; }

static void put(uint8_t *out, uint64_t v, int n)
{
    int i;
    for (i = 0; i < n; i++)
        out[i] = (uint8_t)(v >> (8 * i));
}

static uint64_t take(const uint8_t *p, int n)
{
    uint64_t v = 0;
    int i;
    for (i = 0; i < n; i++)
        v |= (uint64_t)p[i] << (8 * i);
    return v;
}

size_t tgl_replies_pack(const tgl_replies *r, uint8_t *out)
{
    int i;
    if (!r)
        return 0;
    if (out) {
        out[0] = r->comments; out[1] = r->n_faces;
        put(out + 2, (uint32_t)r->count, 4); put(out + 6, (uint32_t)r->max_id, 4); put(out + 10, (uint32_t)r->read_max, 4);
        put(out + 14, (uint64_t)r->channel_id, 8);
        for (i = 0; i < r->n_faces; i++) {
            out[HEAD + i * FACE] = (uint8_t)r->face[i].type;
            put(out + HEAD + i * FACE + 1, (uint64_t)r->face[i].id, 8);
        }
    }
    return HEAD + (size_t)r->n_faces * FACE;
}

tgl_replies *tgl_replies_unpack(const uint8_t *p, size_t n, int *bad)
{
    tgl_replies *r;
    uint64_t count, max, read, chan;
    int i;
    *bad = 0;
    if (n == 0)
        return NULL;
    if (n < HEAD || p[0] > 1 || p[1] > TGL_THREAD_FACES || n != HEAD + (size_t)p[1] * FACE)
        goto no;
    count = take(p + 2, 4); max = take(p + 6, 4); read = take(p + 10, 4); chan = take(p + 14, 8);
    if (count > INT_MAX || max >= INT_MAX || read >= INT_MAX || chan > INT64_MAX || (p[0] ? !chan : chan != 0))
        goto no;
    if (!(r = (tgl_replies *)calloc(1, sizeof *r)))
        return NULL;
    r->comments = p[0]; r->n_faces = p[1];
    r->count = (int)count; r->max_id = (int)max; r->read_max = (int)read; r->channel_id = (int64_t)chan;
    for (i = 0; i < r->n_faces; i++) {
        unsigned type = p[HEAD + i * FACE];
        uint64_t id = take(p + HEAD + i * FACE + 1, 8);
        if (type < TGL_PEER_USER || type > TGL_PEER_CHANNEL || id == 0 || id > INT64_MAX) {
            free(r);
            goto no;
        }
        r->face[i].type = (tgl_peer_type)type;
        r->face[i].id = (int64_t)id;
    }
    return r;
no:
    *bad = 1;
    return NULL;
}

int tgl_thread_top(const tgl_value *h, tgl_peer chat)
{
    tgl_peer other;
    int top;
    if (!named(h, "messageReplyHeader"))
        return 0;
    if (tgl_get(h, "reply_to_peer_id") && peer(tgl_get(h, "reply_to_peer_id"), &other) &&
        (other.type != chat.type || other.id != chat.id))
        return 0;
    top = id_of(h, "reply_to_top_id");
    return top ? top : id_of(h, "reply_to_msg_id");
}
