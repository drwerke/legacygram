/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Secret chats on the chat store: updates, the qts queue, the requests to the server and the sealed file. The protocol is
 * in tgl_e2e.c. Included at the end of tgl_chats.c.
 *
 * Order that matters: what arrived is saved, then acknowledged; what is sent is saved, then sent. Updates only change the
 * memory (they arrive inside a request); tgl_chats_e2e_sync does the rest. Every request lets updates run, so a chat is
 * looked up again by id after each one. */
#include "tgl_e2e_store.h"
#include "tgl_call.h"            /* messages.getDhConfig: tgl_call_dh_from_value validates p and g */

#define E2E_QUEUE_ROUNDS 100     /* slices of one catch-up */
#define E2E_SENDS 32             /* messages sent in one round */

struct e2e_ctx {
    char *path;
    tgl_e2e *e;                  /* NULL: not loaded */
    int status;                  /* tgl_e2e_store_state */
    uint8_t key[TGL_CACHE_KEY_LEN];
    char context[96];
    unsigned saved_rev, base_rev;
    int32_t saved_qts, acked_qts;
    int need_diff, in_diff, gap_again;
    int64_t retry_at;            /* seconds of the wall clock: nothing is tried before */
    int64_t clock_off;
    int fails;                   /* refusals in a row: the pause grows */
    int32_t force_rekey;
    int32_t shown;                /* the chat on screen: nothing to announce there */
    int no_send;                 /* tests */
    int requesting;              /* messages.requestEncryption in flight: an answer may overtake its result */
    struct { int32_t id; int discarded; uint64_t fp; uint8_t g[256]; size_t gn; } early;
};

static int64_t e2e_now(const tgl_chats *s)
{
    return tgl_client_server_time(s->c) + s->e2e->clock_off;
}

static void e2e_context_wipe(struct e2e_ctx *x)
{
    tgl_e2e_free(x->e);
    x->e = NULL;
    tgl_wipe(x->key, sizeof x->key);
    tgl_wipe(&x->early, sizeof x->early);
    x->saved_qts = x->acked_qts = 0;
    x->need_diff = x->gap_again = 0;
    x->retry_at = 0;
    x->fails = 0;
    x->force_rekey = 0;
}

static void e2e_drop(tgl_chats *s, int with_file)
{
    struct e2e_ctx *x = s->e2e;
    if (with_file) {
        tgl_e2e_store_remove(x->path);
        tgl_client_blob_remove(s->c, "e2e.key");
    }
    x->base_rev += (x->e ? x->e->rev : 0) + 1;
    e2e_context_wipe(x);
    x->status = TGL_E2E_STORE_WAITING;
}

/* The store forgets the account (tgl_chats_clear). If the file was ever looked at (which needs a signed-in account) and the client is not signed in any more, this
 * is a logout, ours or the server's: they go from the disk too. */
static void e2e_forget(tgl_chats *s)
{
    if (s->e2e) {
        const tgl_login_info *li = tgl_login_get(s->c);
        e2e_drop(s, s->e2e->status != TGL_E2E_STORE_WAITING && (!li || li->state != TGL_LOGIN_READY));
    }
}

static void e2e_destroy(tgl_chats *s)
{
    if (!s->e2e)
        return;
    e2e_context_wipe(s->e2e);
    free(s->e2e->path);
    free(s->e2e);
    s->e2e = NULL;
}

void tgl_chats_e2e_wipe(tgl_chats *s)
{
    if (s && s->e2e)
        e2e_drop(s, 1);
}

/* ------------------------------------------------------------------ the file */

static int e2e_save(tgl_chats *s)
{
    struct e2e_ctx *x = s->e2e;
    uint8_t *plain = NULL;
    size_t n = 0;
    int rc;
    if (!x || !x->e || x->status == TGL_E2E_STORE_UNREADABLE)
        return TGL_ERR_ARG;
    if (x->status == TGL_E2E_STORE_OK && x->e->rev == x->saved_rev)
        return TGL_OK;
    rc = tgl_e2e_export(x->e, &plain, &n);
    if (rc == TGL_OK) {
        rc = tgl_e2e_store_save(x->path, x->key, x->context, plain, n);
        tgl_wipe(plain, n);
        free(plain);
    }
    if (rc == TGL_OK) {
        x->status = TGL_E2E_STORE_OK;
        x->saved_rev = x->e->rev;
        x->saved_qts = x->e->qts;
    } else {
        x->status = TGL_E2E_STORE_IO;
        x->retry_at = (int64_t)time(NULL) + 5;
    }
    return rc;
}

