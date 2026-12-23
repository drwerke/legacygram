/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See tgl_chats_react.h. Server data is untrusted. */
#include "tgl_chats_react.h"
#include "tgl_chats_int.h"
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#define POLL_MS 20000
#define POLL_IDS 40

static int same_peer(tgl_peer a, tgl_peer b) { return a.type == b.type && a.id == b.id; }

void tgl_react_state_clear(tgl_react_state *st)
{
    int i;
    for (i = 0; i < TGL_REACT_INFLIGHT; i++)
        free(st->fly[i].before);
    memset(st, 0, sizeof *st);
}

static tgl_value *obj(tgl_chats *s, const char *name)
{
    return tgl_v_object(tgl_client_schema(tgl_chats_x_client(s)), name);
}

/* Sets a field of q; a failure (also a NULL value) frees q. */
static tgl_value *with(tgl_value *q, const char *key, tgl_value *v)
{
    if (!q || !v) {
        tgl_value_free(q);
        tgl_value_free(v);
        return NULL;
    }
    if (tgl_v_set(q, key, v) != TGL_OK) {
        tgl_value_free(q);
        return NULL;
    }
    return q;
}

static int copy_emoji(char *dst, const tgl_value *v)
{
    if (!v || v->kind != TGL_V_BYTES || !v->nbytes || v->nbytes >= TGL_REACT_EMOJI || memchr(v->bytes, 0, v->nbytes))
        return 0;
    memset(dst, 0, TGL_REACT_EMOJI);
    memcpy(dst, v->bytes, v->nbytes);
    return 1;
}

static size_t items(const tgl_value *v, size_t cap)
{
    return v && v->kind == TGL_V_VECTOR && v->items ? (v->count < cap ? v->count : cap) : 0;
}

static int load_all(tgl_chats *s)
{
    tgl_react_state *st = tgl_chats_x_react_state(s);
    tgl_value *res = NULL;
    const tgl_value *vec;
    size_t i, n;
    int rc;
    if (st->nall)
        return TGL_OK;
    rc = tgl_chats_x_call(s, with(obj(s, "messages.getAvailableReactions"), "hash", tgl_v_int(0)), &res);
    if (rc != TGL_OK)
        return rc;
    vec = tgl_get(res, "reactions");
    n = items(vec, 512);
    for (i = 0; i < n && st->nall < TGL_ALLOWED_MAX; i++) {
        const tgl_value *a = vec->items[i], *off = tgl_get(a, "inactive"), *pr = tgl_get(a, "premium");
        if (off && off->i)
            continue;
        if (!copy_emoji(st->all[st->nall], tgl_get(a, "reaction")))
            continue;
        st->premium[st->nall] = pr && pr->i;
        st->nall++;
    }
    tgl_value_free(res);
    return TGL_OK;
}

int tgl_chats_react_load(tgl_chats *s, tgl_peer p)
{
    tgl_react_state *st;
    tgl_value *q, *res = NULL;
    const tgl_value *a, *vec;
    size_t i, n;
    int rc;
    if (!s)
        return TGL_ERR_ARG;
    st = tgl_chats_x_react_state(s);
    if ((rc = load_all(s)) != TGL_OK)
        return rc;
    if (p.type == TGL_PEER_USER)
        return TGL_OK;
    if (p.type == TGL_PEER_GROUP)
        q = with(obj(s, "messages.getFullChat"), "chat_id", tgl_v_int(p.id));
    else {
        tgl_value *ic = tgl_chats_x_input_channel(s, p);
        if (!ic)
            return TGL_ERR_ARG;
        q = with(obj(s, "channels.getFullChannel"), "channel", ic);
    }
    rc = tgl_chats_x_call(s, q, &res);
    if (rc != TGL_OK)
        return rc;
    a = tgl_get(res, "full_chat.available_reactions");
    st->chat = p;
    st->chat_all = 0;
    st->nsome = 0;
    if (a && a->name && strcmp(a->name, "chatReactionsAll") == 0) {
        st->chat_all = 1;
    } else if (a && a->name && strcmp(a->name, "chatReactionsSome") == 0) {
        vec = tgl_get(a, "reactions");
        n = items(vec, 512);
        for (i = 0; i < n && st->nsome < TGL_ALLOWED_MAX; i++)
            if (copy_emoji(st->some[st->nsome], tgl_get(vec->items[i], "emoticon")))
                st->nsome++;
    }                                               /* absent or "none": the chat has them switched off */
    tgl_value_free(res);
    return TGL_OK;
}

