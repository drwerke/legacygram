/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Offline tests of core/tgl_sched.c: the client is logged in but its server does not exist, so updates are applied locally and
 * every request fails. The requests themselves: tests/test_sched.py. */
#include "tgl_chats.h"
#include "tgl_tl.h"
#include "tgl_sched.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <time.h>

#define END ((const char *)NULL)
static void check_fail(const char *file, int line, const char *expr)
{
    fprintf(stderr, "FAIL %s:%d: %s\n", file, line, expr);
    exit(1);
}
#define CHECK(c) do { if (!(c)) check_fail(__FILE__, __LINE__, #c); } while (0)

/* internals of core/tgl_client.c / tgl_chats.c (deliberately not in the public headers) */
int tgl_client_blob_pack_auth(int dc, const tgl_auth_key *a, uint8_t out[288]);
int tgl_client_blob_pack_state(int dc, int logged_in, int64_t uid, uint8_t out[24]);
void tgl_chats_set_timeout_ms(tgl_chats *s, int ms);
void tgl_chats_test_arm(tgl_chats *s);

static tgl_schema *S;
static char *g_schema_text;
static size_t g_schema_len;

static void load_schema(void)
{
    char err[200];
    FILE *f = fopen("schema/api.tl", "rb");
    CHECK(f != NULL);
    CHECK(fseek(f, 0, SEEK_END) == 0);
    g_schema_len = (size_t)ftell(f);
    CHECK(fseek(f, 0, SEEK_SET) == 0);
    g_schema_text = malloc(g_schema_len + 1);
    CHECK(g_schema_text && fread(g_schema_text, 1, g_schema_len, f) == g_schema_len);
    g_schema_text[g_schema_len] = 0;
    fclose(f);
    S = tgl_schema_parse(g_schema_text, g_schema_len, err, sizeof err);
    CHECK(S != NULL);
}

static tgl_value *vobj(const char *name, ...)
{
    va_list ap;
    tgl_value *o = tgl_v_object(S, name);
    const char *k;
    int bad = o == NULL;
    va_start(ap, name);
    while ((k = va_arg(ap, const char *)) != NULL) {
        tgl_value *v = va_arg(ap, tgl_value *);
        if (bad || !v) { tgl_value_free(v); bad = 1; }
        else if (tgl_v_set(o, k, v) != TGL_OK) bad = 1;
    }
    va_end(ap);
    CHECK(!bad);
    return o;
}

static tgl_value *vec1(tgl_value *a)
{
    tgl_value *v = tgl_v_vector();
    CHECK(v && tgl_v_push(v, a) == TGL_OK);
    return v;
}

/* ------------------------------------------------------------ mock storage and client */
typedef struct { char name[2][48]; uint8_t data[2][512]; size_t len[2]; int n; } mstore;
static int ms_load(void *ctx, const char *name, uint8_t *buf, size_t cap, size_t *n)
{
    mstore *m = ctx;
    int i;
    *n = 0;
    for (i = 0; i < m->n; i++)
        if (strcmp(m->name[i], name) == 0 && m->len[i] <= cap) {
            memcpy(buf, m->data[i], m->len[i]);
            *n = m->len[i];
            return 1;
        }
    return 0;
}
static int ms_save(void *ctx, const char *name, const uint8_t *buf, size_t n)
{
    mstore *m = ctx;
    int i;
    for (i = 0; i < m->n; i++)
        if (strcmp(m->name[i], name) == 0)
            break;
    if (i == 2 || n > 512)
        return 0;
    if (i == m->n)
        m->n++;
    snprintf(m->name[i], sizeof m->name[i], "%s", name);
    memcpy(m->data[i], buf, n);
    m->len[i] = n;
    return 1;
}
static int ms_remove(void *ctx, const char *name)
{
    (void)ctx; (void)name;
    return 1;
}

#define SELF 777001
static tgl_chats *g_s;
static tgl_client *g_c;
static mstore g_ms;