/* Reads the file, or starts an empty state when there is none. Needs a signed-in account. */
static void e2e_load(tgl_chats *s)
{
    struct e2e_ctx *x = s->e2e;
    const tgl_login_info *li = tgl_login_get(s->c);
    uint8_t *plain = NULL;
    size_t n = 0, kn = 0;
    int have, file, rc;
    if (!x || x->e || x->status == TGL_E2E_STORE_UNREADABLE || !li || li->state != TGL_LOGIN_READY || li->user_id <= 0)
        return;
    x->retry_at = (int64_t)time(NULL) + 10;      /* cleared below when it works */
    snprintf(x->context, sizeof x->context, "legacygram-e2e-v1:%s:%lld", tgl_client_is_test(s->c) ? "test" : "prod", (long long)li->user_id);
    have = tgl_client_blob_load(s->c, "e2e.key", x->key, sizeof x->key, &kn);
    file = tgl_e2e_store_exists(x->path);
    if (have < 0 || file < 0) {
        x->status = TGL_E2E_STORE_IO;
        return;
    }
    have = have == 1 && kn == sizeof x->key;
    if (file) {
        if (!have) {
            x->status = TGL_E2E_STORE_UNREADABLE;
            return;
        }
        rc = tgl_e2e_store_load(x->path, x->key, x->context, &plain, &n);
        if (rc == 1) {
            x->e = tgl_e2e_import(plain, n);
            tgl_wipe(plain, n);
            free(plain);
        }
        if (!x->e) {
            x->status = rc == 1 || rc == TGL_ERR_SECURITY ? TGL_E2E_STORE_UNREADABLE : TGL_E2E_STORE_IO;
            return;
        }
    } else {
        if (!have && (tgl_random(x->key, sizeof x->key) != TGL_OK || tgl_client_blob_save(s->c, "e2e.key", x->key, sizeof x->key) != 1)) {
            x->status = TGL_E2E_STORE_IO;
            return;
        }
        if (!(x->e = tgl_e2e_new()))
            return;
    }
    x->status = TGL_E2E_STORE_OK;
    x->retry_at = 0;
    x->saved_rev = x->e->rev;
    x->saved_qts = x->e->have_qts ? x->e->qts : 0;
    x->need_diff = x->e->have_qts;
}

int tgl_chats_e2e_enable(tgl_chats *s, const char *path)
{
    if (!s || !path || !*path || strlen(path) > 1000)
        return TGL_ERR_ARG;
    if (!s->e2e) {
        s->e2e = (struct e2e_ctx *)calloc(1, sizeof *s->e2e);
        if (!s->e2e)
            return TGL_ERR_MEM;
        s->e2e->path = xdup(path);
        s->e2e->status = TGL_E2E_STORE_WAITING;
        if (!s->e2e->path) {
            free(s->e2e);
            s->e2e = NULL;
            return TGL_ERR_MEM;
        }
    }
    e2e_load(s);
    return TGL_OK;
}

tgl_e2e_store_state tgl_chats_e2e_status(const tgl_chats *s)
{
    return s && s->e2e ? (tgl_e2e_store_state)s->e2e->status : TGL_E2E_STORE_OFF;
}

void tgl_chats_e2e_reset(tgl_chats *s)
{
    if (!s || !s->e2e)
        return;
    tgl_chats_e2e_wipe(s);
    e2e_load(s);
}

/* The loaded state, or NULL. */
static tgl_e2e *e2e_get(const tgl_chats *s) { return s && s->e2e ? s->e2e->e : NULL; }

size_t tgl_chats_e2e_count(const tgl_chats *s)
{
    const tgl_e2e *e = e2e_get(s);
    size_t i, n = 0;
    for (i = 0; e && i < e->n; i++)
        n += !e->chat[i]->remove_after;
    return n;
}

const tgl_e2e_chat *tgl_chats_e2e_at(const tgl_chats *s, size_t i)
{
    const tgl_e2e *e = e2e_get(s);
    size_t k;
    for (k = 0; e && k < e->n; k++)
        if (!e->chat[k]->remove_after && i-- == 0)
            return e->chat[k];
    return NULL;
}

const tgl_e2e_chat *tgl_chats_e2e_find(const tgl_chats *s, int32_t id)
{
    const tgl_e2e_chat *c = tgl_e2e_find(e2e_get(s), id);
    return c && !c->remove_after ? c : NULL;
}

unsigned tgl_chats_e2e_rev(const tgl_chats *s)
{
    return s && s->e2e ? s->e2e->base_rev + (s->e2e->e ? s->e2e->e->rev : 0) : 0;
}

void tgl_chats_e2e_stats(const tgl_chats *s, unsigned out[TGL_E2E_STAT_COUNT])
{
    const tgl_e2e *e = e2e_get(s);
    memset(out, 0, TGL_E2E_STAT_COUNT * sizeof *out);
    if (e)
        memcpy(out, e->stat, sizeof e->stat);
}

void tgl_chats_e2e_test_clock(tgl_chats *s, int64_t offset) { if (s && s->e2e) s->e2e->clock_off = offset; }
void tgl_chats_e2e_test_rekey(tgl_chats *s, int32_t id) { if (s && s->e2e) s->e2e->force_rekey = id; }
void tgl_chats_e2e_test_no_send(tgl_chats *s, int on) { if (s && s->e2e) s->e2e->no_send = on; }

/* ------------------------------------------------------------------ what comes in */

/* "There is a new secret message" (or, secret = 2, a request): no chat, no name, no text, whatever the preview settings say. */
static void e2e_notify(tgl_chats *s, int secret, int count, int32_t date)
{
    tgl_notify_event *ev = NULL;
    size_t i;
    for (i = 0; i < s->nq_n; i++)
        if (s->nq[i].secret == secret)
            ev = &s->nq[i];
    if (!ev) {
        if (s->nq_n == TGL_NOTIFY_QUEUE) {
            s->nq_dropped += s->nq[0].count;
            memmove(&s->nq[0], &s->nq[1], (TGL_NOTIFY_QUEUE - 1) * sizeof s->nq[0]);
            s->nq_n--;
        }
        ev = &s->nq[s->nq_n++];
        memset(ev, 0, sizeof *ev);
        ev->secret = secret;
    }
    ev->date = date;
    ev->count = ev->count > 9999 - count ? 9999 : ev->count + count;
}