int tgl_chats_react_allowed(tgl_chats *s, tgl_peer p, char out[][TGL_REACT_EMOJI], int max)
{
    tgl_react_state *st;
    int i, n = 0, all;
    if (!s || !out)
        return -1;
    st = tgl_chats_x_react_state(s);
    all = p.type == TGL_PEER_USER;
    if (!all) {
        if (!same_peer(st->chat, p))
            return -1;
        all = st->chat_all;
    }
    if (all) {
        if (!st->nall)
            return -1;
        for (i = 0; i < st->nall && n < max; i++)
            if (!st->premium[i])
                memcpy(out[n++], st->all[i], TGL_REACT_EMOJI);
    } else {
        for (i = 0; i < st->nsome && n < max; i++)
            memcpy(out[n++], st->some[i], TGL_REACT_EMOJI);
    }
    return n;
}

static int fly_find(tgl_react_state *st, tgl_peer p, int id)
{
    int i;
    for (i = 0; i < TGL_REACT_INFLIGHT; i++)
        if (st->fly[i].used && st->fly[i].id == id && same_peer(st->fly[i].p, p))
            return i;
    return -1;
}

static void fly_drop(tgl_react_state *st, int i)
{
    free(st->fly[i].before);
    memset(&st->fly[i], 0, sizeof st->fly[i]);
}

int tgl_chats_react_begin(tgl_chats *s, tgl_peer p, int msg_id, const char *emoji)
{
    tgl_react_state *st;
    const tgl_react *now;
    tgl_react *next;
    tgl_message_view v;
    int changed = 0, i, found = 0;
    size_t k, n;
    if (!s || msg_id <= 0 || !emoji)
        return TGL_ERR_ARG;
    now = tgl_chats_x_reactions(s, p, msg_id);
    if (!now) {                                     /* none yet: the message must still be one we hold */
        if (!same_peer(tgl_chats_opened(s), p))
            return TGL_ERR_ARG;
        n = tgl_chats_message_count(s);
        for (k = 0; k < n && !found; k++)
            found = tgl_chats_message_at(s, k, &v) && v.id == msg_id;
        if (!found)
            return TGL_ERR_ARG;
    }
    next = tgl_react_toggle(now, emoji, &changed);
    if (!changed) {
        free(next);
        return TGL_ERR_ARG;
    }
    st = tgl_chats_x_react_state(s);
    if (fly_find(st, p, msg_id) < 0) {              /* a second tap before the answer keeps the confirmed state */
        i = (int)(st->fly_at++ % TGL_REACT_INFLIGHT);
        fly_drop(st, i);
        st->fly[i].used = 1; st->fly[i].p = p; st->fly[i].id = msg_id;
        st->fly[i].before = tgl_react_dup(now);
    }
    tgl_chats_x_set_reactions(s, p, msg_id, next);
    free(next);
    return TGL_OK;
}

void tgl_chats_react_undo(tgl_chats *s, tgl_peer p, int msg_id)
{
    tgl_react_state *st;
    int i;
    if (!s)
        return;
    st = tgl_chats_x_react_state(s);
    if ((i = fly_find(st, p, msg_id)) < 0)
        return;
    tgl_chats_x_set_reactions(s, p, msg_id, st->fly[i].before);
    fly_drop(st, i);
}

int tgl_chats_react_send(tgl_chats *s, tgl_peer p, int msg_id)
{
    tgl_value *q, *ip, *mine, *res = NULL;
    const tgl_rpc_error *e;
    int rc, i;
    if (!s || msg_id <= 0 || !(ip = tgl_chats_x_input_peer(s, p)))
        return TGL_ERR_ARG;
    mine = tgl_react_mine_tl(tgl_chats_x_reactions(s, p, msg_id), tgl_client_schema(tgl_chats_x_client(s)));
    q = with(with(obj(s, "messages.sendReaction"), "peer", ip), "msg_id", tgl_v_int(msg_id));
    if (mine && mine->count)
        q = with(q, "reaction", mine);
    else
        tgl_value_free(mine);                       /* no field: remove ours */
    rc = tgl_chats_x_call(s, q, &res);
    if (rc == TGL_ERR_LOGGED_OUT)
        return rc;
    if (rc == TGL_ERR_RPC && (e = tgl_client_last_rpc_error(tgl_chats_x_client(s))) != NULL &&
        strcmp(e->message, "MESSAGE_NOT_MODIFIED") == 0)
        rc = TGL_OK;
    if (rc != TGL_OK) {
        tgl_chats_react_undo(s, p, msg_id);
        return rc;
    }
    if ((i = fly_find(tgl_chats_x_react_state(s), p, msg_id)) >= 0)
        fly_drop(tgl_chats_x_react_state(s), i);
    if (res) {
        tgl_chats_on_update(s, res);
        tgl_value_free(res);
    }
    return TGL_OK;
}

