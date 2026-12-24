/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See tgl_chats_poll.h. Server data is untrusted. */
#include "tgl_chats_poll.h"
#include "tgl_chats_int.h"
#include "tgl_crypto.h"
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <time.h>

#define AGAIN_MS 60000
#define GAP_MS 3000
#define NEWEST 30

static int same_peer(tgl_peer a, tgl_peer b) { return a.type == b.type && a.id == b.id; }

void tgl_poll_state_clear(tgl_poll_state *st)
{
    int i;
    for (i = 0; i < TGL_POLL_INFLIGHT; i++)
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

/* Appends to a vector; a failure frees both. */
static tgl_value *push(tgl_value *vec, tgl_value *v)
{
    if (!vec || !v) {
        tgl_value_free(vec);
        tgl_value_free(v);
        return NULL;
    }
    if (tgl_v_push(vec, v) != TGL_OK) {
        tgl_value_free(vec);
        return NULL;
    }
    return vec;
}

static int rpc_was(tgl_chats *s, int rc, const char *message)
{
    const tgl_rpc_error *e;
    return rc == TGL_ERR_RPC && (e = tgl_client_last_rpc_error(tgl_chats_x_client(s))) != NULL &&
           strcmp(e->message, message) == 0;
}

/* ---- voting ---- */

static tgl_poll *replace_with(const tgl_poll *old, void *ctx) { (void)old; return tgl_poll_dup((const tgl_poll *)ctx); }

static int fly_find(tgl_poll_state *st, tgl_peer p, int id)
{
    int i;
    for (i = 0; i < TGL_POLL_INFLIGHT; i++)
        if (st->fly[i].used && st->fly[i].id == id && same_peer(st->fly[i].p, p))
            return i;
    return -1;
}

static void fly_drop(tgl_poll_state *st, int i)
{
    free(st->fly[i].before);
    memset(&st->fly[i], 0, sizeof st->fly[i]);
}

int tgl_chats_poll_begin(tgl_chats *s, tgl_peer p, int msg_id, unsigned mask)
{
    tgl_poll_state *st;
    const tgl_poll *now;
    tgl_poll *next, *before;
    int i;
    if (!s || msg_id <= 0 || !(now = tgl_chats_x_poll(s, p, msg_id)))
        return TGL_ERR_ARG;
    if (!(next = tgl_poll_choose(now, mask, (int64_t)time(NULL))))
        return TGL_ERR_ARG;
    st = tgl_chats_x_poll_state(s);
    if (fly_find(st, p, msg_id) < 0) {              /* a second tap before the answer keeps the confirmed state */
        before = tgl_poll_dup(now);
        i = (int)(st->fly_at++ % TGL_POLL_INFLIGHT);
        fly_drop(st, i);
        st->fly[i].used = 1; st->fly[i].p = p; st->fly[i].id = msg_id;
        st->fly[i].before = before;
    }
    tgl_chats_x_map_polls(s, next->id, replace_with, next);
    free(next);
    return TGL_OK;
}

void tgl_chats_poll_undo(tgl_chats *s, tgl_peer p, int msg_id)
{
    tgl_poll_state *st;
    int i;
    if (!s)
        return;
    st = tgl_chats_x_poll_state(s);
    if ((i = fly_find(st, p, msg_id)) < 0)
        return;
    if (st->fly[i].before)
        tgl_chats_x_map_polls(s, st->fly[i].before->id, replace_with, st->fly[i].before);
    fly_drop(st, i);
}

int tgl_chats_poll_send(tgl_chats *s, tgl_peer p, int msg_id)
{
    const tgl_poll *x;
    tgl_value *q, *ip, *vec, *res = NULL;
    unsigned mine;
    int rc, i;
    if (!s || msg_id <= 0 || !(x = tgl_chats_x_poll(s, p, msg_id)))
        return TGL_ERR_ARG;
    mine = tgl_poll_chosen(x);
    vec = tgl_v_vector();
    for (i = 0; i < x->n; i++)
        if (mine & (1u << i))
            vec = push(vec, tgl_v_bytes(tgl_poll_data(x, i), x->opt[i].data_len));
    if (!(ip = tgl_chats_x_input_peer(s, p))) {
        tgl_value_free(vec);
        tgl_chats_poll_undo(s, p, msg_id);
        return TGL_ERR_ARG;
    }
    q = with(with(with(obj(s, "messages.sendVote"), "peer", ip), "msg_id", tgl_v_int(msg_id)), "options", vec);
    rc = tgl_chats_x_call(s, q, &res);
    if (rc == TGL_ERR_LOGGED_OUT)
        return rc;                                  /* the store is gone */
    if (rpc_was(s, rc, "MESSAGE_NOT_MODIFIED"))
        rc = TGL_OK;
    if (rc != TGL_OK) {
        tgl_chats_poll_undo(s, p, msg_id);
        return rc;
    }
    if ((i = fly_find(tgl_chats_x_poll_state(s), p, msg_id)) >= 0)
        fly_drop(tgl_chats_x_poll_state(s), i);
    if (res) {
        tgl_chats_x_apply(s, res);
        tgl_value_free(res);
    }
    return TGL_OK;
}

/* ---- results ---- */

typedef struct { const tgl_value *poll, *results; } upd_ctx;

static tgl_poll *from_update(const tgl_poll *old, void *ctx)
{
    const upd_ctx *u = (const upd_ctx *)ctx;
    return tgl_poll_update(old, u->poll, u->results);
}

void tgl_chats_poll_on_update(tgl_chats *s, const tgl_value *update)
{
    const tgl_value *id = tgl_get(update, "poll_id"), *poll;
    upd_ctx u;
    if (!s || !id || !id->i)
        return;
    poll = tgl_get(update, "poll");
    u.poll = poll && tgl_get(poll, "id") && tgl_get(poll, "id")->i == id->i ? poll : NULL;
    u.results = tgl_get(update, "results");
    tgl_chats_x_map_polls(s, id->i, from_update, &u);
}

int tgl_chats_poll_refresh(tgl_chats *s)
{
    tgl_poll_state *st;
    tgl_peer p;
    tgl_message_view v;
    tgl_value *q, *ip, *res = NULL;
    int64_t now = tgl_client_now_ms(), hash = 0;
    size_t n, k;
    int i, id = 0;
    if (!s)
        return 0;
    st = tgl_chats_x_poll_state(s);
    p = tgl_chats_opened(s);
    if (p.type == TGL_PEER_NONE)
        return 0;
    if (!same_peer(st->peer, p)) {                  /* another chat: what it shows is asked for again */
        memset(st->seen, 0, sizeof st->seen);
        st->peer = p;
    }
    if (now < st->quiet_until)
        return 0;
    n = tgl_chats_message_count(s);
    for (k = n; k > 0 && n - k < NEWEST && !id; k--) {
        if (!tgl_chats_message_at(s, k - 1, &v) || v.id <= 0 || !v.poll)
            continue;
        if ((v.poll->flags & TGL_POLL_CLOSED) && tgl_poll_shows_results(v.poll))
            continue;
        for (i = 0; i < TGL_POLL_SEEN && !(st->seen[i].id == v.id && now - st->seen[i].at < AGAIN_MS); i++)
            ;
        if (i < TGL_POLL_SEEN)
            continue;
        id = v.id;
        hash = v.poll->hash;
    }
    if (!id || !(ip = tgl_chats_x_input_peer(s, p)))
        return 0;
    for (i = 0; i < TGL_POLL_SEEN && st->seen[i].id != id; i++)
        ;
    if (i == TGL_POLL_SEEN)
        i = (int)(st->seen_at++ % TGL_POLL_SEEN);
    st->seen[i].id = id;
    st->seen[i].at = now;
    st->quiet_until = now + GAP_MS;
    q = with(with(with(obj(s, "messages.getPollResults"), "peer", ip), "msg_id", tgl_v_int(id)), "poll_hash", tgl_v_int(hash));
    if (tgl_chats_x_call(s, q, &res) == TGL_OK && res) {
        tgl_chats_x_apply(s, res);
        tgl_value_free(res);
    }
    return 1;
}

int tgl_chats_poll_votes(tgl_chats *s, tgl_peer p, int msg_id, int option, const char *offset, tgl_poll_voter_list *out)
{
    const tgl_poll *x;
    tgl_value *q, *ip, *res = NULL;
    const tgl_value *vec, *t;
    size_t i, n;
    int rc;
    if (!s || !out || msg_id <= 0 || !(x = tgl_chats_x_poll(s, p, msg_id)) || option < 0 || option >= x->n ||
        !(x->flags & TGL_POLL_PUBLIC) || !(ip = tgl_chats_x_input_peer(s, p)))
        return TGL_ERR_ARG;
    q = with(with(obj(s, "messages.getPollVotes"), "peer", ip), "id", tgl_v_int(msg_id));
    q = with(q, "option", tgl_v_bytes(tgl_poll_data(x, option), x->opt[option].data_len));
    if (offset && offset[0])
        q = with(q, "offset", tgl_v_str(offset));
    q = with(q, "limit", tgl_v_int(TGL_POLL_VOTERS));
    memset(out, 0, sizeof *out);                    /* after offset was read: it may be out->next */
    rc = tgl_chats_x_call(s, q, &res);
    if (rc != TGL_OK)
        return rc;
    tgl_chats_x_merge(s, tgl_get(res, "users"), tgl_get(res, "chats"));
    t = tgl_get(res, "count");
    out->total = t && t->i > 0 && t->i < INT_MAX ? (int)t->i : 0;
    vec = tgl_get(res, "votes");
    n = vec && vec->kind == TGL_V_VECTOR && vec->items ? vec->count : 0;
    for (i = 0; i < n && out->count < TGL_POLL_VOTERS; i++) {
        const tgl_value *peer = tgl_get(vec->items[i], "peer"), *date = tgl_get(vec->items[i], "date"), *id;
        tgl_poll_voter *e = &out->e[out->count];
        if ((id = tgl_get(peer, "user_id")) != NULL) e->who.type = TGL_PEER_USER;
        else if ((id = tgl_get(peer, "channel_id")) != NULL) e->who.type = TGL_PEER_CHANNEL;
        else if ((id = tgl_get(peer, "chat_id")) != NULL) e->who.type = TGL_PEER_GROUP;
        if (!id || id->i <= 0)
            continue;
        e->who.id = id->i;
        e->date = date && date->i > 0 && date->i < INT_MAX ? (int)date->i : 0;
        out->count++;
    }
    t = tgl_get(res, "next_offset");
    if (t && t->kind == TGL_V_BYTES && t->nbytes < TGL_POLL_OFFSET && !memchr(t->bytes, 0, t->nbytes) && n)
        memcpy(out->next, t->bytes, t->nbytes);
    tgl_value_free(res);
    return TGL_OK;
}

/* ---- creating and stopping ---- */

int tgl_chats_poll_can_create(tgl_chats *s, tgl_peer p) { return s && tgl_chats_x_can_poll(s, p); }

/* Trims spaces; 0 unless what is left is valid UTF-8 of min..max UTF-16 code units. */
static int fit(const char *s, int min, int max, const char **start, size_t *len)
{
    const unsigned char *p = (const unsigned char *)(s ? s : "");
    size_t a = 0, b = strlen((const char *)p), i = 0;
    int units = 0;
    while (a < b && (p[a] == ' ' || (p[a] >= 9 && p[a] <= 13)))
        a++;
    while (b > a && (p[b - 1] == ' ' || (p[b - 1] >= 9 && p[b - 1] <= 13)))
        b--;
    for (i = a; i < b; units++) {
        unsigned c = p[i];
        int extra = c < 0x80 ? 0 : (c & 0xe0) == 0xc0 && c >= 0xc2 ? 1 : (c & 0xf0) == 0xe0 ? 2 : (c & 0xf8) == 0xf0 && c <= 0xf4 ? 3 : -1;
        int k;
        if (extra < 0 || i + (size_t)extra >= b)
            return 0;
        for (k = 1; k <= extra; k++)
            if ((p[i + k] & 0xc0) != 0x80)
                return 0;
        i += (size_t)extra + 1;
        if (extra == 3)
            units++;
        if (units > max)
            return 0;
    }
    if (units < min || units > max)
        return 0;
    *start = (const char *)p + a;
    *len = b - a;
    return 1;
}

/* textWithEntities without entities */
static tgl_value *twe(tgl_chats *s, const char *p, size_t n)
{
    return with(with(obj(s, "textWithEntities"), "text", tgl_v_bytes(p, n)), "entities", tgl_v_vector());
}

int tgl_chats_poll_create(tgl_chats *s, tgl_peer p, const tgl_poll_new *x, int reply_to, int64_t *random_id)
{
    const char *qs, *os[TGL_POLL_NEW_MAX], *sol = NULL;
    size_t qn, on[TGL_POLL_NEW_MAX], soln = 0;
    tgl_value *q, *ip, *media, *poll, *answers, *res = NULL;
    tgl_dialog_view d;
    int i, rc;
    if (!s || !x || !random_id || x->n < TGL_POLL_NEW_MIN || x->n > TGL_POLL_NEW_MAX || reply_to < 0 ||
        (x->quiz && (x->multiple || x->correct < 0 || x->correct >= x->n)) ||
        !fit(x->question, 1, TGL_POLL_NEW_QUESTION, &qs, &qn))
        return TGL_ERR_ARG;
    for (i = 0; i < x->n; i++)
        if (!fit(x->option[i], 1, TGL_POLL_NEW_OPTION, &os[i], &on[i]))
            return TGL_ERR_ARG;
    if (x->quiz && !fit(x->solution, 0, TGL_POLL_NEW_SOLUTION, &sol, &soln))
        return TGL_ERR_ARG;
    if (!tgl_chats_x_can_poll(s, p))
        return TGL_CHATS_ERR_RIGHTS;
    if (!x->anonymous && tgl_chats_dialog_find(s, p, &d) && d.is_broadcast)
        return TGL_ERR_ARG;                         /* channels have anonymous polls only */
    if (!*random_id && (tgl_random(random_id, sizeof *random_id) != TGL_OK || !*random_id))
        return TGL_ERR_CRYPTO;
    answers = tgl_v_vector();
    for (i = 0; i < x->n; i++)
        answers = push(answers, with(obj(s, "inputPollAnswer"), "text", twe(s, os[i], on[i])));
    poll = with(with(obj(s, "poll"), "id", tgl_v_int(0)), "hash", tgl_v_int(0));
    if (!x->anonymous)
        poll = with(poll, "public_voters", tgl_v_bool(1));
    if (x->multiple)
        poll = with(poll, "multiple_choice", tgl_v_bool(1));
    if (x->quiz)
        poll = with(poll, "quiz", tgl_v_bool(1));
    poll = with(with(poll, "question", twe(s, qs, qn)), "answers", answers);
    media = with(obj(s, "inputMediaPoll"), "poll", poll);
    if (x->quiz) {
        media = with(media, "correct_answers", push(tgl_v_vector(), tgl_v_int(x->correct)));
        if (soln)
            media = with(with(media, "solution", tgl_v_bytes(sol, soln)), "solution_entities", tgl_v_vector());
    }
    if (!(ip = tgl_chats_x_input_peer(s, p))) {
        tgl_value_free(media);
        return TGL_ERR_ARG;
    }
    q = with(obj(s, "messages.sendMedia"), "peer", ip);
    if (reply_to)
        q = with(q, "reply_to", with(obj(s, "inputReplyToMessage"), "reply_to_msg_id", tgl_v_int(reply_to)));
    q = with(with(with(q, "media", media), "message", tgl_v_str("")), "random_id", tgl_v_int(*random_id));
    rc = tgl_chats_x_call(s, q, &res);
    if (rpc_was(s, rc, "RANDOM_ID_DUPLICATE")) {   /* an earlier attempt did arrive */
        tgl_chats_x_reload(s, p);
        return TGL_OK;
    }
    if (rc == TGL_OK && res) {
        tgl_chats_x_apply(s, res);
        tgl_value_free(res);
    }
    return rc;
}

int tgl_chats_poll_stop(tgl_chats *s, tgl_peer p, int msg_id)
{
    const tgl_poll *x;
    tgl_value *q, *ip, *media, *poll, *answers, *correct, *res = NULL;
    tgl_message_view v;
    size_t k, n;
    int i, rc, mine = 0;
    if (!s || msg_id <= 0 || !same_peer(tgl_chats_opened(s), p))
        return TGL_ERR_ARG;
    n = tgl_chats_message_count(s);
    for (k = 0; k < n && !mine; k++)
        mine = tgl_chats_message_at(s, k, &v) && v.id == msg_id && v.out && !v.forwarded;
    if (!mine || !(x = tgl_chats_x_poll(s, p, msg_id)) || (x->flags & TGL_POLL_CLOSED))
        return TGL_ERR_ARG;
    answers = tgl_v_vector();
    correct = tgl_v_vector();
    for (i = 0; i < x->n; i++) {
        const char *t = tgl_poll_text(x, i);
        answers = push(answers, with(with(obj(s, "pollAnswer"), "text", twe(s, t, strlen(t))), "option",
                                     tgl_v_bytes(tgl_poll_data(x, i), x->opt[i].data_len)));
        if (x->opt[i].flags & TGL_POLL_CORRECT)
            correct = push(correct, tgl_v_int(i));
    }
    poll = with(with(with(obj(s, "poll"), "id", tgl_v_int(x->id)), "hash", tgl_v_int(x->hash)), "closed", tgl_v_bool(1));
    if (x->flags & TGL_POLL_PUBLIC)
        poll = with(poll, "public_voters", tgl_v_bool(1));
    if (x->flags & TGL_POLL_MULTIPLE)
        poll = with(poll, "multiple_choice", tgl_v_bool(1));
    if (x->flags & TGL_POLL_QUIZ)
        poll = with(poll, "quiz", tgl_v_bool(1));
    if (x->flags & TGL_POLL_NO_REVOTE)
        poll = with(poll, "revoting_disabled", tgl_v_bool(1));
    if (x->flags & TGL_POLL_HIDE_RESULTS)
        poll = with(poll, "hide_results_until_close", tgl_v_bool(1));
    if (x->close_date)
        poll = with(poll, "close_date", tgl_v_int(x->close_date));
    if (x->close_period)
        poll = with(poll, "close_period", tgl_v_int(x->close_period));
    poll = with(with(poll, "question", twe(s, tgl_poll_question(x), strlen(tgl_poll_question(x)))), "answers", answers);
    media = with(obj(s, "inputMediaPoll"), "poll", poll);
    if ((x->flags & TGL_POLL_QUIZ) && correct && correct->count) {
        media = with(media, "correct_answers", correct);
        if (tgl_poll_solution(x)[0])
            media = with(with(media, "solution", tgl_v_str(tgl_poll_solution(x))), "solution_entities", tgl_v_vector());
    } else {
        tgl_value_free(correct);
    }
    if (!(ip = tgl_chats_x_input_peer(s, p))) {
        tgl_value_free(media);
        return TGL_ERR_ARG;
    }
    q = with(with(with(obj(s, "messages.editMessage"), "peer", ip), "id", tgl_v_int(msg_id)), "media", media);
    rc = tgl_chats_x_call(s, q, &res);
    if (rpc_was(s, rc, "MESSAGE_NOT_MODIFIED"))
        return TGL_OK;
    if (rc == TGL_OK && res) {
        tgl_chats_x_apply(s, res);
        tgl_value_free(res);
    }
    return rc;
}