static void e2e_date(tgl_e2e *e, int64_t date)
{
    if (date > e->date && date <= INT32_MAX) {
        e->date = (int32_t)date;
        e->rev++;
    }
}

/* One EncryptedMessage of the queue. TGL_OK: dealt with (also when it was dropped). */
static int e2e_message(tgl_chats *s, const tgl_value *m)
{
    tgl_e2e *e = s->e2e->e;
    const tgl_value *b = vget(m, "bytes");
    tgl_e2e_chat *c = tgl_e2e_find(e, (int32_t)vi(m, "chat_id", 0));
    int fresh = 0, rc;
    int32_t date = ival(vi(m, "date", 0));
    if (!c) {
        e->stat[TGL_E2E_STAT_UNKNOWN_CHAT]++;
        return TGL_OK;
    }
    if (!b || b->kind != TGL_V_BYTES)
        return TGL_OK;
    rc = tgl_e2e_receive(e, c, b->bytes, b->nbytes, date, e2e_now(s), &fresh);
    if (fresh && !c->remove_after && c->id != s->e2e->shown)
        e2e_notify(s, 1, fresh, date);
    return rc;
}

/* An EncryptedChat. */
static void e2e_chat_update(tgl_chats *s, const tgl_value *ch, int32_t date)
{
    struct e2e_ctx *x = s->e2e;
    tgl_e2e *e = x->e;
    int32_t id = (int32_t)vi(ch, "id", 0);
    tgl_e2e_chat *c = tgl_e2e_find(e, id);
    int64_t me = self_id(s);
    const tgl_value *g;
    if (is(ch, "encryptedChatRequested")) {
        int64_t admin = vi(ch, "admin_id", 0);
        g = vget(ch, "g_a");
        if (!c && admin > 0 && admin != me && vi(ch, "participant_id", 0) == me && g && g->kind == TGL_V_BYTES)
            if (tgl_e2e_add_requested(e, id, vi(ch, "access_hash", 0), admin, ival(vi(ch, "date", date)), g->bytes, g->nbytes)) {
                s->crev++;                        /* the cache keeps the person's name with it */
                e2e_notify(s, 2, 1, ival(vi(ch, "date", date)));
            }
    } else if (is(ch, "encryptedChat")) {
        g = vget(ch, "g_a_or_b");
        if (!g || g->kind != TGL_V_BYTES)
            return;
        if (!c) {
            if (x->requesting && vi(ch, "admin_id", 0) == me && g->nbytes <= sizeof x->early.g) {
                x->early.id = id; x->early.discarded = 0;
                x->early.fp = (uint64_t)vi(ch, "key_fingerprint", 0);
                x->early.gn = g->nbytes;
                memcpy(x->early.g, g->bytes, g->nbytes);
            }
        } else if (c->state == TGL_E2E_WAITING && vi(ch, "admin_id", 0) == me && vi(ch, "participant_id", 0) == c->peer_id) {
            tgl_e2e_confirm(e, c, g->bytes, g->nbytes, (uint64_t)vi(ch, "key_fingerprint", 0), e2e_now(s));
        } else if (c->state == TGL_E2E_ACCEPTING && c->accept_tried) {
            tgl_e2e_accepted(e, c, e2e_now(s));
        }
    } else if (is(ch, "encryptedChatDiscarded")) {
        int history = vflag(ch, "history_deleted");
        if (!c) {
            if (x->requesting) {
                x->early.id = id; x->early.discarded = 1;
            }
        } else if (c->state == TGL_E2E_REQUESTED || c->remove_after) {
            tgl_e2e_remove(e, id);                 /* withdrawn, or accepted on another device: quietly gone */
        } else {
            tgl_e2e_end(e, c, TGL_E2E_END_PEER, 0);
            c->discard_pending = 0;
            if (history)
                tgl_e2e_forget_history(e, c);
            e->rev++;
        }
    }
}

static int e2e_update(tgl_chats *s, const tgl_value *u, const char *n)
{
    struct e2e_ctx *x = s->e2e;
    tgl_e2e *e;
    if (strcmp(n, "updateNewEncryptedMessage") != 0 && strcmp(n, "updateEncryption") != 0 &&
        strcmp(n, "updateEncryptedMessagesRead") != 0 && strcmp(n, "updateEncryptedChatTyping") != 0)
        return 0;
    if (!x || !(e = x->e))
        return 1;                        /* not enabled: left for another device, or for the catch-up */
    if (strcmp(n, "updateNewEncryptedMessage") == 0) {
        int64_t qts = vi(u, "qts", 0);
        if (!e->have_qts)
            return 1;
        if (x->in_diff) {
            x->gap_again = 1;
        } else if (x->need_diff || qts > (int64_t)e->qts + 1) {
            x->need_diff = 1;
        } else if (qts == (int64_t)e->qts + 1) {
            if (e2e_message(s, vget(u, "message")) == TGL_OK) {
                e->qts = (int32_t)qts;
                e2e_date(e, vi(u, "message.date", 0));
                e->rev++;
            } else {
                x->need_diff = 1;
            }
        }
    } else if (strcmp(n, "updateEncryption") == 0) {
        e2e_chat_update(s, vget(u, "chat"), ival(vi(u, "date", 0)));
    } else {
        tgl_e2e_chat *c = tgl_e2e_find(e, (int32_t)vi(u, "chat_id", 0));
        if (c && strcmp(n, "updateEncryptedMessagesRead") == 0)
            tgl_e2e_peer_read(e, c, ival(vi(u, "max_date", 0)), e2e_now(s));
        else if (c) {
            c->typing_until = e2e_now(s) + 6;
            x->base_rev++;
        }
    }
    return 1;
}