int tgl_chats_react_poll(tgl_chats *s)
{
    tgl_react_state *st;
    tgl_peer p;
    tgl_value *vec, *q, *ip, *res = NULL;
    tgl_message_view v;
    size_t n, k;
    int64_t now = tgl_client_now_ms();
    int count = 0;
    if (!s)
        return 0;
    st = tgl_chats_x_react_state(s);
    p = tgl_chats_opened(s);
    if (p.type != TGL_PEER_CHANNEL && p.type != TGL_PEER_GROUP)
        return 0;
    if (same_peer(st->poll_peer, p) && now < st->poll_at)
        return 0;
    if (!(vec = tgl_v_vector()))
        return 0;
    n = tgl_chats_message_count(s);
    for (k = n; k > 0 && count < POLL_IDS; k--)
        if (tgl_chats_message_at(s, k - 1, &v) && v.id > 0 && v.kind != TGL_MSG_SERVICE &&
            tgl_v_push(vec, tgl_v_int(v.id)) == TGL_OK)
            count++;
    if (!count || !(ip = tgl_chats_x_input_peer(s, p))) {
        tgl_value_free(vec);
        return 0;
    }
    st->poll_peer = p;
    st->poll_at = now + POLL_MS;
    q = with(with(obj(s, "messages.getMessagesReactions"), "peer", ip), "id", vec);
    if (tgl_chats_x_call(s, q, &res) == TGL_OK && res) {
        tgl_chats_on_update(s, res);
        tgl_value_free(res);
    }
    return 1;
}

int tgl_chats_react_list(tgl_chats *s, tgl_peer p, int msg_id, tgl_reactor_list *out)
{
    tgl_value *q, *ip, *res = NULL;
    const tgl_value *vec, *t;
    size_t i, n;
    int rc;
    if (!s || !out || msg_id <= 0 || !(ip = tgl_chats_x_input_peer(s, p)))
        return TGL_ERR_ARG;
    memset(out, 0, sizeof *out);
    q = with(with(obj(s, "messages.getMessageReactionsList"), "peer", ip), "id", tgl_v_int(msg_id));
    q = with(q, "limit", tgl_v_int(TGL_REACTORS_MAX));
    rc = tgl_chats_x_call(s, q, &res);
    if (rc != TGL_OK)
        return rc;
    tgl_chats_x_merge_users(s, tgl_get(res, "users"));
    t = tgl_get(res, "count");
    out->total = t && t->i > 0 && t->i < INT_MAX ? (int)t->i : 0;
    vec = tgl_get(res, "reactions");
    n = items(vec, TGL_REACTORS_MAX);
    for (i = 0; i < n; i++) {
        const tgl_value *r = vec->items[i], *peer = tgl_get(r, "peer_id"), *re = tgl_get(r, "reaction"), *date = tgl_get(r, "date"), *id;
        tgl_reactor *x = &out->e[out->count];
        if (!peer || !peer->name || !re || !re->name)
            continue;
        if ((id = tgl_get(peer, "user_id")) != NULL) x->who.type = TGL_PEER_USER;
        else if ((id = tgl_get(peer, "channel_id")) != NULL) x->who.type = TGL_PEER_CHANNEL;
        else if ((id = tgl_get(peer, "chat_id")) != NULL) x->who.type = TGL_PEER_GROUP;
        if (!id || id->i <= 0)
            continue;
        x->who.id = id->i;
        x->date = date && date->i > 0 && date->i < INT_MAX ? (int)date->i : 0;
        if (strcmp(re->name, "reactionEmoji") == 0)
            x->kind = copy_emoji(x->emoji, tgl_get(re, "emoticon")) ? TGL_REACT_UNICODE : TGL_REACT_CUSTOM;
        else
            x->kind = strcmp(re->name, "reactionPaid") == 0 ? TGL_REACT_PAID : TGL_REACT_CUSTOM;
        out->count++;
    }
    tgl_value_free(res);
    return TGL_OK;
}
