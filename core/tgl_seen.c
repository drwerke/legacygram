/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See tgl_seen.h. */
#include "tgl_seen.h"
#include "tgl_chats_int.h"
#include "tgl_tl.h"
#include <stdlib.h>
#include <string.h>

#define SEEN_DEF_SIZE     100
#define SEEN_DEF_PERIOD   (7 * 24 * 3600)
#define SEEN_MEMBERS_ASK  200

void tgl_seen_defaults(tgl_seen_limits *out)
{
    out->size_threshold = SEEN_DEF_SIZE;
    out->expire_period = out->pm_expire_period = SEEN_DEF_PERIOD;
    out->loaded = 0;
}

tgl_seen_offer_kind tgl_seen_offer(const tgl_seen_limits *l, const tgl_seen_query *q)
{
    int64_t age;
    if (!l || !q || !q->out || !q->sent || q->service || q->self_chat)
        return TGL_SEEN_OFFER_NONE;
    age = q->now - q->date;
    if (q->type == TGL_PEER_USER) {
        if (!q->read || q->bot || age > l->pm_expire_period)
            return TGL_SEEN_OFFER_NONE;
        return TGL_SEEN_OFFER_READ_DATE;
    }
    if (q->type != TGL_PEER_GROUP && (q->type != TGL_PEER_CHANNEL || q->broadcast))
        return TGL_SEEN_OFFER_NONE;
    if (q->members > l->size_threshold || age > l->expire_period)
        return TGL_SEEN_OFFER_NONE;
    return q->voice ? TGL_SEEN_OFFER_LISTENED : TGL_SEEN_OFFER_SEEN;
}

/* One number of help.appConfig; absent or senseless values keep the default. */
static void cfg_number(const tgl_value *kv, const char *key, const char *want, int *dst, double max)
{
    const tgl_value *v = tgl_get(kv, "value");
    if (strcmp(key, want) != 0 || !v || !v->name || strcmp(v->name, "jsonNumber") != 0)
        return;
    v = tgl_get(v, "value");
    if (v && v->kind == TGL_V_DOUBLE && v->d >= 1 && v->d <= max)
        *dst = (int)v->d;
}

void tgl_seen_load_limits(tgl_chats *s)
{
    tgl_seen_limits *l = tgl_chats_x_seen_limits(s);
    tgl_value *q, *res = NULL;
    const tgl_value *vec;
    size_t i;
    if (!l || l->loaded)
        return;
    q = tgl_v_object(tgl_client_schema(tgl_chats_x_client(s)), "help.getAppConfig");
    if (!q || tgl_v_set(q, "hash", tgl_v_int(0)) != TGL_OK) {
        tgl_value_free(q);
        return;
    }
    if (tgl_chats_x_call(s, q, &res) != TGL_OK)
        return;
    vec = tgl_get(res, "config.value");
    if (vec && vec->kind == TGL_V_VECTOR) {
        tgl_seen_defaults(l);
        for (i = 0; i < vec->count; i++) {
            const tgl_value *kv = vec->items[i], *k = tgl_get(kv, "key");
            char key[48];
            if (!k || k->kind != TGL_V_BYTES || k->nbytes >= sizeof key)
                continue;
            memcpy(key, k->bytes, k->nbytes);
            key[k->nbytes] = 0;
            cfg_number(kv, key, "chat_read_mark_size_threshold", &l->size_threshold, 1000000);
            cfg_number(kv, key, "chat_read_mark_expire_period", &l->expire_period, 1e9);
            cfg_number(kv, key, "pm_read_date_expire_period", &l->pm_expire_period, 1e9);
        }
        l->loaded = 1;
    }
    tgl_value_free(res);
}

void tgl_seen_get_limits(tgl_chats *s, tgl_seen_limits *out)
{
    tgl_seen_limits *l = tgl_chats_x_seen_limits(s);
    if (l && l->loaded)
        *out = *l;
    else
        tgl_seen_defaults(out);
}

static int status_of(const char *m)
{
    if (strcmp(m, "CHAT_TOO_BIG") == 0) return TGL_SEEN_TOO_BIG;
    if (strcmp(m, "MSG_TOO_OLD") == 0 || strcmp(m, "MESSAGE_TOO_OLD") == 0) return TGL_SEEN_TOO_OLD;
    if (strcmp(m, "MESSAGE_NOT_READ_YET") == 0) return TGL_SEEN_NOT_READ;
    if (strcmp(m, "YOUR_PRIVACY_RESTRICTED") == 0) return TGL_SEEN_YOUR_PRIVACY;
    if (strcmp(m, "USER_PRIVACY_RESTRICTED") == 0) return TGL_SEEN_THEIR_PRIVACY;
    return TGL_SEEN_OK;
}

static int newest_first(const void *a, const void *b)
{
    const tgl_seen_entry *x = (const tgl_seen_entry *)a, *y = (const tgl_seen_entry *)b;
    if (x->date != y->date) return x->date < y->date ? 1 : -1;
    return x->user_id < y->user_id ? -1 : x->user_id > y->user_id;
}