static void e2e_mark_gap(tgl_chats *s)
{
    struct e2e_ctx *x = s->e2e;
    if (!x || !x->e || !x->e->have_qts)
        return;
    if (x->in_diff)
        x->gap_again = 1;
    else
        x->need_diff = 1;
}

/* ------------------------------------------------------------------ requests */

static tgl_value *e2e_peer(const tgl_chats *s, const tgl_e2e_chat *c)
{
    return vobj(s, "inputEncryptedChat", "chat_id", tgl_v_int(c->id), "access_hash", tgl_v_int(c->access_hash), END);
}

/* TGL_ERR_RPC whose answer means: not now, the same request again later. */
static int e2e_transient(const tgl_chats *s)
{
    const tgl_rpc_error *er = tgl_client_last_rpc_error(s->c);
    return !er || er->code == 420 || er->code >= 500 || er->code < 0 || strncmp(er->message, "MSG_WAIT", 8) == 0;
}

/* The answers that say the chat does not exist any more. */
static int e2e_fatal(const tgl_chats *s)
{
    static const char *const names[] = { "ENCRYPTION_DECLINED", "ENCRYPTION_ALREADY_DECLINED", "ENCRYPTION_ID_INVALID",
                                         "CHAT_ID_INVALID", "USER_IS_BLOCKED", "USER_DELETED", "INPUT_USER_DEACTIVATED",
                                         "ENCRYPTION_ALREADY_ACCEPTED" };
    size_t i;
    for (i = 0; i < sizeof names / sizeof *names; i++)
        if (rpc_is(s, names[i]))
            return 1;
    return 0;
}

static void e2e_later(tgl_chats *s)
{
    const tgl_rpc_error *er = tgl_client_last_rpc_error(s->c);
    int wait = 10 << (s->e2e->fails < 6 ? s->e2e->fails : 6);      /* 10 s to about 10 minutes: an unknown refusal may last */
    s->e2e->fails++;
    if (er && er->code == 420) {
        const char *p = strrchr(er->message, '_');
        if (p && atoi(p + 1) > 0)
            wait = atoi(p + 1) < 3600 ? atoi(p + 1) : 3600;
    }
    s->e2e->retry_at = (int64_t)time(NULL) + wait;
}

/* A fresh messages.getDhConfig: p and g validated, with the server's random bytes. */
static int e2e_dh_config(tgl_chats *s, tgl_call_dh *dh)
{
    tgl_value *q = vobj(s, "messages.getDhConfig", "version", tgl_v_int(0), "random_length", tgl_v_int(256), END), *res = NULL;
    int rc = call(s, q, &res);
    memset(dh, 0, sizeof *dh);
    if (rc == TGL_OK)
        rc = tgl_call_dh_from_value(dh, res);
    tgl_value_free(res);
    return rc;
}

int tgl_chats_e2e_request(tgl_chats *s, int64_t user_id, int32_t *chat_id)
{
    struct e2e_ctx *x;
    tgl_call_dh dh;
    uint8_t a[256], ga[256];
    tgl_value *iu, *q, *res = NULL;
    tgl_e2e_chat *c = NULL;
    int32_t rnd = 0, id;
    size_t i, live = 0;
    int rc;
    if (!e2e_get(s) || user_id <= 0 || user_id == self_id(s))
        return TGL_ERR_ARG;
    x = s->e2e;
    for (i = 0; i < x->e->n; i++)
        live += x->e->chat[i]->state != TGL_E2E_ENDED || x->e->chat[i]->discard_pending;
    if (live >= TGL_E2E_MAX_CHATS || !(iu = input_user(s, user_id)))
        return TGL_ERR_ARG;
    rc = e2e_dh_config(s, &dh);
    if (rc == TGL_OK)
        rc = tgl_e2e_dh_make(dh.prime, dh.g, dh.random, dh.have_random ? sizeof dh.random : 0, a, ga);
    if (rc == TGL_OK)
        rc = tgl_random(&rnd, sizeof rnd);
    if (rc != TGL_OK || !x->e) {
        tgl_value_free(iu);
        goto done;
    }
    q = vobj(s, "messages.requestEncryption", "user_id", iu, "random_id", tgl_v_int(rnd ? rnd : 1), "g_a", tgl_v_bytes(ga, 256), END);
    x->early.id = 0;
    x->requesting = 1;
    rc = call(s, q, &res);
    x->requesting = 0;
    if (rc != TGL_OK || !x->e)
        goto done;
    id = (int32_t)vi(res, "id", 0);
    if (is(res, "encryptedChatWaiting") || is(res, "encryptedChat"))
        c = tgl_e2e_add_waiting(x->e, id, vi(res, "access_hash", 0), user_id, ival(vi(res, "date", 0)), dh.prime, dh.g, a);
    if (!c) {
        rc = TGL_ERR_PROTO;
        goto done;
    }
    s->crev++;
    if (x->early.id == id) {                      /* the answer overtook the result */
        if (x->early.discarded)
            tgl_e2e_end(x->e, c, TGL_E2E_END_PEER, 0);
        else
            tgl_e2e_confirm(x->e, c, x->early.g, x->early.gn, x->early.fp, e2e_now(s));
    }
    if (chat_id)
        *chat_id = id;
    rc = e2e_save(s);
done:
    tgl_value_free(res);
    tgl_wipe(&dh, sizeof dh);
    tgl_wipe(a, sizeof a);
    return rc;
}

