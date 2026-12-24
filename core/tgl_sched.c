/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See tgl_sched.h. */
#include "tgl_sched.h"
#include "tgl_chats_int.h"
#include "tgl_crypto.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define MAX_IDS 1024                   /* ids read from one updateDeleteScheduledMessages */

static void item_free(tgl_sched_item *m)
{
    if (m->text) { tgl_wipe(m->text, strlen(m->text)); free(m->text); }
    if (m->media) { tgl_wipe(m->media, strlen(m->media)); free(m->media); }
    free(m->fmt);
    memset(m, 0, sizeof *m);
}

static void chat_clear(tgl_sched_chat *c)
{
    int i;
    for (i = 0; i < c->n; i++)
        item_free(&c->v[i]);
    c->n = 0;
}

static void retry_clear(tgl_sched_state *st)
{
    if (st->retry_text) { tgl_wipe(st->retry_text, strlen(st->retry_text)); free(st->retry_text); }
    st->retry_text = NULL;
    st->retry_id = 0;
}

void tgl_sched_state_clear(tgl_sched_state *st)
{
    int i;
    for (i = 0; i < TGL_SCHED_CHATS; i++)
        if (st->chat[i]) {
            chat_clear(st->chat[i]);
            free(st->chat[i]);
            st->chat[i] = NULL;
        }
    retry_clear(st);
}

void tgl_sched_mark_stale(tgl_sched_state *st)
{
    int i;
    for (i = 0; i < TGL_SCHED_CHATS; i++)
        if (st->chat[i])
            st->chat[i]->stale = 1;
}

static int same_peer(tgl_peer a, tgl_peer b) { return a.type == b.type && a.id == b.id; }

static tgl_sched_chat *chat_find(const tgl_chats *s, tgl_peer p)
{
    const tgl_sched_state *st;
    int i;
    if (!s)
        return NULL;
    st = tgl_chats_x_sched_state((tgl_chats *)s);
    for (i = 0; i < TGL_SCHED_CHATS; i++)
        if (st->chat[i] && same_peer(st->chat[i]->peer, p))
            return st->chat[i];
    return NULL;
}

/* The list of p, made (in place of the least recently used one) when there is none. */
static tgl_sched_chat *chat_get(tgl_chats *s, tgl_peer p)
{
    tgl_sched_state *st = tgl_chats_x_sched_state(s);
    tgl_sched_chat *c = chat_find(s, p);
    int i, at = 0;
    if (!c) {
        for (i = 0; i < TGL_SCHED_CHATS; i++) {
            if (!st->chat[i]) { at = i; break; }
            if (st->chat[i]->used < st->chat[at]->used)
                at = i;
        }
        if (!st->chat[at] && !(st->chat[at] = (tgl_sched_chat *)calloc(1, sizeof *c)))
            return NULL;
        c = st->chat[at];
        chat_clear(c);
        memset(c, 0, sizeof *c);
        c->peer = p;
    }
    c->used = ++st->clock;
    return c;
}

static int find_id(const tgl_sched_chat *c, int id)
{
    int i;
    for (i = 0; i < c->n; i++)
        if (c->v[i].id == id)
            return i;
    return -1;
}

static void remove_at(tgl_sched_chat *c, int i)
{
    item_free(&c->v[i]);
    memmove(&c->v[i], &c->v[i + 1], (size_t)(c->n - i - 1) * sizeof c->v[0]);
    c->n--;
    memset(&c->v[c->n], 0, sizeof c->v[0]);
}

/* Takes the strings of *m. Keeps the order by date, then id; a full list drops the furthest one. */
static void insert(tgl_sched_chat *c, tgl_sched_item *m)
{
    int i = find_id(c, m->id), at;
    if (i >= 0)
        remove_at(c, i);
    for (at = 0; at < c->n; at++)
        if (c->v[at].date > m->date || (c->v[at].date == m->date && c->v[at].id > m->id))
            break;
    if (c->n == TGL_SCHED_MAX) {
        if (at == c->n) {
            item_free(m);
            return;
        }
        remove_at(c, c->n - 1);
    }
    memmove(&c->v[at + 1], &c->v[at], (size_t)(c->n - at) * sizeof c->v[0]);
    c->v[at] = *m;
    c->n++;
}