static int any_unknown(tgl_chats *s, const tgl_seen_list *l)
{
    tgl_user_view u;
    int i;
    for (i = 0; i < l->count; i++)
        if (!tgl_chats_user_find(s, l->e[i].user_id, &u))
            return 1;
    return 0;
}

/* The group's members carry the users we miss. Best effort: a failure leaves them unnamed. */
static int load_members(tgl_chats *s, tgl_peer p)
{
    const tgl_schema *sc = tgl_client_schema(tgl_chats_x_client(s));
    tgl_value *q, *res = NULL;
    int rc, bad;
    if (p.type == TGL_PEER_GROUP) {
        q = tgl_v_object(sc, "messages.getFullChat");
        bad = !q || tgl_v_set(q, "chat_id", tgl_v_int(p.id)) != TGL_OK;
    } else {
        tgl_value *ch = tgl_chats_x_input_channel(s, p);
        q = ch ? tgl_v_object(sc, "channels.getParticipants") : NULL;
        if (!q) {
            tgl_value_free(ch);
            return TGL_OK;
        }
        bad = tgl_v_set(q, "channel", ch) != TGL_OK ||
              tgl_v_set(q, "filter", tgl_v_object(sc, "channelParticipantsRecent")) != TGL_OK ||
              tgl_v_set(q, "offset", tgl_v_int(0)) != TGL_OK || tgl_v_set(q, "limit", tgl_v_int(SEEN_MEMBERS_ASK)) != TGL_OK ||
              tgl_v_set(q, "hash", tgl_v_int(0)) != TGL_OK;
    }
    if (bad) {
        tgl_value_free(q);
        return TGL_OK;
    }
    rc = tgl_chats_x_call(s, q, &res);
    if (rc == TGL_OK)
        tgl_chats_x_merge_users(s, tgl_get(res, "users"));
    tgl_value_free(res);
    return rc;
}

int tgl_seen_load(tgl_chats *s, tgl_peer p, int msg_id, tgl_seen_list *out)
{
    const tgl_schema *sc;
    tgl_value *ip, *q, *res = NULL;
    size_t i;
    int rc;
    if (!s || !out || msg_id <= 0)
        return TGL_ERR_ARG;
    memset(out, 0, sizeof *out);
    tgl_seen_load_limits(s);
    ip = tgl_chats_x_input_peer(s, p);
    if (!ip)
        return TGL_ERR_ARG;
    sc = tgl_client_schema(tgl_chats_x_client(s));
    q = tgl_v_object(sc, p.type == TGL_PEER_USER ? "messages.getOutboxReadDate" : "messages.getMessageReadParticipants");
    if (!q) {
        tgl_value_free(ip);
        return TGL_ERR_MEM;
    }
    if (tgl_v_set(q, "peer", ip) != TGL_OK || tgl_v_set(q, "msg_id", tgl_v_int(msg_id)) != TGL_OK) {
        tgl_value_free(q);
        return TGL_ERR_MEM;
    }
    rc = tgl_chats_x_call(s, q, &res);
    if (rc == TGL_ERR_RPC) {
        const tgl_rpc_error *e = tgl_client_last_rpc_error(tgl_chats_x_client(s));
        int st = e ? status_of(e->message) : TGL_SEEN_OK;
        if (st == TGL_SEEN_OK)
            return rc;
        out->status = (tgl_seen_status)st;
        return TGL_OK;
    }
    if (rc != TGL_OK)
        return rc;
    if (p.type == TGL_PEER_USER) {
        const tgl_value *d = tgl_get(res, "date");
        if (!d || d->kind != TGL_V_INT) {
            tgl_value_free(res);
            return TGL_ERR_PROTO;
        }
        out->e[0].user_id = p.id;
        out->e[0].date = (int)d->i;
        out->count = 1;
    } else {
        if (!res || res->kind != TGL_V_VECTOR) {
            tgl_value_free(res);
            return TGL_ERR_PROTO;
        }
        for (i = 0; i < res->count && out->count < TGL_SEEN_MAX; i++) {
            const tgl_value *u = tgl_get(res->items[i], "user_id"), *d = tgl_get(res->items[i], "date");
            if (!u || u->kind != TGL_V_INT || u->i <= 0)
                continue;
            out->e[out->count].user_id = u->i;
            out->e[out->count].date = d && d->kind == TGL_V_INT ? (int)d->i : 0;
            out->count++;
        }
        qsort(out->e, (size_t)out->count, sizeof out->e[0], newest_first);
    }
    tgl_value_free(res);
    if (p.type != TGL_PEER_USER && any_unknown(s, out)) {
        rc = load_members(s, p);
        if (rc == TGL_ERR_LOGGED_OUT)
            return rc;
    }
    return TGL_OK;
}