/* messages.acceptEncryption with the values already saved; repeated as it is until the server answers. */
static int e2e_accept_send(tgl_chats *s, int32_t id)
{
    tgl_e2e_chat *c = tgl_e2e_find(e2e_get(s), id);
    tgl_value *q, *res = NULL;
    int rc, tried;
    if (!c || c->state != TGL_E2E_ACCEPTING)
        return TGL_OK;
    tried = c->accept_tried;
    c->accept_tried = 1;
    s->e2e->e->rev++;
    rc = e2e_save(s);
    if (rc != TGL_OK)
        return rc;
    q = vobj(s, "messages.acceptEncryption", "peer", e2e_peer(s, c), "g_b", tgl_v_bytes(c->my_g, 256),
             "key_fingerprint", tgl_v_int((int64_t)c->key_fp), END);
    rc = call(s, q, &res);
    c = tgl_e2e_find(e2e_get(s), id);
    if (c && c->state == TGL_E2E_ACCEPTING) {
        if (rc == TGL_OK && is(res, "encryptedChat")) {
            tgl_e2e_accepted(s->e2e->e, c, e2e_now(s));
        } else if (rc == TGL_OK) {
            tgl_e2e_end(s->e2e->e, c, TGL_E2E_END_SERVER, 0);
        } else if (rc == TGL_ERR_RPC) {
            if (tried && rpc_is(s, "ENCRYPTION_ALREADY_ACCEPTED"))
                tgl_e2e_accepted(s->e2e->e, c, e2e_now(s));     /* our earlier try got through */
            else if (e2e_transient(s))
                e2e_later(s);
            else
                tgl_e2e_end(s->e2e->e, c, TGL_E2E_END_SERVER, !e2e_fatal(s));
        }
    }
    tgl_value_free(res);
    if (e2e_get(s))
        e2e_save(s);
    return rc == TGL_ERR_RPC ? TGL_OK : rc;
}

int tgl_chats_e2e_accept(tgl_chats *s, int32_t id)
{
    tgl_call_dh dh;
    tgl_e2e_chat *c = tgl_e2e_find(e2e_get(s), id);
    int rc;
    if (!c || c->state != TGL_E2E_REQUESTED)
        return TGL_ERR_ARG;
    rc = e2e_dh_config(s, &dh);
    c = tgl_e2e_find(e2e_get(s), id);                 /* it may have been taken back in the meantime */
    if (rc == TGL_OK)
        rc = c && c->state == TGL_E2E_REQUESTED
                 ? tgl_e2e_accept(s->e2e->e, c, dh.prime, dh.g, dh.random, dh.have_random ? sizeof dh.random : 0, e2e_now(s))
                 : TGL_ERR_ARG;
    tgl_wipe(&dh, sizeof dh);
    if (rc != TGL_OK) {
        if (e2e_get(s))
            e2e_save(s);
        return rc;
    }
    return e2e_accept_send(s, id);
}

int tgl_chats_e2e_discard(tgl_chats *s, int32_t id, int delete_history)
{
    tgl_e2e *e = e2e_get(s);
    tgl_e2e_chat *c = tgl_e2e_find(e, id);
    if (!c || c->remove_after)
        return TGL_ERR_ARG;
    if (c->state == TGL_E2E_ENDED && !c->discard_pending) {
        tgl_e2e_remove(e, id);
    } else {
        tgl_e2e_end(e, c, TGL_E2E_END_US, 1);
        c->discard_history = delete_history != 0;
        c->remove_after = 1;
        tgl_e2e_forget_history(e, c);
    }
    return e2e_save(s);
}

/* A local action on a chat: done, saved; sync sends what it produced. */
static int e2e_local(tgl_chats *s, int rc)
{
    int saved = e2e_get(s) ? e2e_save(s) : TGL_OK;
    return rc != TGL_OK ? rc : saved;
}

int tgl_chats_e2e_send(tgl_chats *s, int32_t id, const char *utf8, int64_t reply_to, int64_t *rid)
{
    tgl_e2e_chat *c = tgl_e2e_find(e2e_get(s), id);
    char *text = NULL;
    tgl_fmt *fmt = NULL;
    int rc;
    if (!c || !utf8 || s->e2e->status != TGL_E2E_STORE_OK)
        return TGL_ERR_ARG;
    rc = tgl_chats_x_compose(utf8, TGL_E2E_MAX_TEXT, 0, &text, &fmt);
    if (rc != TGL_OK)
        return rc;
    rc = tgl_e2e_send_text(s->e2e->e, c, text, fmt, reply_to, e2e_now(s), rid);
    sfree(&text);
    if (fmt)
        tgl_wipe(fmt, fmt->bytes);
    free(fmt);
    return e2e_local(s, rc);
}