static void on_update(void *ctx, const tgl_value *u) { (void)ctx; tgl_chats_on_update(g_s, u); }

static void setup(void)
{
    tgl_client_config cfg;
    tgl_auth_key a;
    uint8_t b[288], sb[24];
    char err[200];
    int i;
    memset(&g_ms, 0, sizeof g_ms);
    memset(&a, 0, sizeof a);
    for (i = 0; i < 256; i++) a.key[i] = (uint8_t)(i * 31 + 7);
    a.key_id = 0x1234567;
    CHECK(tgl_client_blob_pack_auth(2, &a, b) == TGL_OK);
    CHECK(ms_save(&g_ms, "auth.dc2", b, sizeof b) == 1);
    CHECK(tgl_client_blob_pack_state(2, 1, SELF, sb) == TGL_OK);
    CHECK(ms_save(&g_ms, "state", sb, sizeof sb) == 1);
    memset(&cfg, 0, sizeof cfg);
    cfg.api_id = 4242;
    cfg.api_hash = "0123456789abcdef0123456789abcdef";
    cfg.device_model = "test"; cfg.system_version = "1"; cfg.app_version = "1"; cfg.lang_code = "en";
    cfg.storage.ctx = &g_ms; cfg.storage.load = ms_load; cfg.storage.save = ms_save; cfg.storage.remove = ms_remove;
    cfg.on_update = on_update;
    cfg.override_host = "127.0.0.1";
    cfg.override_port = 1;                                  /* nobody listens: connection refused */
    g_c = tgl_client_new(&cfg, g_schema_text, g_schema_len, err, sizeof err);
    CHECK(g_c != NULL);
    CHECK(tgl_client_restore(g_c) == TGL_OK && tgl_client_restore(g_c) == TGL_OK);    /* idempotent, no network */
    CHECK(tgl_login_get(g_c)->state == TGL_LOGIN_READY && tgl_login_get(g_c)->user_id == SELF);
    g_s = tgl_chats_new(g_c);
    CHECK(g_s != NULL);
    tgl_chats_set_timeout_ms(g_s, 1000);
}

static void teardown(void)
{
    tgl_chats_free(g_s);
    tgl_client_free(g_c);
}


/* ------------------------------------------------------------ builders */
static tgl_value *peer(int64_t id) { return vobj("peerUser", "user_id", tgl_v_int(id), END); }

static tgl_value *msg(int id, int64_t uid, int date, const char *text, int out, int sched)
{
    tgl_value *m = vobj("message", "id", tgl_v_int(id), "peer_id", peer(uid), "date", tgl_v_int(date), "message", tgl_v_str(text), END);
    if (out) CHECK(tgl_v_set(m, "out", tgl_v_bool(1)) == TGL_OK);
    CHECK(tgl_v_set(m, "from_id", peer(out ? SELF : uid)) == TGL_OK);
    if (sched) CHECK(tgl_v_set(m, "from_scheduled", tgl_v_bool(1)) == TGL_OK);
    return m;
}

static void apply(tgl_value *update, int64_t uid)
{
    tgl_value *u, *users = tgl_v_vector(), *who;
    CHECK(users != NULL);
    who = vobj("user", "id", tgl_v_int(uid), "access_hash", tgl_v_int(uid * 3), "first_name", tgl_v_str("Ada"), END);
    CHECK(tgl_v_push(users, who) == TGL_OK);
    u = vobj("updates", "updates", vec1(update), "users", users, "chats", tgl_v_vector(), "date", tgl_v_int(1), "seq", tgl_v_int(0), END);
    tgl_chats_on_update(g_s, u);
    tgl_value_free(u);
}

static void scheduled(int id, int64_t uid, int date, const char *text)
{
    apply(vobj("updateNewScheduledMessage", "message", msg(id, uid, date, text, 1, 0), END), uid);
}

static tgl_value *ids(const int *v, int n)
{
    tgl_value *a = tgl_v_vector();
    int i;
    CHECK(a != NULL);
    for (i = 0; i < n; i++) CHECK(tgl_v_push(a, tgl_v_int(v[i])) == TGL_OK);
    return a;
}