int tgl_sched_update(tgl_chats *s, const tgl_value *u)
{
    const char *n = u && u->kind == TGL_V_OBJECT && u->name ? u->name : "";
    tgl_sched_chat *c;
    if (strcmp(n, "updateNewScheduledMessage") == 0) {
        tgl_sched_item m;
        tgl_peer p;
        memset(&m, 0, sizeof m);
        if (tgl_chats_x_parse_message(s, tgl_get(u, "message"), &p, &m)) {
            /* a chat nobody looked at is not followed: it is read when opened */
            if ((c = chat_find(s, p)) != NULL) {
                insert(c, &m);
                tgl_chats_x_touch_open(s, p);
            } else {
                item_free(&m);
            }
        }
        return 1;
    }
    if (strcmp(n, "updateDeleteScheduledMessages") == 0) {
        const tgl_value *ids = tgl_get(u, "messages");
        tgl_peer p;
        size_t i, k;
        if (!tgl_chats_x_peer(tgl_get(u, "peer"), &p) || !(c = chat_find(s, p)) || !ids || ids->kind != TGL_V_VECTOR)
            return 1;
        k = ids->count < MAX_IDS ? ids->count : MAX_IDS;
        for (i = 0; i < k; i++) {
            const tgl_value *v = ids->items[i];
            int at;
            if (v && v->kind == TGL_V_INT && v->i > 0 && v->i <= INT_MAX && (at = find_id(c, (int)v->i)) >= 0)
                remove_at(c, at);
        }
        tgl_chats_x_touch_open(s, p);
        return 1;
    }
    return 0;
}

int64_t tgl_sched_now(const tgl_chats *s) { return tgl_client_server_time(tgl_chats_x_client(s)); }

int tgl_sched_check_date(const tgl_chats *s, int date)
{
    int64_t now = tgl_sched_now(s);
    if (date == TGL_SCHED_ONLINE)
        return 0;
    return date >= now + TGL_SCHED_MIN_AHEAD && date <= now + TGL_SCHED_MAX_AHEAD ? 0 : TGL_SCHED_ERR_TIME;
}

static int may_post(const tgl_chats *s, tgl_peer p)
{
    tgl_dialog_view d;
    return tgl_chats_peer_info(s, p, &d) && d.can_write;
}

int tgl_sched_needs_load(const tgl_chats *s, tgl_peer p)
{
    const tgl_sched_chat *c = chat_find(s, p);
    return s && (!c || !c->loaded || c->stale) && may_post(s, p);
}

size_t tgl_sched_count(const tgl_chats *s, tgl_peer p)
{
    const tgl_sched_chat *c = chat_find(s, p);
    return c ? (size_t)c->n : 0;
}

const tgl_sched_item *tgl_sched_at(const tgl_chats *s, tgl_peer p, size_t i)
{
    const tgl_sched_chat *c = chat_find(s, p);
    return c && i < (size_t)c->n ? &c->v[i] : NULL;
}

int tgl_sched_can_when_online(const tgl_chats *s, tgl_peer p)
{
    tgl_dialog_view d;
    return s && p.type == TGL_PEER_USER && tgl_chats_peer_info(s, p, &d) && d.can_write && !d.is_self && !d.is_bot &&
           !d.is_deleted && (d.status == TGL_STATUS_ONLINE || d.status == TGL_STATUS_OFFLINE);
}

/* The server's usual vector hash over id, edit date and date, newest id first. A wrong hash only costs the full list. */
static int64_t list_hash(const tgl_sched_chat *c)
{
    uint64_t h = 0;
    int last = INT_MAX, k, i;
    for (k = 0; k < c->n; k++) {
        const tgl_sched_item *m = NULL;
        int64_t num[3];
        for (i = 0; i < c->n; i++)
            if (c->v[i].id < last && (!m || c->v[i].id > m->id))
                m = &c->v[i];
        if (!m)
            break;
        last = m->id;
        num[0] = m->id; num[1] = m->edit_date; num[2] = m->date;
        for (i = 0; i < 3; i++) {
            h ^= h >> 21; h ^= h << 35; h ^= h >> 4;
            h += (uint64_t)num[i];
        }
    }
    return (int64_t)h;
}