int tgl_chats_e2e_set_ttl(tgl_chats *s, int32_t id, int32_t seconds)
{
    tgl_e2e_chat *c = tgl_e2e_find(e2e_get(s), id);
    return c ? e2e_local(s, tgl_e2e_set_ttl(s->e2e->e, c, seconds, e2e_now(s))) : TGL_ERR_ARG;
}

int tgl_chats_e2e_delete(tgl_chats *s, int32_t id, const int64_t *ids, size_t n)
{
    tgl_e2e_chat *c = tgl_e2e_find(e2e_get(s), id);
    return c && ids ? e2e_local(s, tgl_e2e_delete(s->e2e->e, c, ids, n, e2e_now(s))) : TGL_ERR_ARG;
}

int tgl_chats_e2e_flush(tgl_chats *s, int32_t id)
{
    tgl_e2e_chat *c = tgl_e2e_find(e2e_get(s), id);
    return c ? e2e_local(s, tgl_e2e_flush(s->e2e->e, c, e2e_now(s))) : TGL_ERR_ARG;
}

int tgl_chats_e2e_read(tgl_chats *s, int32_t id)
{
    tgl_e2e_chat *c = tgl_e2e_find(e2e_get(s), id);
    if (!c)
        return TGL_ERR_ARG;
    tgl_e2e_read(s->e2e->e, c, e2e_now(s));
    return e2e_local(s, TGL_OK);
}

void tgl_chats_e2e_tick(tgl_chats *s)
{
    if (e2e_get(s)) {
        tgl_e2e_tick(s->e2e->e, e2e_now(s));
        e2e_save(s);
    }
}

int64_t tgl_chats_e2e_next_expiry(const tgl_chats *s)
{
    int64_t t = e2e_get(s) ? tgl_e2e_next_expiry(s->e2e->e) : 0, now;
    if (!t)
        return -1;
    now = e2e_now(s);
    return t > now ? t - now : 0;
}

int64_t tgl_chats_e2e_now(const tgl_chats *s) { return s && s->e2e ? e2e_now(s) : 0; }

void tgl_chats_e2e_set_shown(tgl_chats *s, int32_t id)
{
    if (s && s->e2e)
        s->e2e->shown = id;
}

/* ------------------------------------------------------------------ catching up */

/* The secret part of one updates.difference: chats that begin, then the messages, then the chats that ended. */
static int e2e_apply_difference(tgl_chats *s, const tgl_value *res)
{
    const tgl_value *ups = vget(res, "other_updates"), *msgs = vget(res, "new_encrypted_messages");
    size_t i, nu = vcount(ups, 4096), nm = vcount(msgs, 4096);
    int pass, rc = TGL_OK;
    reg_peers(s, vget(res, "users"), NULL);
    for (pass = 0; pass < 2; pass++) {
        for (i = 0; i < nu; i++) {
            const tgl_value *u = ups->items[i];
            if (is(u, "updateEncryption")) {
                if (is(vget(u, "chat"), "encryptedChatDiscarded") == pass)
                    e2e_chat_update(s, vget(u, "chat"), ival(vi(u, "date", 0)));
            } else if (pass && is(u, "updateEncryptedMessagesRead")) {
                e2e_update(s, u, "updateEncryptedMessagesRead");
            }
        }
        for (i = 0; !pass && i < nm && rc == TGL_OK; i++)
            rc = e2e_message(s, msgs->items[i]);
    }
    return rc;
}

static int e2e_get_state(tgl_chats *s, int32_t *pts, int32_t *qts, int32_t *date)
{
    tgl_value *q = vobj(s, "updates.getState", END), *res = NULL;
    int rc = call(s, q, &res);
    if (rc != TGL_OK)
        return rc;
    if (!is(res, "updates.state"))
        rc = TGL_ERR_PROTO;
    *pts = ival(vi(res, "pts", 0)); *qts = ival(vi(res, "qts", 0)); *date = ival(vi(res, "date", 0));
    tgl_value_free(res);
    return rc;
}

/* updates.getDifference with the current pts (the cloud side reloads by itself) and the stored date and qts. Only the
 * secret part of the answer is used. The qts passed is the one on disk: the call acknowledges it. */