static void incoming(int id, int64_t uid, const char *text, int out, int sched, int pts)
{
    apply(vobj("updateNewMessage", "message", msg(id, uid, (int)time(NULL), text, out, sched),
               "pts", tgl_v_int(pts), "pts_count", tgl_v_int(1), END), uid);
}

#define ADA 42
int main(void)
{
    tgl_peer ada = { TGL_PEER_USER, ADA }, self = { TGL_PEER_USER, SELF };
    tgl_dialog_view d;
    tgl_notify_event ev[TGL_NOTIFY_SUMMARY_AFTER];
    const tgl_sched_item *it;
    int now, i, del[3];
    signal(SIGPIPE, SIG_IGN);
    load_schema();
    setup();
    now = (int)tgl_sched_now(g_s);

    /* dates, by the server's clock */
    CHECK(tgl_sched_check_date(g_s, now + 60) == 0);
    CHECK(tgl_sched_check_date(g_s, TGL_SCHED_ONLINE) == 0);
    CHECK(tgl_sched_check_date(g_s, now + 5) == TGL_SCHED_ERR_TIME);
    CHECK(tgl_sched_check_date(g_s, now - 100) == TGL_SCHED_ERR_TIME);
    CHECK(tgl_sched_check_date(g_s, now + TGL_SCHED_MAX_AHEAD + 100) == TGL_SCHED_ERR_TIME);
    CHECK(tgl_sched_check_date(g_s, -1) == TGL_SCHED_ERR_TIME);

    /* a chat whose list nobody asked for is not followed, and nothing of a scheduled message reaches the chats */
    tgl_chats_test_arm(g_s);
    incoming(5, ADA, "a real message 5", 0, 0, 0);
    CHECK(tgl_chats_open(g_s, ada) == TGL_OK);
    CHECK(tgl_chats_notify_take(g_s, ev, TGL_NOTIFY_SUMMARY_AFTER) <= 1);
    scheduled(5, ADA, now + 100, "secret");
    CHECK(tgl_sched_count(g_s, ada) == 0);

    /* a send that cannot reach the server: nothing is scheduled, but the list is followed from now on */
    CHECK(tgl_sched_send(g_s, ada, "   ", now + 100, 0) == TGL_ERR_ARG);
    CHECK(tgl_sched_send(g_s, ada, "x", now - 5, 0) == TGL_SCHED_ERR_TIME);
    CHECK(tgl_sched_send(g_s, ada, "x", TGL_SCHED_ONLINE, 0) == TGL_ERR_ARG);      /* status unknown */
    CHECK(!tgl_sched_can_when_online(g_s, ada));
    CHECK(tgl_sched_send(g_s, ada, "x", now + 100, 0) != TGL_OK);
    CHECK(tgl_sched_count(g_s, ada) == 0);
    CHECK(tgl_sched_needs_load(g_s, ada));
    {
        size_t history = tgl_chats_message_count(g_s);
        unsigned rev = tgl_chats_messages_rev(g_s);
        CHECK(tgl_chats_dialog_find(g_s, ada, &d));
        i = d.unread;
        scheduled(5, ADA, now + 200, "later");             /* the same number as the real message: another space */
        scheduled(3, ADA, now + 100, "sooner");
        CHECK(tgl_sched_count(g_s, ada) == 2 && tgl_chats_messages_rev(g_s) != rev);
        it = tgl_sched_at(g_s, ada, 0);
        CHECK(it && it->id == 3 && !strcmp(it->text, "sooner"));
        CHECK(tgl_sched_at(g_s, ada, 1)->id == 5 && !tgl_sched_at(g_s, ada, 2));
        CHECK(tgl_chats_message_count(g_s) == history);
        CHECK(tgl_chats_dialog_find(g_s, ada, &d) && d.unread == i && !strcmp(d.last.text, "a real message 5"));
        CHECK(tgl_chats_notify_take(g_s, ev, TGL_NOTIFY_SUMMARY_AFTER) == 0);

        scheduled(5, ADA, now + 50, "moved");              /* the same id again: replaced, not doubled */
        CHECK(tgl_sched_count(g_s, ada) == 2 && tgl_sched_at(g_s, ada, 0)->id == 5);

        del[0] = 5; del[1] = -7; del[2] = 0;
        apply(vobj("updateDeleteScheduledMessages", "peer", peer(ADA), "messages", ids(del, 3), END), ADA);
        CHECK(tgl_sched_count(g_s, ada) == 1 && tgl_chats_message_count(g_s) == history);
    }

    /* hostile: no message, an empty one, a service message, an edit with nothing */
    apply(vobj("updateNewScheduledMessage", "message", vobj("messageEmpty", "id", tgl_v_int(9), END), END), ADA);
    apply(vobj("updateNewScheduledMessage", "message",
               vobj("messageService", "id", tgl_v_int(9), "peer_id", peer(ADA), "date", tgl_v_int(1),
                    "action", vobj("messageActionPinMessage", END), END), END), ADA);
    scheduled(-1, ADA, now, "bad id");
    scheduled(0, ADA, now, "bad id");
    CHECK(tgl_sched_count(g_s, ada) == 1);
    CHECK(tgl_sched_delete(g_s, ada, 99) == TGL_SCHED_ERR_GONE);
    CHECK(tgl_sched_edit(g_s, ada, 99, "x", 0) == TGL_SCHED_ERR_GONE);
    CHECK(tgl_sched_edit(g_s, ada, 3, "x", now - 1) == TGL_SCHED_ERR_TIME);
    CHECK(tgl_sched_edit(g_s, ada, 3, NULL, 0) == TGL_ERR_ARG);
    CHECK(tgl_sched_send_now(g_s, ada, -3) == TGL_ERR_ARG);
    CHECK(tgl_sched_send_now(g_s, ada, 3) != TGL_OK);       /* offline: it stays */
    CHECK(tgl_sched_count(g_s, ada) == 1);

    /* the cap: never more than the server allows, the soonest ones stay */
    for (i = 100; i < 260; i++)
        scheduled(i, ADA, now + 1000 + i, "many");
    CHECK(tgl_sched_count(g_s, ada) == TGL_SCHED_MAX);
    CHECK(tgl_sched_at(g_s, ada, 0)->id == 3);
    CHECK(tgl_sched_send(g_s, ada, "one more", now + 100, 0) != TGL_OK);

    /* a reminder that goes off notifies although it is ours; other own messages do not */
    incoming(20, SELF, "note to self", 1, 0, 0);
    CHECK(tgl_chats_notify_take(g_s, ev, TGL_NOTIFY_SUMMARY_AFTER) == 0);
    incoming(21, SELF, "water the plants", 1, 1, 0);
    CHECK(tgl_chats_notify_take(g_s, ev, TGL_NOTIFY_SUMMARY_AFTER) == 1);
    CHECK(ev[0].msg_id == 21 && ev[0].peer.id == SELF && !strcmp(ev[0].text, "water the plants"));
    incoming(21, SELF, "water the plants", 1, 1, 0);        /* never twice */
    CHECK(tgl_chats_notify_take(g_s, ev, TGL_NOTIFY_SUMMARY_AFTER) == 0);
    incoming(22, ADA, "our scheduled one going out", 1, 1, 0);
    CHECK(tgl_chats_notify_take(g_s, ev, TGL_NOTIFY_SUMMARY_AFTER) == 0);
    CHECK(tgl_chats_dialog_find(g_s, self, &d));

    /* logout forgets them */
    tgl_chats_clear(g_s);
    CHECK(tgl_sched_count(g_s, ada) == 0);
    teardown();
    tgl_schema_free(S);
    free(g_schema_text);
    printf("sched: ok\n");
    return 0;
}