/* Takes q; 0 = could not be built. An absent parameter (NULL) is simply not set. */
static tgl_value *set(tgl_value *q, const char *key, tgl_value *v)
{
    if (!q || !v || tgl_v_set(q, key, v) != TGL_OK) {
        tgl_value_free(q);                          /* a failed set frees v itself */
        if (!q)
            tgl_value_free(v);
        return NULL;
    }
    return q;
}

static tgl_value *request(tgl_chats *s, const char *method, tgl_peer p)
{
    tgl_value *ip = tgl_chats_x_input_peer(s, p), *q;
    if (!ip)
        return NULL;
    q = tgl_v_object(tgl_client_schema(tgl_chats_x_client(s)), method);
    return set(q, "peer", ip);
}

int tgl_sched_load(tgl_chats *s, tgl_peer p)
{
    tgl_sched_chat *c;
    tgl_value *q, *res = NULL;
    const tgl_value *msgs;
    const char *n;
    int rc;
    size_t i, k;
    if (!s)
        return TGL_ERR_ARG;
    if (!may_post(s, p))
        return TGL_OK;
    c = chat_find(s, p);
    q = request(s, "messages.getScheduledHistory", p);
    q = set(q, "hash", tgl_v_int(c && c->loaded ? list_hash(c) : 0));
    if (!q)
        return TGL_ERR_ARG;
    rc = tgl_chats_x_call(s, q, &res);             /* not the flood timer: this must never hold back the chats */
    if (rc != TGL_OK)
        return rc;
    n = res->name ? res->name : "";
    c = chat_get(s, p);
    if (!c) {
        tgl_value_free(res);
        return TGL_ERR_MEM;
    }
    if (strcmp(n, "messages.messagesNotModified") == 0) {
        c->loaded = 1;
        c->stale = 0;
        tgl_value_free(res);
        return TGL_OK;
    }
    msgs = tgl_get(res, "messages");
    if (strncmp(n, "messages.", 9) != 0 || !msgs || msgs->kind != TGL_V_VECTOR) {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    tgl_chats_x_merge(s, tgl_get(res, "users"), tgl_get(res, "chats"));
    chat_clear(c);
    k = msgs->count < 4 * TGL_SCHED_MAX ? msgs->count : 4 * TGL_SCHED_MAX;
    for (i = 0; i < k; i++) {
        tgl_sched_item m;
        tgl_peer of;
        memset(&m, 0, sizeof m);
        if (!tgl_chats_x_parse_message(s, msgs->items[i], &of, &m))
            continue;
        if (same_peer(of, p))
            insert(c, &m);
        else
            item_free(&m);
    }
    c->loaded = 1;
    c->stale = 0;
    tgl_value_free(res);
    tgl_chats_x_touch_open(s, p);
    return TGL_OK;
}

static int rpc_is(const tgl_chats *s, const char *what)
{
    const tgl_rpc_error *e = tgl_client_last_rpc_error(tgl_chats_x_client(s));
    return e && strcmp(e->message, what) == 0;
}

/* An answer that carries an ordinary "edited message" for a scheduled id must not reach the history, where the same number is
 * another message. The server does not do this; the check costs nothing. */
static int edits_message(const tgl_value *res, int id)
{
    const tgl_value *ups = tgl_get(res, "updates");
    size_t i;
    for (i = 0; ups && ups->kind == TGL_V_VECTOR && i < ups->count; i++) {
        const tgl_value *u = ups->items[i], *mid = tgl_get(u, "message.id");
        if (u && u->name && strncmp(u->name, "updateEdit", 10) == 0 && mid && mid->i == id)
            return 1;
    }
    return 0;
}

/* Sends q and lets the store apply the answer: the scheduled updates come back here through tgl_sched_update, ordinary ones
 * (a message that went out) take the normal way. edit_id: see above. */
static int run(tgl_chats *s, tgl_peer p, tgl_value *q, int edit_id)
{
    tgl_value *res = NULL;
    int rc;
    if (!q)
        return TGL_ERR_ARG;
    rc = tgl_chats_x_call(s, q, &res);
    if (rc != TGL_OK)
        return rc;
    if (edit_id && edits_message(res, edit_id)) {
        tgl_sched_mark_stale(tgl_chats_x_sched_state(s));
    } else {
        const char *n = res->name ? res->name : "";
        if (strcmp(n, "updates") != 0 && strcmp(n, "updatesCombined") != 0 && strcmp(n, "updateShort") != 0) {
            tgl_sched_mark_stale(tgl_chats_x_sched_state(s));     /* sent at once, perhaps: read both again */
            tgl_chats_x_reload(s, p);
        }
        tgl_chats_x_apply(s, res);
    }
    tgl_value_free(res);
    return TGL_OK;
}

int tgl_sched_send(tgl_chats *s, tgl_peer p, const char *utf8, int date, int reply_to)
{
    tgl_sched_state *st;
    tgl_sched_chat *c;
    tgl_value *q;
    tgl_fmt *fmt = NULL;
    char *text = NULL;
    int64_t rid;
    int rc;
    if (!s || !utf8 || !may_post(s, p))
        return TGL_ERR_ARG;
    if (tgl_chats_x_in_thread(s, p))
        return TGL_CHATS_ERR_RIGHTS;                   /* scheduled messages are sent to the chat, not into the thread */
    if ((rc = tgl_sched_check_date(s, date)) != 0)
        return rc;
    if (date == TGL_SCHED_ONLINE && !tgl_sched_can_when_online(s, p))
        return TGL_ERR_ARG;
    c = chat_get(s, p);                               /* so that the message the answer carries is kept */
    if (!c)
        return TGL_ERR_MEM;
    if (c->loaded && !c->stale && c->n >= TGL_SCHED_MAX)
        return TGL_SCHED_ERR_FULL;
    if ((rc = tgl_chats_x_compose(utf8, TGL_CHATS_MAX_TEXT, 0, &text, &fmt)) != 0)
        return rc;
    st = tgl_chats_x_sched_state(s);
    if (st->retry_id && same_peer(st->retry_peer, p) && st->retry_date == date && st->retry_reply == reply_to &&
        st->retry_text && strcmp(st->retry_text, utf8) == 0) {
        rid = st->retry_id;
    } else {
        do {
            if (tgl_random(&rid, sizeof rid) != TGL_OK) {
                free(fmt);
                tgl_wipe(text, strlen(text)); free(text);
                return TGL_ERR_CRYPTO;
            }
        } while (rid == 0);
    }
    retry_clear(st);
    st->retry_peer = p; st->retry_date = date; st->retry_reply = reply_to; st->retry_id = rid;
    if ((st->retry_text = (char *)malloc(strlen(utf8) + 1)) != NULL)
        strcpy(st->retry_text, utf8);
    q = request(s, "messages.sendMessage", p);
    q = set(q, "clear_draft", tgl_v_bool(1));
    q = set(q, "message", tgl_v_str(text));
    q = set(q, "random_id", tgl_v_int(rid));
    q = set(q, "schedule_date", tgl_v_int(date));
    if (reply_to > 0) {
        tgl_value *r = tgl_v_object(tgl_client_schema(tgl_chats_x_client(s)), "inputReplyToMessage");
        r = set(r, "reply_to_msg_id", tgl_v_int(reply_to));
        q = set(q, "reply_to", r);
    }
    if (q)
        q = tgl_chats_x_add_entities(s, q, fmt);
    free(fmt);
    tgl_wipe(text, strlen(text));
    free(text);
    rc = run(s, p, q, 0);
    if (rc == TGL_ERR_LOGGED_OUT)
        return rc;                                    /* the store was cleared */
    if (rc == TGL_ERR_RPC) {
        if (rpc_is(s, "RANDOM_ID_DUPLICATE")) {       /* the first try had arrived */
            tgl_sched_mark_stale(st);
            rc = TGL_OK;
        }
        retry_clear(st);                              /* a refusal: nothing was scheduled */
    }
    if (rc == TGL_OK) {
        retry_clear(st);
        tgl_chats_x_draft_sent(s, p);
    }
    return rc;
}

static int one_id(tgl_chats *s, tgl_peer p, int id, const char *method)
{
    tgl_sched_chat *c = chat_find(s, p);
    tgl_value *q, *vec;
    int rc, at;
    if (!s || id <= 0)
        return TGL_ERR_ARG;
    if (!c || find_id(c, id) < 0)
        return TGL_SCHED_ERR_GONE;
    vec = tgl_v_vector();
    if (!vec || tgl_v_push(vec, tgl_v_int(id)) != TGL_OK) {
        tgl_value_free(vec);
        return TGL_ERR_MEM;
    }
    q = request(s, method, p);
    q = set(q, "id", vec);
    rc = run(s, p, q, 0);
    if (rc == TGL_ERR_RPC && rpc_is(s, "MESSAGE_ID_INVALID")) {
        tgl_sched_mark_stale(tgl_chats_x_sched_state(s));
        return TGL_SCHED_ERR_GONE;
    }
    if (rc == TGL_OK && (c = chat_find(s, p)) != NULL && (at = find_id(c, id)) >= 0) {
        remove_at(c, at);                             /* the answer normally said so already */
        tgl_chats_x_touch_open(s, p);
    }
    return rc;
}

int tgl_sched_send_now(tgl_chats *s, tgl_peer p, int id) { return one_id(s, p, id, "messages.sendScheduledMessages"); }
int tgl_sched_delete(tgl_chats *s, tgl_peer p, int id) { return one_id(s, p, id, "messages.deleteScheduledMessages"); }

int tgl_sched_edit(tgl_chats *s, tgl_peer p, int id, const char *utf8, int date)
{
    tgl_sched_chat *c = chat_find(s, p);
    const tgl_sched_item *m;
    tgl_value *q;
    tgl_fmt *fmt = NULL;
    char *text = NULL;
    int at, rc;
    if (!s || id <= 0 || (!utf8 && !date))
        return TGL_ERR_ARG;
    if (!c || (at = find_id(c, id)) < 0)
        return TGL_SCHED_ERR_GONE;
    m = &c->v[at];
    if (!date)
        date = m->date;                               /* an unchanged date is not checked: it may be seconds away */
    else if ((rc = tgl_sched_check_date(s, date)) != 0)
        return rc;
    else if (date == TGL_SCHED_ONLINE && !tgl_sched_can_when_online(s, p))
        return TGL_ERR_ARG;
    if (utf8) {
        tgl_fmt *marks = NULL, *kept;
        int caption = m->kind != TGL_MSG_TEXT;
        rc = tgl_chats_x_compose(utf8, caption ? TGL_CHATS_MAX_CAPTION : TGL_CHATS_MAX_TEXT, caption, &text, &marks);
        if (rc != 0)
            return rc;
        kept = tgl_fmt_adjust(m->fmt, m->text ? m->text : "", text);
        fmt = tgl_fmt_merge(kept, marks, 0, text);
        free(kept);
        free(marks);
    }
    q = request(s, "messages.editMessage", p);
    q = set(q, "id", tgl_v_int(id));
    q = set(q, "schedule_date", tgl_v_int(date));
    if (text) {
        q = set(q, "message", tgl_v_str(text));
        if (q)
            q = tgl_chats_x_add_entities(s, q, fmt);
        tgl_wipe(text, strlen(text));
        free(text);
    }
    free(fmt);
    rc = run(s, p, q, id);
    if (rc == TGL_ERR_RPC && rpc_is(s, "MESSAGE_NOT_MODIFIED"))
        return TGL_OK;
    if (rc == TGL_ERR_RPC && rpc_is(s, "MESSAGE_ID_INVALID")) {
        tgl_sched_mark_stale(tgl_chats_x_sched_state(s));
        return TGL_SCHED_ERR_GONE;
    }
    return rc;
}