static int e2e_difference(tgl_chats *s)
{
    struct e2e_ctx *x = s->e2e;
    int32_t pts, qts, date;
    int rc, round, done = 0;
    rc = e2e_get_state(s, &pts, &qts, &date);
    for (round = 0; rc == TGL_OK && !done && round < E2E_QUEUE_ROUNDS; round++) {
        tgl_value *q, *res = NULL;
        const tgl_value *st;
        if (!x->e || e2e_save(s) != TGL_OK)
            return TGL_OK;                       /* nothing is asked for, and so acknowledged, past what is stored */
        q = vobj(s, "updates.getDifference", "pts", tgl_v_int(pts), "date", tgl_v_int(x->e->date), "qts", tgl_v_int(x->saved_qts), END);
        x->gap_again = 0;
        x->in_diff = 1;
        rc = call(s, q, &res);
        x->in_diff = 0;
        if (rc != TGL_OK || !x->e)
            break;
        if (is(res, "updates.differenceEmpty")) {
            e2e_date(x->e, vi(res, "date", 0));
            done = 1;
        } else if (is(res, "updates.differenceTooLong")) {
            pts = ival(vi(res, "pts", pts));
        } else if (is(res, "updates.difference") || is(res, "updates.differenceSlice")) {
            st = vget(res, is(res, "updates.difference") ? "state" : "intermediate_state");
            done = is(res, "updates.difference");
            rc = e2e_apply_difference(s, res);
            if (rc == TGL_OK && st) {
                int64_t nq = vi(st, "qts", x->e->qts);
                if (nq > x->e->qts)
                    x->e->qts = ival(nq);
                pts = ival(vi(st, "pts", pts));
                e2e_date(x->e, vi(st, "date", 0));
                x->e->rev++;
            }
        } else {
            rc = TGL_ERR_PROTO;
        }
        tgl_value_free(res);
        if (rc == TGL_OK && e2e_save(s) != TGL_OK)
            return TGL_OK;
    }
    if (rc == TGL_OK && done && !x->gap_again)
        x->need_diff = 0;
    else if (rc == TGL_OK)
        x->retry_at = (int64_t)time(NULL) + (done ? 0 : 10);
    return rc;
}

/* ------------------------------------------------------------------ one round of work */

static int e2e_send_queue(tgl_chats *s, int32_t id, int *budget)
{
    for (;;) {
        tgl_e2e_chat *c = tgl_e2e_find(e2e_get(s), id);
        const tgl_e2e_item *it;
        tgl_value *q, *res = NULL;
        int64_t rid;
        int rc;
        if (!c || *budget <= 0 || !(it = tgl_e2e_next_out(c)))
            return TGL_OK;
        if (e2e_save(s) != TGL_OK)               /* on disk before it leaves, with its numbers and random_id */
            return TGL_OK;
        rid = it->rid;
        q = vobj(s, it->service ? "messages.sendEncryptedService" : "messages.sendEncrypted", "peer", e2e_peer(s, c),
                 "random_id", tgl_v_int(rid), "data", tgl_v_bytes(it->p, it->n), END);
        rc = call(s, q, &res);
        (*budget)--;
        c = tgl_e2e_find(e2e_get(s), id);
        if (rc == TGL_OK) {
            s->e2e->fails = 0;
            if (c)
                tgl_e2e_sent(s->e2e->e, c, rid, ival(vi(res, "date", 0)));
            tgl_value_free(res);
            continue;
        }
        if (rc != TGL_ERR_RPC)
            return rc;                           /* the same bytes go again after the reconnection */
        if (c && rpc_is(s, "RANDOM_ID_DUPLICATE")) {
            tgl_e2e_sent(s->e2e->e, c, rid, 0);
            continue;
        }
        if (c && e2e_fatal(s))
            tgl_e2e_end(s->e2e->e, c, TGL_E2E_END_SERVER, 0);
        else
            e2e_later(s);
        return TGL_OK;
    }
}

int tgl_chats_e2e_needs_sync(const tgl_chats *s)
{
    const struct e2e_ctx *x = s ? s->e2e : NULL;
    const tgl_e2e *e;
    int64_t now, t;
    uint32_t i;
    if (!x || x->status == TGL_E2E_STORE_UNREADABLE || (int64_t)time(NULL) < x->retry_at)
        return 0;
    if (!(e = x->e))
        return tgl_login_get(s->c)->state == TGL_LOGIN_READY;
    now = e2e_now(s);
    if (!e->have_qts || x->need_diff || e->rev != x->saved_rev || x->saved_qts > x->acked_qts)
        return 1;
    t = tgl_e2e_next_expiry(e);
    if (t && t <= now)
        return 1;
    for (i = 0; i < e->n; i++) {
        const tgl_e2e_chat *c = e->chat[i];
        if (c->discard_pending || c->state == TGL_E2E_ACCEPTING || c->read_pending || (!x->no_send && tgl_e2e_next_out(c)) ||
            tgl_e2e_wants_dh(c, now) || (c->id == x->force_rekey && c->state == TGL_E2E_READY))
            return 1;
    }
    return 0;
}

int tgl_chats_e2e_sync(tgl_chats *s)
{
    struct e2e_ctx *x = s ? s->e2e : NULL;
    int32_t ids[TGL_E2E_MAX_CHATS];
    uint32_t i, n;
    int rc = TGL_OK, budget = E2E_SENDS;
    if (!x || x->status == TGL_E2E_STORE_UNREADABLE || (int64_t)time(NULL) < x->retry_at)
        return TGL_OK;
    if (!x->e)
        e2e_load(s);
    if (!x->e)
        return TGL_OK;
    if (!x->e->have_qts) {                        /* the first ever position in the queue */
        int32_t pts, qts, date;
        rc = e2e_get_state(s, &pts, &qts, &date);
        if (rc != TGL_OK || !x->e)
            goto out;
        x->e->qts = qts; x->e->date = date; x->e->have_qts = 1;
        x->e->rev++;
        x->acked_qts = qts;
    }
    if (x->need_diff)
        rc = e2e_difference(s);
    if (rc != TGL_OK || !x->e)
        goto out;
    tgl_e2e_tick(x->e, e2e_now(s));
    if (e2e_save(s) != TGL_OK)
        return TGL_OK;
    if (x->saved_qts > x->acked_qts) {            /* only what is on disk */
        int32_t upto = x->saved_qts;
        tgl_value *res = NULL;
        rc = call(s, vobj(s, "messages.receivedQueue", "max_qts", tgl_v_int(upto), END), &res);
        tgl_value_free(res);
        if (rc == TGL_ERR_RPC) {
            e2e_later(s);
            rc = TGL_OK;
        } else if (rc != TGL_OK) {
            goto out;
        }
        x->acked_qts = upto;
    }
    for (n = 0; x->e && n < x->e->n; n++)
        ids[n] = x->e->chat[n]->id;
    for (i = 0; i < n && rc == TGL_OK; i++) {
        tgl_e2e_chat *c = tgl_e2e_find(x->e, ids[i]);
        if (!c)
            continue;
        if (c->discard_pending) {
            tgl_value *res = NULL;
            tgl_value *q = vobj(s, "messages.discardEncryption", "chat_id", tgl_v_int(c->id), END);
            if (q && c->discard_history && tgl_v_set(q, "delete_history", tgl_v_bool(1)) != TGL_OK) {
                tgl_value_free(q);
                q = NULL;
            }
            int yes, already;
            rc = call(s, q, &res);
            yes = rc == TGL_OK && res && res->kind == TGL_V_BOOL && res->i;
            already = rc == TGL_ERR_RPC && (rpc_is(s, "ENCRYPTION_ALREADY_DECLINED") || rpc_is(s, "ENCRYPTION_DECLINED"));
            tgl_value_free(res);
            if (rc == TGL_ERR_RPC && e2e_transient(s)) {
                e2e_later(s);
                rc = TGL_OK;
                continue;
            }
            if (rc != TGL_OK && rc != TGL_ERR_RPC)
                break;
            rc = TGL_OK;
            if (x->e)
                x->e->stat[yes ? TGL_E2E_STAT_DISCARD_OK : already ? TGL_E2E_STAT_DISCARD_ALREADY : TGL_E2E_STAT_DISCARD_REFUSED]++;
            if ((c = tgl_e2e_find(x->e, ids[i])) != NULL) {
                c->discard_pending = 0;
                x->e->rev++;
            }
        }
        if ((c = tgl_e2e_find(x->e, ids[i])) == NULL)
            continue;
        if (c->remove_after && !c->discard_pending) {
            tgl_e2e_remove(x->e, ids[i]);
            continue;
        }
        if (c->state == TGL_E2E_ACCEPTING)
            rc = e2e_accept_send(s, ids[i]);
        if (rc != TGL_OK || (c = tgl_e2e_find(x->e, ids[i])) == NULL)
            continue;
        {
            int want = tgl_e2e_wants_dh(c, e2e_now(s));
            if (!want && x->force_rekey == c->id && c->state == TGL_E2E_READY && c->rk == TGL_E2E_RK_NONE)
                want = TGL_E2E_DH_START;
            if (want) {
                tgl_call_dh dh;
                rc = e2e_dh_config(s, &dh);
                if (rc == TGL_OK && (c = tgl_e2e_find(e2e_get(s), ids[i])) != NULL) {
                    const uint8_t *rnd = dh.have_random ? dh.random : NULL;
                    int done = want == TGL_E2E_DH_START
                                   ? tgl_e2e_rekey_start(x->e, c, rnd, rnd ? sizeof dh.random : 0, e2e_now(s))
                                   : tgl_e2e_rekey_answer(x->e, c, rnd, rnd ? sizeof dh.random : 0, e2e_now(s));
                    if (done != TGL_OK)
                        e2e_later(s);
                    x->force_rekey = 0;
                } else if (rc == TGL_ERR_RPC || rc == TGL_ERR_SECURITY || rc == TGL_ERR_PROTO) {
                    e2e_later(s);
                    rc = TGL_OK;
                }
                tgl_wipe(&dh, sizeof dh);
            }
        }
        if (rc == TGL_OK && !x->no_send)
            rc = e2e_send_queue(s, ids[i], &budget);
        if (rc == TGL_OK && (c = tgl_e2e_find(e2e_get(s), ids[i])) != NULL && c->read_pending && c->state == TGL_E2E_READY) {
            tgl_value *res = NULL;
            int32_t upto = c->read_date;
            rc = call(s, vobj(s, "messages.readEncryptedHistory", "peer", e2e_peer(s, c), "max_date", tgl_v_int(upto), END), &res);
            tgl_value_free(res);
            if (rc == TGL_ERR_RPC)
                rc = TGL_OK;                      /* a receipt is not worth insisting on */
            if (rc == TGL_OK && (c = tgl_e2e_find(e2e_get(s), ids[i])) != NULL && c->read_date == upto) {
                c->read_pending = 0;
                x->e->rev++;
            }
        }
    }
out:
    if (x->e)
        e2e_save(s);
    if (rc == TGL_ERR_RPC) {
        e2e_later(s);
        return TGL_OK;
    }
    if (rc == TGL_ERR_PROTO || rc == TGL_ERR_MEM || rc == TGL_ERR_SECURITY)
        x->retry_at = (int64_t)time(NULL) + 10;  /* the same answer again would follow at once */
    return rc == TGL_ERR_NET || rc == TGL_ERR_TIMEOUT || rc == TGL_ERR_LOGGED_OUT || rc == TGL_ERR_INTERRUPTED ||
           rc == TGL_ERR_TRANSPORT ? rc : TGL_OK;
}
