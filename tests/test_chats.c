/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Offline tests for core/tgl_chats.c: the client is logged in (preloaded state/key) but its server does not exist, so
 * every network call must fail cleanly while updates are applied locally. Server-side behaviour (paging, pts gaps,
 * sync, sending, races) is covered by tests/test_chats.py against a fake server written from the Telegram docs. */
#include "tgl_chats_thread_int.h"
#include "tgl_chats.h"
#include "tgl_tl.h"
#include "tgl_voice.h"
#include "tgl_jpeg.h"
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
static tgl_value *user(int64_t id, const char *first, int with_hash, int min)
{
    tgl_value *u = vobj("user", "id", tgl_v_int(id), "first_name", tgl_v_str(first), END);
    if (with_hash) CHECK(tgl_v_set(u, "access_hash", tgl_v_int(id * 3)) == TGL_OK);
    if (min) CHECK(tgl_v_set(u, "min", tgl_v_bool(1)) == TGL_OK);
    return u;
}

static tgl_value *msg(int id, int64_t peer_user, int out, int date, const char *text)
{
    tgl_value *m = vobj("message", "id", tgl_v_int(id), "peer_id", vobj("peerUser", "user_id", tgl_v_int(peer_user), END),
                        "date", tgl_v_int(date), "message", tgl_v_str(text), END);
    if (out) CHECK(tgl_v_set(m, "out", tgl_v_bool(1)) == TGL_OK);
    else CHECK(tgl_v_set(m, "from_id", vobj("peerUser", "user_id", tgl_v_int(peer_user), END)) == TGL_OK);
    return m;
}

/* An Updates envelope with one update and optional users; pts = 0 builds the update without pts bookkeeping */
static tgl_value *upd_new(tgl_value *m, int pts, tgl_value *users)
{
    tgl_value *u = vobj("updateNewMessage", "message", m, "pts", tgl_v_int(pts), "pts_count", tgl_v_int(1), END);
    return vobj("updates", "updates", vec1(u), "users", users ? users : tgl_v_vector(), "chats", tgl_v_vector(),
                "date", tgl_v_int(1), "seq", tgl_v_int(0), END);
}

static void apply(tgl_value *u)
{
    tgl_chats_on_update(g_s, u);
    tgl_value_free(u);
}

static tgl_peer P(tgl_peer_type t, int64_t id) { tgl_peer p; p.type = t; p.id = id; return p; }
static tgl_peer U(int64_t id) { return P(TGL_PEER_USER, id); }

/* ------------------------------------------------------------ tests */
static void test_empty(void)
{
    tgl_dialog_view d;
    tgl_message_view m;
    setup();
    CHECK(tgl_chats_dialog_count(g_s) == 0 && !tgl_chats_dialog_at(g_s, 0, &d));
    CHECK(!tgl_chats_dialogs_loaded(g_s) && !tgl_chats_dialogs_complete(g_s));
    CHECK(tgl_chats_message_count(g_s) == 0 && !tgl_chats_message_at(g_s, 0, &m));
    CHECK(tgl_chats_opened(g_s).type == TGL_PEER_NONE);
    CHECK(tgl_chats_open(g_s, U(5000)) == TGL_ERR_ARG);                 /* unknown peer */
    CHECK(tgl_chats_open(g_s, P(TGL_PEER_NONE, 0)) == TGL_OK);          /* closing is always fine */
    CHECK(tgl_chats_send_begin(g_s, "hello") == TGL_ERR_ARG);           /* no open chat */
    CHECK(tgl_chats_send_perform(g_s, 1) == TGL_ERR_ARG);
    CHECK(tgl_chats_send_discard(g_s, 1) == TGL_ERR_ARG);
    CHECK(tgl_chats_send_perform(g_s, 0) == TGL_ERR_ARG && tgl_chats_send_perform(g_s, -5) == TGL_ERR_ARG);
    CHECK(tgl_chats_mark_read(g_s) == TGL_OK || tgl_chats_mark_read(g_s) == TGL_ERR_ARG);
    tgl_chats_on_update(g_s, NULL);                                     /* garbage in: nothing happens */
    tgl_chats_mark_stale(g_s);
    CHECK(tgl_chats_needs_sync(g_s) == 1);
    /* the network is down: errors, no crash, state unchanged */
    CHECK(tgl_chats_sync(g_s) != TGL_OK);
    CHECK(tgl_chats_load_more_dialogs(g_s) != TGL_OK);
    CHECK(tgl_chats_dialog_count(g_s) == 0 && !tgl_chats_dialogs_loaded(g_s));
    tgl_chats_clear(g_s);
    tgl_chats_clear(g_s);                                               /* idempotent */
    teardown();
}

static void test_updates_offline(void)
{
    tgl_dialog_view d;
    tgl_message_view m;
    unsigned dr, mr;
    setup();
    dr = tgl_chats_dialogs_rev(g_s);
    /* before the first page of dialogs nothing is shown: updates only teach the store about the peers */
    apply(upd_new(msg(10, 5000, 0, 1000, "hello"), 0, vec1(user(5000, "Ada", 1, 0))));
    apply(upd_new(msg(11, 5001, 0, 2000, "second"), 0, vec1(user(5001, "Bob", 1, 0))));
    CHECK(tgl_chats_dialog_count(g_s) == 0 && tgl_chats_dialogs_rev(g_s) == dr);
    CHECK(!tgl_chats_dialog_find(g_s, U(5000), &d));
    CHECK(tgl_chats_message_count(g_s) == 0);
    mr = tgl_chats_messages_rev(g_s);
    /* open, then updates reach the open chat history only once it is loaded: nothing is invented here */
    CHECK(tgl_chats_open(g_s, U(5000)) == TGL_OK && tgl_chats_opened(g_s).id == 5000);
    CHECK(tgl_chats_open(g_s, U(5001)) == TGL_OK);
    CHECK(tgl_chats_message_count(g_s) == 0 && !tgl_chats_history_loaded(g_s));
    CHECK(tgl_chats_load_older(g_s) != TGL_OK);                         /* offline */
    CHECK(tgl_chats_message_count(g_s) == 0);
    mr = tgl_chats_messages_rev(g_s);
    /* sending: validation and the pending message */
    {
        int64_t a, b;
        CHECK(tgl_chats_send_begin(g_s, "") == TGL_ERR_ARG);
        CHECK(tgl_chats_send_begin(g_s, " \t\r\n ") == TGL_ERR_ARG);
        CHECK(tgl_chats_send_begin(g_s, "bad \xff utf8") == TGL_ERR_ARG);
        CHECK(tgl_chats_send_begin(g_s, "overlong \xc0\xaf") == TGL_ERR_ARG);
        CHECK(tgl_chats_send_begin(g_s, "surrogate \xed\xa0\x80") == TGL_ERR_ARG);
        CHECK(tgl_chats_send_begin(g_s, NULL) == TGL_ERR_ARG);
        CHECK(tgl_chats_messages_rev(g_s) == mr);                       /* failed begins change nothing */
        a = tgl_chats_send_begin(g_s, "  hi there \n");
        CHECK(a > 0);
        CHECK(tgl_chats_messages_rev(g_s) != mr);
        CHECK(tgl_chats_message_count(g_s) == 1 && tgl_chats_message_at(g_s, 0, &m));
        CHECK(m.send_state == TGL_SEND_PENDING && m.id == 0 && m.local_id == a && m.out && strcmp(m.text, "hi there") == 0);
        b = tgl_chats_send_begin(g_s, "second");
        CHECK(b > 0 && b != a);
        CHECK(tgl_chats_message_count(g_s) == 2);
        /* offline: the send fails, the message turns FAILED and stays; a retry fails the same way */
        CHECK(tgl_chats_send_perform(g_s, a) != TGL_OK);
        CHECK(tgl_chats_message_at(g_s, 0, &m) && m.send_state == TGL_SEND_FAILED && m.local_id == a);
        CHECK(tgl_chats_send_perform(g_s, a) != TGL_OK);
        CHECK(tgl_chats_message_count(g_s) == 2);
        CHECK(tgl_chats_send_perform(g_s, 12345) == TGL_ERR_ARG);       /* unknown local id */
        /* pending messages of a chat survive switching to another chat but are not shown there */
        CHECK(tgl_chats_open(g_s, U(5000)) == TGL_OK);
        CHECK(tgl_chats_message_count(g_s) == 0);
        CHECK(tgl_chats_open(g_s, U(5001)) == TGL_OK);
        CHECK(tgl_chats_message_count(g_s) == 2);
        CHECK(tgl_chats_send_discard(g_s, a) == TGL_OK);
        CHECK(tgl_chats_send_discard(g_s, a) == TGL_ERR_ARG);
        CHECK(tgl_chats_send_perform(g_s, a) == TGL_ERR_ARG);
        CHECK(tgl_chats_message_count(g_s) == 1 && tgl_chats_message_at(g_s, 0, &m) && m.local_id == b);
        CHECK(tgl_chats_open(g_s, P(TGL_PEER_NONE, 0)) == TGL_OK);
        CHECK(tgl_chats_send_perform(g_s, b) != TGL_OK);                /* works with the chat closed (fails: offline) */
        CHECK(tgl_chats_send_discard(g_s, b) == TGL_OK);
    }
    tgl_chats_clear(g_s);
    CHECK(tgl_chats_dialog_count(g_s) == 0 && tgl_chats_opened(g_s).type == TGL_PEER_NONE);
    teardown();
}

static void test_utf16_limit(void)
{
    char *s = malloc(20000);
    size_t i;
    tgl_message_view m;
    CHECK(s != NULL);
    setup();
    apply(upd_new(msg(10, 5000, 0, 1000, "x"), 0, vec1(user(5000, "Ada", 1, 0))));
    CHECK(tgl_chats_open(g_s, U(5000)) == TGL_OK);
    memset(s, 'a', 4096); s[4096] = 0;
    CHECK(tgl_chats_send_begin(g_s, s) > 0);
    memset(s, 'a', 4097); s[4097] = 0;
    CHECK(tgl_chats_send_begin(g_s, s) == TGL_ERR_ARG);
    for (i = 0; i < 2048; i++) memcpy(s + i * 4, "\xf0\x9f\x98\x80", 4);       /* U+1F600: 2 UTF-16 units each */
    s[2048 * 4] = 0;
    CHECK(tgl_chats_send_begin(g_s, s) > 0);                             /* exactly 4096 units */
    memcpy(s + 2048 * 4, "\xf0\x9f\x98\x80", 4); s[2049 * 4] = 0;
    CHECK(tgl_chats_send_begin(g_s, s) == TGL_ERR_ARG);                  /* 4098 units */
    for (i = 0; i < 3000; i++) memcpy(s + i * 3, "\xe2\x82\xac", 3);        /* U+20AC: one unit, 3 bytes each */
    s[3000 * 3] = 0;
    CHECK(tgl_chats_send_begin(g_s, s) > 0);                             /* bytes > 4096 but units fine */
    CHECK(tgl_chats_message_count(g_s) == 3);
    CHECK(tgl_chats_message_at(g_s, 2, &m) && strlen(m.text) == 9000);
    free(s);
    teardown();
}

static void test_hostile_updates(void)
{
    tgl_dialog_view d;
    int i;
    setup();
    /* none of this may crash, leak or show anything: the dialog list was never loaded */
    apply(upd_new(msg(10, 5000, 0, 1000, "ok"), 0, vec1(user(5000, "Ada", 1, 0))));
    apply(upd_new(msg(11, 5000, 0, 1001, "bad \xff\xfe \xc3( \xed\xa0\x80 end"), 0,
                  vec1(user(5000, "Ad\xff" "a", 1, 0))));
    apply(upd_new(msg(-5, 5000, 0, 1002, "negative id"), 0, NULL));
    apply(upd_new(msg(0, 5000, 0, 1002, "zero id"), 0, NULL));
    apply(upd_new(msg(5, -7, 0, 1002, "negative peer"), 0, NULL));
    apply(upd_new(msg(0x7fffffff, 5000, 0, 0x7fffffff, "max values"), 2147483647, NULL));
    apply(upd_new(msg(20, 5000, 0, -5, "negative date"), -9, NULL));
    {
        tgl_value *ids = tgl_v_vector();
        for (i = 0; i < 5000; i++) CHECK(tgl_v_push(ids, tgl_v_int(i * 7 - 100)) == TGL_OK);
        apply(vobj("updateShort", "update", vobj("updateDeleteMessages", "messages", ids, "pts", tgl_v_int(5),
                                                    "pts_count", tgl_v_int(5000), END), "date", tgl_v_int(1), END));
    }
    apply(vobj("updateShort", "update", vobj("updateReadHistoryInbox", "peer", vobj("peerUser", "user_id", tgl_v_int(424242), END),
                                              "max_id", tgl_v_int(100), "still_unread_count", tgl_v_int(0), "pts", tgl_v_int(6),
                                              "pts_count", tgl_v_int(1), END), "date", tgl_v_int(1), END));
    apply(vobj("updateShort", "update", vobj("updateEditMessage", "message", msg(99, 424242, 0, 5, "edit of nothing"),
                                              "pts", tgl_v_int(7), "pts_count", tgl_v_int(1), END), "date", tgl_v_int(1), END));
    apply(vobj("updatesTooLong", END));
    apply(vobj("updateShort", "update", vobj("updateChannelTooLong", "channel_id", tgl_v_int(-1), END), "date", tgl_v_int(1), END));
    apply(vobj("updateShort", "update", vobj("updateNewMessage", "message",
                 vobj("messageEmpty", "id", tgl_v_int(3), END), "pts", tgl_v_int(8), "pts_count", tgl_v_int(1), END),
                 "date", tgl_v_int(1), END));
    CHECK(tgl_chats_dialog_count(g_s) == 0 && !tgl_chats_dialog_find(g_s, U(5000), &d));
    CHECK(tgl_chats_needs_sync(g_s) == 1);
    /* the peer data was kept, so the chat can be opened and pending texts work */
    CHECK(tgl_chats_open(g_s, U(5000)) == TGL_OK);
    CHECK(tgl_chats_open(g_s, U(-7)) == TGL_ERR_ARG);
    CHECK(tgl_chats_opened(g_s).id == 5000);                              /* a failed open keeps the old chat */
    teardown();
}

static void test_stress_and_caps(void)
{
    int i, n = 0;
    int64_t id;
    setup();
    /* thousands of peers through updates: the table is bounded and nothing is quadratic enough to hang */
    for (i = 0; i < 3000; i++) {
        char nm[32];
        snprintf(nm, sizeof nm, "U%d", i);
        apply(upd_new(msg(1000 + i, 8000 + i, 0, 10000 + i, "m"), 0, vec1(user(8000 + i, nm, 1, 0))));
    }
    CHECK(tgl_chats_open(g_s, U(8000 + 2999)) == TGL_OK);
    /* pending messages are capped: the 65th is refused with MEM, discarding makes room again */
    for (i = 0; i < 200; i++) {
        id = tgl_chats_send_begin(g_s, "pending");
        if (id > 0) n++;
        else { CHECK(id == TGL_ERR_MEM); break; }
    }
    CHECK(n == 64 && tgl_chats_message_count(g_s) == 64);
    CHECK(tgl_chats_message_count(g_s) <= TGL_CHATS_MAX_MESSAGES);
    {
        tgl_message_view m;
        CHECK(tgl_chats_message_at(g_s, 0, &m));
        CHECK(tgl_chats_send_discard(g_s, m.local_id) == TGL_OK);
        CHECK(tgl_chats_send_begin(g_s, "room again") > 0);
    }
    tgl_chats_clear(g_s);
    CHECK(tgl_chats_message_count(g_s) == 0);
    CHECK(tgl_chats_open(g_s, U(8000)) == TGL_ERR_ARG);                   /* clear forgot the peers too */
    teardown();
}

/* Saved Messages can be opened and written to before the server has mentioned our own user. */
static void test_saved_messages(void)
{
    int64_t me;
    tgl_message_view v;
    setup();
    CHECK(tgl_client_connect(g_c) != TGL_OK);          /* no server here, but the stored login gets loaded */
    me = tgl_login_get(g_c)->user_id;
    CHECK(me > 0);
    CHECK(tgl_chats_open(g_s, U(me)) == TGL_OK);
    CHECK(tgl_chats_send_begin(g_s, "note to self") > 0);
    CHECK(tgl_chats_message_count(g_s) == 1 && tgl_chats_message_at(g_s, 0, &v) && strcmp(v.text, "note to self") == 0);
    apply(upd_new(msg(10, 5000, 0, 1000, "a"), 0, vec1(user(me, "Me", 1, 0))));
    CHECK(tgl_chats_message_at(g_s, 0, &v) && strcmp(v.from_name, "Me") == 0);
    teardown();
}

static void test_min_users(void)
{
    setup();
    apply(upd_new(msg(10, 5000, 0, 1000, "a"), 0, vec1(user(5000, "Ada", 1, 0))));
    /* a min user without hash arrives later: the stored hash must stay usable */
    apply(upd_new(msg(11, 5000, 0, 1001, "b"), 0, vec1(user(5000, "Changed", 0, 1))));
    CHECK(tgl_chats_open(g_s, U(5000)) == TGL_OK);
    CHECK(tgl_chats_send_begin(g_s, "still can send") > 0);
    /* a min user never seen before has no access_hash: it cannot be opened */
    apply(upd_new(msg(12, 5002, 0, 1002, "c"), 0, vec1(user(5002, "Ghost", 0, 1))));
    CHECK(tgl_chats_open(g_s, U(5002)) == TGL_ERR_ARG);
    /* a deleted-account user object without hash */
    {
        tgl_value *u = vobj("user", "id", tgl_v_int(7001), "deleted", tgl_v_bool(1), END);
        apply(upd_new(msg(13, 7001, 0, 1003, "d"), 0, vec1(u)));
        CHECK(tgl_chats_open(g_s, U(7001)) == TGL_ERR_ARG);
    }
    teardown();
}


/* ------------------------------------------------------------ snapshot: hand-built input, export round trip, fuzz */
typedef struct { uint8_t b[8192]; size_t n; } W;
static void w8(W *w, unsigned v) { CHECK(w->n < sizeof w->b); w->b[w->n++] = (uint8_t)v; }
static void w32(W *w, uint32_t v) { int i; for (i = 0; i < 4; i++) w8(w, (v >> (8 * i)) & 255); }
static void w64(W *w, uint64_t v) { int i; for (i = 0; i < 8; i++) w8(w, (unsigned)((v >> (8 * i)) & 255)); }
static void wstr(W *w, const char *t) { size_t n = strlen(t); w32(w, (uint32_t)n); while (n--) w8(w, (unsigned char)*t++); }
static void wpeer(W *w, int type, int64_t id, uint32_t bits, const char *title, const char *first, const char *last,
                  const char *un, const char *phone, int status, int was)
{
    w8(w, (unsigned)type); w64(w, (uint64_t)id); w64(w, (uint64_t)(id * 3)); w32(w, bits);
    w32(w, 0); w32(w, 0); w32(w, 0); w32(w, 0); w32(w, 0);
    w8(w, (unsigned)status); w32(w, (uint32_t)was);
    wstr(w, title); wstr(w, first); wstr(w, last); wstr(w, un); wstr(w, phone);
}
static void wmsg(W *w, int id, int out, const char *text, int64_t from, int64_t local)
{
    w32(w, (uint32_t)id); w32(w, 1000u + (unsigned)id); w8(w, 0); w8(w, (unsigned)out); w8(w, 0); w8(w, 0);
    w64(w, (uint64_t)from); w64(w, (uint64_t)local);
    wstr(w, text); wstr(w, ""); wstr(w, "");
}
/* bits: 1 known, 2 hash, 8 self, 64 broadcast, 131072 contact */
static size_t build_snap(uint8_t *out, int64_t uid, int env, unsigned version)
{
    W w;
    memset(&w, 0, sizeof w);
    w.b[0] = 'L'; w.b[1] = 'G'; w.b[2] = 'S'; w.b[3] = '1'; w.n = 4;
    w32(&w, version);
    w8(&w, (unsigned)env); w8(&w, 0); w8(&w, 0); w8(&w, 0);
    w64(&w, (uint64_t)uid);
    w64(&w, 2);                                       /* next_local: the file itself holds higher local ids */
    w32(&w, 4);
    wpeer(&w, 1, SELF, 1 | 2 | 8, "Me", "Me", "", "me", "123456", 0, 0);
    wpeer(&w, 1, 5000, 1 | 2 | 131072, "Ada L", "Ada", "L", "ada", "39333111", 2, 5555);
    wpeer(&w, 3, 600, 1 | 2 | 64, "News", "", "", "", "", 0, 0);
    wpeer(&w, 1, 5001, 1 | 2, "Bob", "Bob", "", "", "", 1, 4000000000u > 0x7fffffff ? 0x7fffffff : 0);
    w8(&w, 1); w32(&w, 2);                            /* dialogs loaded; two rows */
    w32(&w, 2); w32(&w, 7); w8(&w, 0); w8(&w, 1); w32(&w, 0); w8(&w, 1); wmsg(&w, 7, 0, "post", 600, 0);
    w32(&w, 1); w32(&w, 2); w8(&w, 0); w8(&w, 0); w32(&w, 0); w8(&w, 1); wmsg(&w, 12, 0, "hi", 5000, 0);
    w8(&w, 1);                                        /* contacts loaded */
    w32(&w, 1);                                       /* one remembered chat: Bob */
    w32(&w, 3); w8(&w, 0); w32(&w, 3);
    wmsg(&w, 3, 0, "m3", 5001, 0); wmsg(&w, 4, 1, "m4", SELF, 1); wmsg(&w, 5, 1, "m5", SELF, 2);
    w32(&w, 1);                                       /* one unsent message */
    w32(&w, 3); w64(&w, 3); w64(&w, 99); w32(&w, 1234); wstr(&w, "unsent");
    memcpy(out, w.b, w.n);
    return w.n;
}

static int store_empty(tgl_chats *t)
{
    tgl_dialog_view d;
    return tgl_chats_dialog_count(t) == 0 && !tgl_chats_dialogs_loaded(t) && tgl_chats_opened(t).type == TGL_PEER_NONE &&
           tgl_chats_contact_count(t) == 0 && tgl_chats_open(t, U(5000)) == TGL_ERR_ARG && !tgl_chats_peer_info(t, U(5000), &d);
}

static void test_snapshot(void)
{
    static uint8_t snap[8192], bad[8192];
    size_t n, i;
    tgl_dialog_view d;
    tgl_user_view u;
    tgl_message_view m;
    tgl_chats *t2;
    uint8_t *x1 = NULL, *x2 = NULL;
    size_t n1 = 0, n2 = 0;
    unsigned crev;
    setup();
    n = build_snap(snap, SELF, 0, 1);
    crev = tgl_chats_cache_rev(g_s);
    CHECK(tgl_chats_import(g_s, snap, n) == TGL_OK);
    CHECK(tgl_chats_cache_rev(g_s) == crev);                      /* loading is not a change worth saving */
    CHECK(tgl_chats_dialog_count(g_s) == 2 && tgl_chats_dialogs_loaded(g_s) && !tgl_chats_dialogs_complete(g_s));
    CHECK(tgl_chats_dialog_at(g_s, 0, &d) && d.peer.type == TGL_PEER_CHANNEL && d.pinned && d.is_broadcast && !d.can_write);
    CHECK(tgl_chats_dialog_at(g_s, 1, &d) && d.peer.id == 5000 && d.unread == 2 && strcmp(d.title, "Ada L") == 0 &&
          strcmp(d.last.text, "hi") == 0 && d.status == TGL_STATUS_OFFLINE && d.was_online == 5555);
    CHECK(tgl_chats_needs_sync(g_s));                               /* everything imported is stale */
    CHECK(tgl_chats_contact_count(g_s) == 1 && tgl_chats_contact_at(g_s, 0, &u) && u.peer.id == 5000 &&
          strcmp(u.first_name, "Ada") == 0 && strcmp(u.phone, "39333111") == 0 && strcmp(u.username, "ada") == 0 && u.is_contact);
    CHECK(tgl_chats_user_find(g_s, 5001, &u) && !u.is_contact && u.status == TGL_STATUS_ONLINE);
    CHECK(tgl_chats_contacts_loaded(g_s));
    CHECK(tgl_chats_import(g_s, snap, n) == TGL_ERR_ARG);           /* not empty any more */
    /* export, import into a second store: identical bytes */
    CHECK(tgl_chats_export(g_s, &x1, &n1) == TGL_OK && n1 > 100 && n1 <= TGL_CACHE_MAX_BYTES);
    t2 = tgl_chats_new(g_c);
    CHECK(t2 && tgl_chats_import(t2, x1, n1) == TGL_OK && tgl_chats_export(t2, &x2, &n2) == TGL_OK);
    CHECK(n1 == n2 && memcmp(x1, x2, n1) == 0);
    tgl_chats_free(t2);
    free(x1); free(x2);
    /* the remembered chat comes back loaded and stale, the unsent message as FAILED, ids stay unique */
    CHECK(tgl_chats_open(g_s, U(5001)) == TGL_OK && tgl_chats_history_loaded(g_s) && !tgl_chats_history_complete(g_s));
    CHECK(tgl_chats_message_count(g_s) == 4);
    CHECK(tgl_chats_message_at(g_s, 0, &m) && m.id == 3 && !m.out && strcmp(m.from_name, "Bob") == 0);
    CHECK(tgl_chats_message_at(g_s, 1, &m) && m.id == 4 && m.out && m.local_id == 1);
    CHECK(tgl_chats_message_at(g_s, 3, &m) && m.send_state == TGL_SEND_FAILED && m.local_id == 3 && strcmp(m.text, "unsent") == 0);
    {
        int64_t id = tgl_chats_send_begin(g_s, "new one");
        CHECK(id > 3);                                              /* above every local id in the file */
    }
    CHECK(tgl_chats_send_perform(g_s, 3) != TGL_OK);               /* offline: fails, stays FAILED */
    CHECK(tgl_chats_message_at(g_s, 3, &m) && m.send_state == TGL_SEND_FAILED);
    teardown();

    /* wrong user / environment / version / magic: error, store stays empty */
    setup();
    n = build_snap(snap, SELF + 1, 0, 1);
    CHECK(tgl_chats_import(g_s, snap, n) != TGL_OK && store_empty(g_s));
    n = build_snap(snap, SELF, 1, 1);
    CHECK(tgl_chats_import(g_s, snap, n) != TGL_OK && store_empty(g_s));
    n = build_snap(snap, SELF, 0, 2);
    CHECK(tgl_chats_import(g_s, snap, n) != TGL_OK && store_empty(g_s));
    n = build_snap(snap, SELF, 0, 1);
    memcpy(bad, snap, n); bad[0] = 'X';
    CHECK(tgl_chats_import(g_s, bad, n) != TGL_OK && store_empty(g_s));
    CHECK(tgl_chats_import(g_s, snap, 0) != TGL_OK && tgl_chats_import(g_s, NULL, 5) == TGL_ERR_ARG && store_empty(g_s));
    /* hostile counts and lengths: rejected before anything is allocated for them */
    memcpy(bad, snap, n);
    bad[28] = bad[29] = bad[30] = bad[31] = 0xff;                   /* np = 4G */
    CHECK(tgl_chats_import(g_s, bad, n) != TGL_OK && store_empty(g_s));
    memcpy(bad, snap, n);
    bad[32 + 1 + 8 + 8 + 4 + 20 + 1 + 4 + 0] = 0xff;                /* first peer's title length: huge */
    bad[32 + 1 + 8 + 8 + 4 + 20 + 1 + 4 + 3] = 0x7f;
    CHECK(tgl_chats_import(g_s, bad, n) != TGL_OK && store_empty(g_s));
    /* trailing garbage */
    memcpy(bad, snap, n); bad[n] = 0;
    CHECK(tgl_chats_import(g_s, bad, n + 1) != TGL_OK && store_empty(g_s));
    /* and a good one still works afterwards */
    CHECK(tgl_chats_import(g_s, snap, n) == TGL_OK);
    teardown();

    /* every truncation fails cleanly */
    setup();
    n = build_snap(snap, SELF, 0, 1);
    for (i = 0; i < n; i++) {
        tgl_chats *t = tgl_chats_new(g_c);
        CHECK(t && tgl_chats_import(t, snap, i) != TGL_OK && store_empty(t));
        tgl_chats_free(t);
    }
    /* random corruption, a few seconds: whatever is accepted must export and import again; the rest leaves the store empty */
    {
        uint64_t x = 88172645463325252ull;
        clock_t t0 = clock();
        unsigned long iters = 0, ok = 0;
        while ((clock() - t0) < 3 * CLOCKS_PER_SEC && iters < 400000) {
            tgl_chats *t = tgl_chats_new(g_c);
            int k, flips = 1 + (int)(x % 3);
            memcpy(bad, snap, n);
            for (k = 0; k < flips; k++) {
                x ^= x << 13; x ^= x >> 7; x ^= x << 17;
                bad[x % n] = (uint8_t)(x >> 33);
            }
            CHECK(t != NULL);
            if (tgl_chats_import(t, bad, n) == TGL_OK) {
                uint8_t *e = NULL;
                size_t en = 0;
                tgl_chats *t3 = tgl_chats_new(g_c);
                ok++;
                CHECK(tgl_chats_export(t, &e, &en) == TGL_OK);
                CHECK(t3 && tgl_chats_import(t3, e, en) == TGL_OK);
                (void)tgl_chats_dialog_count(t); (void)tgl_chats_contact_count(t);
                (void)tgl_chats_open(t, U(5001));
                (void)tgl_chats_message_count(t);
                free(e);
                tgl_chats_free(t3);
            } else {
                CHECK(store_empty(t));
            }
            tgl_chats_free(t);
            iters++;
        }
        printf("snapshot fuzz: %lu mutations, %lu accepted\n", iters, ok);
        CHECK(iters >= 1000);
    }
    teardown();
}



/* ------------------------------------------------------------ snapshot version 8: the archive */

/* bad: 1 archived byte 2, 2 archive-loaded byte 2, 3 unread counter above the cap, 4 negative chat counter. version 7 has neither the
 * archived byte nor the tail (everything is then a main row). Rows: Ada (main), Bob (archived, pinned), Carl (archived, marked). */
static size_t build_snap8(uint8_t *out, unsigned bad, unsigned version)
{
    W w;
    int k;
    memset(&w, 0, sizeof w);
    w.b[0] = 'L'; w.b[1] = 'G'; w.b[2] = 'S'; w.b[3] = '1'; w.n = 4;
    w32(&w, version);
    w8(&w, 0); w8(&w, 0); w8(&w, 0); w8(&w, 0);
    w64(&w, (uint64_t)SELF); w64(&w, 2);
    w32(&w, 4);
    for (k = 0; k < 4; k++) {                         /* peer records of version 2 and later: wpeer + the profile picture */
        static const int64_t ids[4] = { SELF, 5000, 5001, 5002 };
        static const char *names[4] = { "Me", "Ada", "Bob", "Carl" };
        w8(&w, 1); w64(&w, (uint64_t)ids[k]); w64(&w, (uint64_t)(ids[k] * 3)); w32(&w, k ? 3u : 1u | 2u | 8u);
        w32(&w, 0); w32(&w, 0); w32(&w, 0); w32(&w, 0); w32(&w, 0);
        w8(&w, 0); w32(&w, 0);
        w64(&w, 0); w32(&w, 0);
        wstr(&w, names[k]); wstr(&w, names[k]); wstr(&w, ""); wstr(&w, ""); wstr(&w, "");
    }
    w8(&w, 1); w32(&w, 3);
    w32(&w, 1); w32(&w, 2); w8(&w, 0); w8(&w, 0); w32(&w, 0); if (version >= 8) w8(&w, 0); w8(&w, 0);
    w32(&w, 2); w32(&w, 3); w8(&w, 0); w8(&w, 1); w32(&w, 0); if (version >= 8) w8(&w, bad == 1 ? 2u : 1u); w8(&w, 0);
    w32(&w, 3); w32(&w, 0); w8(&w, 1); w8(&w, 0); w32(&w, 0); if (version >= 8) w8(&w, 1); w8(&w, 0);
    if (version >= 8) {
        w8(&w, bad == 2 ? 2u : 1u); w8(&w, 1); w32(&w, bad == 3 ? 100000u : 5u); w32(&w, bad == 4 ? 0xffffffffu : 2u);
    }
    w8(&w, 0);
    w32(&w, 0);
    w32(&w, 0);
    memcpy(out, w.b, w.n);
    return w.n;
}

static void test_snapshot_v8_archive(void)
{
    static uint8_t snap[8192], bad[8192];
    size_t n, i, en = 0, en2 = 0;
    tgl_dialog_view d;
    tgl_archive_info ai;
    tgl_chats *t2;
    uint8_t *e = NULL, *e2 = NULL;
    unsigned b;
    setup();
    n = build_snap8(snap, 0, 9);
    CHECK(tgl_chats_import(g_s, snap, n) == TGL_OK);
    CHECK(tgl_chats_dialog_count(g_s) == 1 && tgl_chats_archive_count(g_s) == 2);
    CHECK(tgl_chats_dialog_at(g_s, 0, &d) && d.peer.id == 5000 && !d.archived);
    CHECK(!tgl_chats_dialog_at(g_s, 1, &d));
    CHECK(tgl_chats_archive_at(g_s, 0, &d) && d.peer.id == 5001 && d.archived && d.pinned);        /* pinned first */
    CHECK(tgl_chats_archive_at(g_s, 1, &d) && d.peer.id == 5002 && d.archived && d.unread_mark);
    CHECK(!tgl_chats_archive_at(g_s, 2, &d));
    CHECK(tgl_chats_dialog_find(g_s, U(5001), &d) && d.archived);
    tgl_chats_archive_info(g_s, &ai);
    CHECK(ai.present && ai.loaded && !ai.complete && ai.unread_messages == 5 && ai.unread_chats == 2);
    CHECK(tgl_chats_needs_sync(g_s));                                  /* both lists are stale after an import */
    tgl_chats_clear(g_s);
    {   /* export / import / export is stable and the archive survives */
        tgl_chats *t3 = tgl_chats_new(g_c);
        CHECK(t3 && tgl_chats_import(t3, snap, n) == TGL_OK && tgl_chats_export(t3, &e, &en) == TGL_OK);
        t2 = tgl_chats_new(g_c);
        CHECK(t2 && tgl_chats_import(t2, e, en) == TGL_OK && tgl_chats_export(t2, &e2, &en2) == TGL_OK);
        CHECK(en == en2 && memcmp(e, e2, en) == 0 && e[4] == 20);
        CHECK(tgl_chats_archive_count(t2) == 2 && tgl_chats_dialog_count(t2) == 1);
        tgl_chats_free(t2); tgl_chats_free(t3);
        free(e); free(e2);
    }
    {   /* a version 8 file may hold main-list pinned chats flagged as archived: its archived rows are dropped, the archive refetched */
        tgl_chats *t = tgl_chats_new(g_c);
        n = build_snap8(bad, 0, 8);
        CHECK(t && tgl_chats_import(t, bad, n) == TGL_OK && tgl_chats_dialog_count(t) == 1 && tgl_chats_archive_count(t) == 0);
        tgl_chats_archive_info(t, &ai);
        CHECK(!ai.loaded);
        tgl_chats_free(t);
    }
    {   /* a version 7 file has no archive: its rows are main rows, the archive is fetched after the first sync */
        tgl_chats *t = tgl_chats_new(g_c);
        n = build_snap8(bad, 0, 7);
        CHECK(t && tgl_chats_import(t, bad, n) == TGL_OK && tgl_chats_dialog_count(t) == 3 && tgl_chats_archive_count(t) == 0);
        tgl_chats_archive_info(t, &ai);
        CHECK(!ai.present && !ai.loaded);
        tgl_chats_free(t);
    }
    n = build_snap8(snap, 0, 9);
    for (i = 0; i < n; i++) {
        tgl_chats *t = tgl_chats_new(g_c);
        CHECK(t && tgl_chats_import(t, snap, i) != TGL_OK && store_empty(t));
        tgl_chats_free(t);
    }
    for (b = 1; b <= 4; b++) {
        n = build_snap8(bad, b, 9);
        t2 = tgl_chats_new(g_c);
        CHECK(t2 && tgl_chats_import(t2, bad, n) != TGL_OK && store_empty(t2));
        tgl_chats_free(t2);
    }
    n = build_snap8(snap, 0, 9);
    {
        uint64_t x = 0x2545F4914F6CDD1Dull;
        unsigned long iters = 0, ok = 0;
        while (iters < 20000) {
            tgl_chats *t = tgl_chats_new(g_c);
            int k, flips = 1 + (int)(x % 3);
            memcpy(bad, snap, n);
            for (k = 0; k < flips; k++) {
                x ^= x << 13; x ^= x >> 7; x ^= x << 17;
                bad[x % n] = (uint8_t)(x >> 33);
            }
            CHECK(t != NULL);
            if (tgl_chats_import(t, bad, n) == TGL_OK) {
                tgl_chats *t3 = tgl_chats_new(g_c);
                uint8_t *ee = NULL;
                size_t een = 0;
                ok++;
                CHECK(tgl_chats_export(t, &ee, &een) == TGL_OK && t3 && tgl_chats_import(t3, ee, een) == TGL_OK);
                CHECK(tgl_chats_dialog_count(t) + tgl_chats_archive_count(t) == tgl_chats_dialog_count(t3) + tgl_chats_archive_count(t3));
                for (i = 0; i < tgl_chats_archive_count(t); i++)
                    CHECK(tgl_chats_archive_at(t, i, &d) && d.archived);
                for (i = 0; i < tgl_chats_dialog_count(t); i++)
                    CHECK(tgl_chats_dialog_at(t, i, &d) && !d.archived);
                tgl_chats_archive_info(t, &ai);
                free(ee);
                tgl_chats_free(t3);
            } else {
                CHECK(store_empty(t));
            }
            tgl_chats_free(t);
            iters++;
        }
        printf("archive snapshot fuzz: %lu mutations, %lu accepted\n", iters, ok);
    }
    teardown();
}

/* ------------------------------------------------------------ snapshot version 19: the comments counter and the thread */
/* One dialog whose message has a counter and one unsent comment. version 18 has neither. bad: 1 counter block too long for the
 * file, 2 nonsense inside it, 3 thread root above INT_MAX. */
static size_t build_snap19(uint8_t *out, unsigned version, unsigned bad)
{
    static W w;
    tgl_replies r;
    uint8_t b[64];
    size_t n, i;
    memset(&w, 0, sizeof w);
    w.b[0] = 'L'; w.b[1] = 'G'; w.b[2] = 'S'; w.b[3] = '1'; w.n = 4;
    w32(&w, version);
    w8(&w, 0); w8(&w, 0); w8(&w, 0); w8(&w, 0);
    w64(&w, (uint64_t)SELF);
    w64(&w, 5);
    w32(&w, 2);
    /* peer records of version 2 and later have the profile picture before the names: built by hand */
    for (i = 0; i < 2; i++) {
        w8(&w, i ? 3u : 1u); w64(&w, i ? 900u : (uint64_t)SELF); w64(&w, 7); w32(&w, i ? 1u | 2u : 1u | 2u | 8u);
        w32(&w, 0); w32(&w, 0); w32(&w, 0); w32(&w, 0); w32(&w, 0); w8(&w, 0); w32(&w, 0);
        w64(&w, 0); w32(&w, 0);
        wstr(&w, i ? "Talk" : "Me"); wstr(&w, ""); wstr(&w, ""); wstr(&w, ""); wstr(&w, "");
    }
    w8(&w, 1); w32(&w, 1);                                       /* one dialog */
    w32(&w, 1); w32(&w, 0); w8(&w, 0); w8(&w, 0); w32(&w, 0); w8(&w, 0); w8(&w, 1);
    w32(&w, 30); w32(&w, 1000); w8(&w, 0); w8(&w, 0); w8(&w, 0); w8(&w, 0);
    w64(&w, 0); w64(&w, 0);
    wstr(&w, "root"); wstr(&w, ""); wstr(&w, "");
    w8(&w, 0);                                                   /* no photo */
    w32(&w, 0); w8(&w, 0); w8(&w, 0); w64(&w, 0); wstr(&w, "");
    w8(&w, 0);
    w32(&w, 0); w32(&w, 0); w8(&w, 0); w64(&w, 0);
    w32(&w, 0); w32(&w, 0); w32(&w, 0); w32(&w, 0);              /* text format, reactions, buttons, poll */
    if (version >= 19) {
        memset(&r, 0, sizeof r);
        r.count = 6; r.max_id = 40; r.read_max = 35;
        n = tgl_replies_pack(&r, b);
        if (bad == 2)
            b[0] = 9;
        w32(&w, bad == 1 ? 0x7fffffffu : (uint32_t)n);
        for (i = 0; i < n; i++)
            w8(&w, b[i]);
    }
    w8(&w, 0); w8(&w, 0); w32(&w, 0); w32(&w, 0);                /* archive */
    w8(&w, 0);
    w32(&w, 0);                                                  /* no remembered chat */
    w32(&w, 1);                                                  /* one unsent comment */
    w32(&w, 1); w64(&w, 3); w64(&w, 99); w32(&w, 1234); wstr(&w, "unsent");
    w8(&w, 0); w32(&w, 0); w32(&w, 0);
    if (version >= 19)
        w32(&w, bad == 3 ? 0x80000000u : 30u);
    if (version >= 20)
        w32(&w, bad == 4 ? 0x7fffffffu : 0u);                    /* view once, which no text message can have */
    w32(&w, 0);                                                  /* no drafts */
    memcpy(out, w.b, w.n);
    return w.n;
}

static void test_snapshot_v19_threads(void)
{
    static uint8_t snap[8192];
    size_t n, i, en = 0;
    uint8_t *e = NULL;
    unsigned v, b, round, seed = 7;
    tgl_thread_info in;
    tgl_peer talk = { TGL_PEER_CHANNEL, 900 };
    setup();
    for (v = 18; v <= 20; v++) {
        tgl_chats *t = tgl_chats_new(g_c), *t2 = tgl_chats_new(g_c);
        n = build_snap19(snap, v, 0);
        CHECK(t && t2 && tgl_chats_import(t, snap, n) == TGL_OK);
        CHECK(tgl_chats_thread_info(t, talk, 30, &in) == (v >= 19));
        CHECK(v < 19 || (in.count == 6 && in.unread == 1 && !in.comments));
        CHECK(tgl_chats_export(t, &e, &en) == TGL_OK && e[4] == 20 && tgl_chats_import(t2, e, en) == TGL_OK);
        CHECK(tgl_chats_thread_info(t2, talk, 30, &in) == (v >= 19));
        free(e);
        /* the unsent comment belongs to its thread: the group itself does not list it (version 18 knew no threads) */
        CHECK(tgl_chats_open(t2, talk) == TGL_OK && tgl_chats_message_count(t2) == (v >= 19 ? 0u : 1u));
        tgl_chats_free(t);
        tgl_chats_free(t2);
        for (i = 0; i < n; i++) {
            tgl_chats *c = tgl_chats_new(g_c);
            CHECK(c && tgl_chats_import(c, snap, i) != TGL_OK && store_empty(c));
            tgl_chats_free(c);
        }
    }
    for (b = 1; b <= 4; b++) {
        tgl_chats *c = tgl_chats_new(g_c);
        n = build_snap19(snap, b == 4 ? 20 : 19, b);
        CHECK(c && tgl_chats_import(c, snap, n) != TGL_OK && store_empty(c));
        tgl_chats_free(c);
    }
    n = build_snap19(snap, 19, 0);
    for (round = 0; round < 2000; round++) {
        static uint8_t m[8192];
        tgl_chats *c = tgl_chats_new(g_c);
        memcpy(m, snap, n);
        for (i = 0; i < 3; i++) {
            seed = seed * 1103515245u + 12345u;
            m[(seed >> 8) % n] = (uint8_t)seed;
        }
        CHECK(c != NULL);
        if (tgl_chats_import(c, m, n) != TGL_OK)
            CHECK(store_empty(c));
        tgl_chats_free(c);
    }
    teardown();
}

/* ------------------------------------------------------------ photos in snapshots (version 2) */
static void wmsg2(W *w, int id, int out, const char *text, int64_t from, int photo)
{
    w32(w, (uint32_t)id); w32(w, 1000u + (unsigned)id); w8(w, 0); w8(w, (unsigned)out); w8(w, photo ? 1 : 0); w8(w, 0);
    w64(w, (uint64_t)from); w64(w, 0);
    wstr(w, text); wstr(w, ""); wstr(w, "");
    w8(w, photo ? 1 : 0);
    if (photo) {
        int i;
        w64(w, 777); w64(w, 888); w32(w, 4);
        w8(w, 2);
        for (i = 0; i < 2; i++) {
            w8(w, i ? 'x' : 'm'); w8(w, 0); w8(w, 0); w8(w, 0);
            w32(w, i ? 320u : 90u); w32(w, i ? 213u : 60u); w32(w, i ? 20000u : 3000u);
        }
        w8(w, 24);
        for (i = 0; i < 24; i++) w8(w, (unsigned)(i + 1));
        w32(w, 8); w8(w, 1); w8(w, 16); w8(w, 24); for (i = 0; i < 5; i++) w8(w, 0x40 + (unsigned)i);
    }
}

static size_t build_snap2(uint8_t *out)
{
    W w;
    memset(&w, 0, sizeof w);
    w.b[0] = 'L'; w.b[1] = 'G'; w.b[2] = 'S'; w.b[3] = '1'; w.n = 4;
    w32(&w, 2);
    w8(&w, 0); w8(&w, 0); w8(&w, 0); w8(&w, 0);
    w64(&w, (uint64_t)SELF); w64(&w, 2);
    w32(&w, 2);
    {   /* peers carry the profile picture (photo id, dc) after the presence */
        int k;
        for (k = 0; k < 2; k++) {
            w8(&w, 1); w64(&w, (uint64_t)(k ? 5001 : SELF)); w64(&w, (uint64_t)((k ? 5001 : SELF) * 3));
            w32(&w, k ? 3u : 1u | 2u | 8u);
            w32(&w, 0); w32(&w, 0); w32(&w, 0); w32(&w, 0); w32(&w, 0);
            w8(&w, 0); w32(&w, 0);
            w64(&w, k ? 4242 : 0); w32(&w, k ? 5u : 0u);
            wstr(&w, k ? "Bob" : "Me"); wstr(&w, k ? "Bob" : "Me"); wstr(&w, ""); wstr(&w, ""); wstr(&w, "");
        }
    }
    w8(&w, 1); w32(&w, 0);                            /* dialogs loaded, no rows */
    w8(&w, 0);                                        /* contacts */
    w32(&w, 1);                                       /* one remembered chat: Bob */
    w32(&w, 1); w8(&w, 0); w32(&w, 2);
    wmsg2(&w, 3, 0, "plain", 5001, 0);
    wmsg2(&w, 4, 0, "a caption", 5001, 1);
    w32(&w, 0);                                       /* nothing unsent */
    memcpy(out, w.b, w.n);
    return w.n;
}

static void test_photo_snapshot(void)
{
    static uint8_t snap[8192], bad[8192];
    size_t n, i, en = 0, en2 = 0;
    tgl_message_view m;
    tgl_dialog_view d;
    tgl_media_ref ref;
    tgl_chats *t2;
    uint8_t *e = NULL, *e2 = NULL, *j = NULL;
    size_t jn = 0;
    int w = 0, h = 0;
    setup();
    n = build_snap2(snap);
    CHECK(tgl_chats_import(g_s, snap, n) == TGL_OK);
    CHECK(tgl_chats_open(g_s, U(5001)) == TGL_OK && tgl_chats_message_count(g_s) == 2);
    CHECK(tgl_chats_message_at(g_s, 0, &m) && !m.has_photo && m.photo_id == 0 && m.photo_thumb == NULL);
    CHECK(tgl_chats_message_at(g_s, 1, &m) && m.kind == TGL_MSG_PHOTO && m.has_photo && m.photo_id == 777 &&
          m.photo_w == 320 && m.photo_h == 213 && m.photo_thumb_len == 8 && strcmp(m.text, "a caption") == 0);
    CHECK(tgl_photo_thumb_jpeg(&m, &j, &jn) == TGL_OK && jn == 623 + 5 + 2 && j[164] == 16 && j[166] == 24);
    free(j);
    CHECK(tgl_chats_message_photo(g_s, 1, 80, 50, &ref, &w, &h) == TGL_OK && w == 90 && h == 60 &&
          ref.kind == TGL_MREF_PHOTO && ref.id == 777 && ref.access_hash == 888 && ref.dc_id == 4 && ref.file_ref_len == 24 &&
          ref.file_ref[0] == 1 && ref.file_ref[23] == 24 && strcmp(ref.thumb_type, "m") == 0 && ref.size_hint == 3000 &&
          ref.msg_id == 4 && ref.msg_peer_id == 5001);
    CHECK(tgl_chats_message_photo(g_s, 1, 300, 200, &ref, &w, &h) == TGL_OK && strcmp(ref.thumb_type, "x") == 0 && w == 320);
    CHECK(tgl_chats_message_photo(g_s, 0, 300, 200, &ref, &w, &h) == TGL_ERR_ARG);        /* not a photo */
    CHECK(tgl_chats_message_photo(g_s, 9, 300, 200, &ref, &w, &h) == TGL_ERR_ARG);        /* no such message */
    CHECK(tgl_chats_message_photo(g_s, 1, 300, 200, NULL, &w, &h) == TGL_ERR_ARG);
    CHECK(tgl_chats_peer_info(g_s, U(5001), &d) && d.photo_id == 4242);
    CHECK(tgl_chats_avatar_ref(g_s, U(5001), 1, &ref) == TGL_OK && ref.kind == TGL_MREF_AVATAR && ref.id == 4242 &&
          ref.dc_id == 5 && ref.big == 1 && ref.peer_type == TGL_PEER_USER && ref.peer_id == 5001 && ref.peer_hash == 15003);
    CHECK(tgl_chats_avatar_ref(g_s, U(SELF), 0, &ref) == TGL_ERR_ARG);                   /* no picture */
    CHECK(tgl_chats_avatar_ref(g_s, U(999), 0, &ref) == TGL_ERR_ARG);                    /* unknown peer */
    /* the snapshot written by the store reads back identically */
    CHECK(tgl_chats_export(g_s, &e, &en) == TGL_OK);
    t2 = tgl_chats_new(g_c);
    CHECK(t2 && tgl_chats_import(t2, e, en) == TGL_OK && tgl_chats_export(t2, &e2, &en2) == TGL_OK);
    CHECK(en == en2 && memcmp(e, e2, en) == 0);
    CHECK(tgl_chats_open(t2, U(5001)) == TGL_OK && tgl_chats_message_photo(t2, 1, 300, 200, &ref, &w, &h) == TGL_OK && w == 320);
    tgl_chats_free(t2);
    free(e); free(e2);
    /* strictness: truncations, then random corruption of a snapshot with photos */
    for (i = 0; i < n; i++) {
        tgl_chats *t = tgl_chats_new(g_c);
        CHECK(t && tgl_chats_import(t, snap, i) != TGL_OK && store_empty(t));
        tgl_chats_free(t);
    }
    {
        uint64_t x = 1234567890123456789ull;
        clock_t t0 = clock();
        unsigned long iters = 0, ok = 0;
        while ((clock() - t0) < 2 * CLOCKS_PER_SEC && iters < 200000) {
            tgl_chats *t = tgl_chats_new(g_c);
            int k, flips = 1 + (int)(x % 3);
            memcpy(bad, snap, n);
            for (k = 0; k < flips; k++) {
                x ^= x << 13; x ^= x >> 7; x ^= x << 17;
                bad[x % n] = (uint8_t)(x >> 33);
            }
            CHECK(t != NULL);
            if (tgl_chats_import(t, bad, n) == TGL_OK) {
                tgl_chats *t3 = tgl_chats_new(g_c);
                uint8_t *ee = NULL;
                size_t een = 0;
                ok++;
                CHECK(tgl_chats_export(t, &ee, &een) == TGL_OK);
                CHECK(t3 && tgl_chats_import(t3, ee, een) == TGL_OK);
                (void)tgl_chats_open(t, U(5001));
                for (i = 0; i < tgl_chats_message_count(t); i++)
                    if (tgl_chats_message_at(t, i, &m) && m.has_photo) {
                        CHECK(m.photo_id != 0 && m.photo_w >= 0 && m.photo_h >= 0);
                        (void)tgl_chats_message_photo(t, i, 100, 100, &ref, NULL, NULL);
                        if (tgl_photo_thumb_jpeg(&m, &j, &jn) == TGL_OK)
                            free(j);
                    }
                free(ee);
                tgl_chats_free(t3);
            } else {
                CHECK(store_empty(t));
            }
            tgl_chats_free(t);
            iters++;
        }
        printf("photo snapshot fuzz: %lu mutations, %lu accepted\n", iters, ok);
        CHECK(iters >= 1000);
    }
    teardown();
}


/* ------------------------------------------------------------ snapshot version 3: edit date, forward origin, flags */
static void wmsg3(W *w, int id, int out, const char *text, int64_t from, unsigned edited, unsigned edate, unsigned flags,
                  unsigned ftype, uint64_t fid, const char *fname)
{
    w32(w, (uint32_t)id); w32(w, 1000u + (unsigned)id); w8(w, edited); w8(w, (unsigned)out); w8(w, 0); w8(w, 0);
    w64(w, (uint64_t)from); w64(w, 0);
    wstr(w, text); wstr(w, ""); wstr(w, "");
    w8(w, 0);                                         /* no photo */
    w32(w, edate); w8(w, flags); w8(w, ftype); w64(w, fid); wstr(w, fname);
}

static size_t build_snap3(uint8_t *out, unsigned ver, unsigned bad_flags, unsigned bad_ftype)
{
    W w;
    int k;
    memset(&w, 0, sizeof w);
    w.b[0] = 'L'; w.b[1] = 'G'; w.b[2] = 'S'; w.b[3] = '1'; w.n = 4;
    w32(&w, ver);
    w8(&w, 0); w8(&w, 0); w8(&w, 0); w8(&w, 0);
    w64(&w, (uint64_t)SELF); w64(&w, 2);
    w32(&w, 2);
    for (k = 0; k < 2; k++) {
        w8(&w, 1); w64(&w, (uint64_t)(k ? 5001 : SELF)); w64(&w, (uint64_t)((k ? 5001 : SELF) * 3));
        w32(&w, k ? 3u : 1u | 2u | 8u);
        w32(&w, 0); w32(&w, 0); w32(&w, 0); w32(&w, 0); w32(&w, 0);
        w8(&w, 0); w32(&w, 0);
        w64(&w, 0); w32(&w, 0);
        wstr(&w, k ? "Bob" : "Me"); wstr(&w, k ? "Bob" : "Me"); wstr(&w, ""); wstr(&w, ""); wstr(&w, "");
    }
    w8(&w, 1); w32(&w, 0);
    w8(&w, 0);
    w32(&w, 1);
    w32(&w, 1); w8(&w, 0); w32(&w, 5);
    wmsg3(&w, 3, 1, "edited", SELF, 1, 1500, 4, 0, 0, "");                   /* edited, had formatting */
    wmsg3(&w, 4, 1, "quiet", SELF, 0, 1600, 1, 0, 0, "");                    /* edit_hide: no label */
    wmsg3(&w, 5, 0, "fwd", 5001, 0, 0, bad_flags ? bad_flags : 8u, bad_ftype ? bad_ftype : 1u, 5001, "");
    wmsg3(&w, 6, 0, "hidden", 5001, 0, 0, 8u | 2u, 0, 0, "Someone Hidden");
    wmsg3(&w, 7, 0, "locked", 5001, 0, 0, 2, 0, 0, "");
    w32(&w, 0);
    memcpy(out, w.b, w.n);
    return w.n;
}

static void test_snapshot_v3(void)
{
    static uint8_t snap[8192], bad[8192];
    size_t n, i, en = 0, en2 = 0;
    tgl_message_view m;
    tgl_chats *t2;
    uint8_t *e = NULL, *e2 = NULL;
    setup();
    n = build_snap3(snap, 3, 0, 0);
    CHECK(tgl_chats_import(g_s, snap, n) == TGL_OK);
    CHECK(tgl_chats_open(g_s, U(5001)) == TGL_OK && tgl_chats_message_count(g_s) == 5);
    CHECK(tgl_chats_message_at(g_s, 0, &m) && m.edited && m.edit_date == 1500 && m.has_entities && !m.forwarded);
    CHECK(tgl_chats_message_at(g_s, 1, &m) && !m.edited && m.edit_date == 1600 && !m.has_entities);
    CHECK(tgl_chats_message_at(g_s, 2, &m) && m.forwarded && strcmp(m.fwd_name, "Bob") == 0 && m.rights.can_forward);
    CHECK(tgl_chats_message_at(g_s, 3, &m) && m.forwarded && strcmp(m.fwd_name, "Someone Hidden") == 0 &&
          !m.rights.can_forward && !m.rights.can_copy);
    CHECK(tgl_chats_message_at(g_s, 4, &m) && !m.forwarded && !m.rights.can_forward && !m.rights.can_copy);
    /* a forwarded message of ours is never editable; ids that do not exist have no rights */
    {
        tgl_msg_rights r;
        memset(&r, 1, sizeof r);
        CHECK(tgl_chats_message_rights(g_s, U(5001), 999, &r) == 0 && !r.can_edit && !r.can_delete_me);
        CHECK(tgl_chats_message_rights(g_s, U(5001), 5, &r) == 1 && r.can_delete_me && !r.can_edit);
        /* a store without server limits (never connected) applies the defaults: 48 h edit window, so the 1970 message is out */
        CHECK(tgl_chats_message_rights(g_s, U(5001), 3, &r) == 1 && !r.can_edit);
    }
    /* offline: edit, delete and forward fail at once and change nothing */
    CHECK(tgl_chats_edit_message(g_s, U(5001), 3, "x") != TGL_OK);
    {
        int ids[1] = {5};
        CHECK(tgl_chats_delete_messages(g_s, U(5001), ids, 1, 0) != TGL_OK);
        CHECK(tgl_chats_forward_messages(g_s, U(5001), ids, 1, U(SELF)) != TGL_OK);
        CHECK(tgl_chats_message_count(g_s) == 5);
    }
    /* the snapshot written by the store reads back identically, and is version 5 */
    CHECK(tgl_chats_export(g_s, &e, &en) == TGL_OK && e[4] == 20);
    t2 = tgl_chats_new(g_c);
    CHECK(t2 && tgl_chats_import(t2, e, en) == TGL_OK && tgl_chats_export(t2, &e2, &en2) == TGL_OK);
    CHECK(en == en2 && memcmp(e, e2, en) == 0);
    tgl_chats_free(t2);
    free(e); free(e2);
    /* hostile input: forward flag without origin, origin without flag, unknown flag bits, hidden edit on an edited message */
    {
        tgl_chats *t;
        n = build_snap3(bad, 3, 1, 0);          /* flags 1 = edit_hide on a message whose forward id is set */
        t = tgl_chats_new(g_c);
        CHECK(t && tgl_chats_import(t, bad, n) != TGL_OK && store_empty(t));
        tgl_chats_free(t);
        n = build_snap3(bad, 3, 16, 0);         /* bit outside the defined ones */
        t = tgl_chats_new(g_c);
        CHECK(t && tgl_chats_import(t, bad, n) != TGL_OK && store_empty(t));
        tgl_chats_free(t);
        n = build_snap3(bad, 3, 0, 9);          /* origin type out of range */
        t = tgl_chats_new(g_c);
        CHECK(t && tgl_chats_import(t, bad, n) != TGL_OK && store_empty(t));
        tgl_chats_free(t);
        n = build_snap3(bad, 4, 0, 0);          /* from the future */
        t = tgl_chats_new(g_c);
        CHECK(t && tgl_chats_import(t, bad, n) != TGL_OK && store_empty(t));
        tgl_chats_free(t);
    }
    /* truncations and random corruption: either rejected with an empty store or a stable round trip */
    n = build_snap3(snap, 3, 0, 0);
    for (i = 0; i < n; i++) {
        tgl_chats *t = tgl_chats_new(g_c);
        CHECK(t && tgl_chats_import(t, snap, i) != TGL_OK && store_empty(t));
        tgl_chats_free(t);
    }
    {
        uint64_t x = 88172645463325252ull;
        unsigned long it;
        for (it = 0; it < 20000; it++) {
            tgl_chats *t = tgl_chats_new(g_c);
            int k, flips = 1 + (int)(x % 3);
            memcpy(bad, snap, n);
            for (k = 0; k < flips; k++) {
                x ^= x << 13; x ^= x >> 7; x ^= x << 17;
                bad[x % n] = (uint8_t)(x >> 33);
            }
            CHECK(t != NULL);
            if (tgl_chats_import(t, bad, n) == TGL_OK) {
                tgl_chats *t3 = tgl_chats_new(g_c);
                uint8_t *ee = NULL, *e3 = NULL;
                size_t een = 0, e3n = 0;
                CHECK(tgl_chats_export(t, &ee, &een) == TGL_OK && t3 && tgl_chats_import(t3, ee, een) == TGL_OK);
                CHECK(tgl_chats_export(t3, &e3, &e3n) == TGL_OK && een == e3n && memcmp(ee, e3, een) == 0);
                (void)tgl_chats_open(t, U(5001));
                for (i = 0; i < tgl_chats_message_count(t); i++)
                    CHECK(tgl_chats_message_at(t, i, &m) && (!m.forwarded || m.fwd_name != NULL));
                free(ee); free(e3);
                tgl_chats_free(t3);
            } else {
                CHECK(store_empty(t));
            }
            tgl_chats_free(t);
        }
    }
    teardown();
}

/* ------------------------------------------------------------ snapshot version 4: voice messages */
static size_t make_ogg(uint8_t *out, size_t cap, int ms)
{
    tgl_voice_enc *e = tgl_voice_enc_new(0, 0);
    int16_t pcm[1600];
    uint8_t *f = NULL;
    size_t fl = 0, i, k;
    tgl_voice_info info;
    CHECK(e != NULL);
    for (k = 0; k < (size_t)ms * 16 / 1600; k++) {
        for (i = 0; i < 1600; i++) pcm[i] = (int16_t)(((i * 37 + k * 11) % 200) * 80 - 8000);
        CHECK(tgl_voice_enc_feed(e, pcm, 1600) == TGL_OK);
    }
    CHECK(tgl_voice_enc_finish(e, &info) == TGL_OK && tgl_voice_enc_take(e, &f, &fl) == TGL_OK);
    CHECK(fl <= cap);
    memcpy(out, f, fl);
    free(f);
    tgl_voice_enc_free(e);
    return fl;
}

static void wvoice(W *w, int id, unsigned unread, int with_doc, unsigned kind)
{
    int i;
    w32(w, (uint32_t)id); w32(w, 1000u + (unsigned)id); w8(w, 0); w8(w, 0); w8(w, kind); w8(w, 0);          /* incoming voice */
    w64(w, 5001); w64(w, 0);
    wstr(w, ""); wstr(w, ""); wstr(w, "");
    w8(w, 0);                                         /* no photo */
    w32(w, 0); w8(w, 0); w8(w, 0); w64(w, 0); wstr(w, "");     /* version 3 part */
    w8(w, (unread ? 1u : 0) | (with_doc ? 2u : 0));   /* version 4: listened flag, document */
    if (with_doc) {
        w64(w, 9001); w64(w, 9002); w32(w, 4); w32(w, 4321); w32(w, 7);
        w8(w, 24); for (i = 0; i < 24; i++) w8(w, (unsigned)(i + 1));
        w8(w, 63); for (i = 0; i < 63; i++) w8(w, (unsigned)(i * 5));
    }
}

static size_t build_snap4(uint8_t *out, int pending, const uint8_t *ogg, size_t ogg_n, unsigned bad)
{
    W w;
    int k;
    memset(&w, 0, sizeof w);
    w.b[0] = 'L'; w.b[1] = 'G'; w.b[2] = 'S'; w.b[3] = '1'; w.n = 4;
    w32(&w, 4);
    w8(&w, 0); w8(&w, 0); w8(&w, 0); w8(&w, 0);
    w64(&w, (uint64_t)SELF); w64(&w, 5);
    w32(&w, 2);
    for (k = 0; k < 2; k++) {
        w8(&w, 1); w64(&w, (uint64_t)(k ? 5001 : SELF)); w64(&w, (uint64_t)((k ? 5001 : SELF) * 3));
        w32(&w, k ? 3u : 1u | 2u | 8u);
        w32(&w, 0); w32(&w, 0); w32(&w, 0); w32(&w, 0); w32(&w, 0);
        w8(&w, 0); w32(&w, 0);
        w64(&w, 0); w32(&w, 0);
        wstr(&w, k ? "Bob" : "Me"); wstr(&w, k ? "Bob" : "Me"); wstr(&w, ""); wstr(&w, ""); wstr(&w, "");
    }
    w8(&w, 1); w32(&w, 0);
    w8(&w, 0);
    w32(&w, 1);
    w32(&w, 1); w8(&w, 0); w32(&w, 2);
    wvoice(&w, 3, 1, 1, TGL_MSG_VOICE);
    wvoice(&w, 4, 0, bad == 1 ? 1 : 0, bad == 1 ? TGL_MSG_TEXT : TGL_MSG_VOICE);   /* bad 1: a document on a text message */
    if (pending) {
        w32(&w, 1);
        w32(&w, 1); w64(&w, 3); w64(&w, 0x1234567890abcdefull); w32(&w, 1700000000u);
        wstr(&w, "");
        w8(&w, bad == 2 ? 7 : 1);                    /* kind: voice */
        w32(&w, 1234);
        for (k = 0; k < 63; k++) w8(&w, (unsigned)(k & 31));
        w32(&w, (uint32_t)ogg_n);
        for (k = 0; k < (int)ogg_n; k++) w8(&w, ogg[k]);
    } else {
        w32(&w, 0);
    }
    memcpy(out, w.b, w.n);
    return w.n;
}

/* ------------------------------------------------------------ snapshot version 6: videos and round videos */

/* bad: 1 doc without the video bit, 2 video bit on a text message, 3 thumbnail type with a bad character, 4 stripped thumbnail not
 * starting with 1, 5 thumbnail size without a type, 6 absurd picture size, 7 mime class 9 */
static void wvideo(W *w, int id, unsigned kind, int with_doc, unsigned bad)
{
    int i;
    w32(w, (uint32_t)id); w32(w, 1000u + (unsigned)id); w8(w, 0); w8(w, 0); w8(w, bad == 2 ? TGL_MSG_TEXT : kind); w8(w, 0);
    w64(w, 5001); w64(w, 0);
    wstr(w, ""); wstr(w, ""); wstr(w, "");
    w8(w, 0);
    w32(w, 0); w8(w, 0); w8(w, 0); w64(w, 0); wstr(w, "");
    w8(w, (with_doc ? 2u : 0) | (with_doc && bad != 1 ? 4u : 0));
    if (with_doc) {
        w64(w, 7001); w64(w, 7002); w32(w, 2); w32(w, 654321); w32(w, 12);
        w8(w, 16); for (i = 0; i < 16; i++) w8(w, (unsigned)(i + 7));
        w8(w, 0);                                        /* no waveform */
        if (bad == 1) return;
        w32(w, bad == 6 ? 70000u : 640); w32(w, 480);
        w8(w, 1); w8(w, bad == 7 ? 9u : 1u);
        if (kind == TGL_MSG_ROUND_VIDEO && bad == 0) {   /* round: no downloadable thumbnail, only the stripped one */
            w8(w, 0); w32(w, 0); w32(w, 0); w32(w, 0);
        } else {
            w8(w, 1); w8(w, bad == 3 ? 0x07u : 'm');
            w32(w, bad == 5 ? 0u : 320); w32(w, 240); w32(w, 9000);
        }
        w32(w, 6); w8(w, bad == 4 ? 2u : 1u); for (i = 1; i < 6; i++) w8(w, (unsigned)(i * 3));
    }
}

static size_t build_snap6(uint8_t *out, unsigned bad)
{
    W w;
    int k;
    memset(&w, 0, sizeof w);
    w.b[0] = 'L'; w.b[1] = 'G'; w.b[2] = 'S'; w.b[3] = '1'; w.n = 4;
    w32(&w, 6);
    w8(&w, 0); w8(&w, 0); w8(&w, 0); w8(&w, 0);
    w64(&w, (uint64_t)SELF); w64(&w, 5);
    w32(&w, 2);
    for (k = 0; k < 2; k++) {
        w8(&w, 1); w64(&w, (uint64_t)(k ? 5001 : SELF)); w64(&w, (uint64_t)((k ? 5001 : SELF) * 3));
        w32(&w, k ? 3u : 1u | 2u | 8u);
        w32(&w, 0); w32(&w, 0); w32(&w, 0); w32(&w, 0); w32(&w, 0);
        w8(&w, 0); w32(&w, 0);
        w64(&w, 0); w32(&w, 0);
        wstr(&w, k ? "Bob" : "Me"); wstr(&w, k ? "Bob" : "Me"); wstr(&w, ""); wstr(&w, ""); wstr(&w, "");
    }
    w8(&w, 1); w32(&w, 0);
    w8(&w, 0);
    w32(&w, 1);
    w32(&w, 1); w8(&w, 0); w32(&w, 3);
    wvideo(&w, 3, TGL_MSG_VIDEO, 1, bad);
    wvideo(&w, 4, TGL_MSG_ROUND_VIDEO, 1, bad == 0 ? 0 : 99);
    wvideo(&w, 5, TGL_MSG_VIDEO, 0, 0);                  /* label only: no document */
    w32(&w, 0);
    memcpy(out, w.b, w.n);
    return w.n;
}

static void test_snapshot_v6_video(void)
{
    static uint8_t snap[8192], bad[8192];
    size_t n, i, en = 0, en2 = 0;
    tgl_message_view m;
    tgl_media_ref ref;
    tgl_chats *t2;
    uint8_t *e = NULL, *e2 = NULL, *jp = NULL;
    size_t jn = 0;
    unsigned b;
    setup();
    n = build_snap6(snap, 0);
    CHECK(tgl_chats_import(g_s, snap, n) == TGL_OK);
    CHECK(tgl_chats_open(g_s, U(5001)) == TGL_OK && tgl_chats_message_count(g_s) == 3);
    CHECK(tgl_chats_message_at(g_s, 0, &m) && m.kind == TGL_MSG_VIDEO && m.has_video && !m.has_voice && m.video_duration == 12 &&
          m.video_size == 654321 && m.video_w == 640 && m.video_h == 480 && m.video_mime == 1 && m.video_streaming == 1 &&
          m.video_thumb_dl == 1 && m.video_thumb_w == 320 && m.video_thumb_h == 240 && m.video_thumb_len == 6);
    CHECK(tgl_chats_message_video(g_s, 0, &ref) == TGL_OK && ref.kind == TGL_MREF_VIDEO && !ref.round && ref.id == 7001 &&
          ref.access_hash == 7002 && ref.dc_id == 2 && ref.file_ref_len == 16 && ref.size_hint == 654321 && ref.msg_id == 3);
    CHECK(tgl_chats_message_video_thumb(g_s, 0, &ref) == TGL_OK && ref.kind == TGL_MREF_VIDEO_THUMB && strcmp(ref.thumb_type, "m") == 0 &&
          ref.size_hint == 9000);
    CHECK(tgl_video_thumb_jpeg(&m, &jp, &jn) == TGL_OK && jn > 100 && jp[0] == 0xff && jp[1] == 0xd8);
    free(jp);
    CHECK(tgl_chats_message_at(g_s, 1, &m) && m.kind == TGL_MSG_ROUND_VIDEO && m.has_video && !m.video_thumb_dl && m.video_thumb_len == 6);
    CHECK(tgl_chats_message_video(g_s, 1, &ref) == TGL_OK && ref.round == 1);
    CHECK(tgl_chats_message_video_thumb(g_s, 1, &ref) == TGL_ERR_ARG && ref.kind == 0);
    CHECK(tgl_chats_message_at(g_s, 2, &m) && m.kind == TGL_MSG_VIDEO && !m.has_video);
    CHECK(tgl_chats_message_video(g_s, 2, &ref) == TGL_ERR_ARG && tgl_chats_message_video(g_s, 9, &ref) == TGL_ERR_ARG);
    CHECK(tgl_chats_message_voice(g_s, 0, &ref) == TGL_ERR_ARG);
    tgl_chats_clear(g_s);
    {   /* export / import / export is stable and keeps the video fields */
        tgl_chats *t3 = tgl_chats_new(g_c);
        CHECK(t3 && tgl_chats_import(t3, snap, n) == TGL_OK && tgl_chats_export(t3, &e, &en) == TGL_OK);
        t2 = tgl_chats_new(g_c);
        CHECK(t2 && tgl_chats_import(t2, e, en) == TGL_OK && tgl_chats_export(t2, &e2, &en2) == TGL_OK);
        CHECK(en == en2 && memcmp(e, e2, en) == 0 && e[4] == 20);
        CHECK(tgl_chats_open(t2, U(5001)) == TGL_OK && tgl_chats_message_at(t2, 0, &m) && m.has_video && m.video_w == 640);
        tgl_chats_free(t2); tgl_chats_free(t3);
        free(e); free(e2);
    }
    for (i = 0; i < n; i++) {                            /* every truncation is refused and leaves nothing behind */
        tgl_chats *t = tgl_chats_new(g_c);
        CHECK(t && tgl_chats_import(t, snap, i) != TGL_OK && store_empty(t));
        tgl_chats_free(t);
    }
    for (b = 1; b <= 7; b++) {
        n = build_snap6(bad, b);
        t2 = tgl_chats_new(g_c);
        CHECK(t2 && tgl_chats_import(t2, bad, n) != TGL_OK && store_empty(t2));
        tgl_chats_free(t2);
    }
    n = build_snap6(snap, 0);
    {
        uint64_t x = 0x2545F4914F6CDD1Dull;
        unsigned long iters = 0, ok = 0;
        while (iters < 20000) {
            tgl_chats *t = tgl_chats_new(g_c);
            int k, flips = 1 + (int)(x % 3);
            memcpy(bad, snap, n);
            for (k = 0; k < flips; k++) {
                x ^= x << 13; x ^= x >> 7; x ^= x << 17;
                bad[x % n] = (uint8_t)(x >> 33);
            }
            CHECK(t != NULL);
            if (tgl_chats_import(t, bad, n) == TGL_OK) {
                tgl_chats *t3 = tgl_chats_new(g_c);
                uint8_t *ee = NULL;
                size_t een = 0;
                ok++;
                CHECK(tgl_chats_export(t, &ee, &een) == TGL_OK && t3 && tgl_chats_import(t3, ee, een) == TGL_OK);
                (void)tgl_chats_open(t, U(5001));
                for (i = 0; i < tgl_chats_message_count(t); i++)
                    if (tgl_chats_message_at(t, i, &m) && m.has_video) {
                        (void)tgl_chats_message_video(t, i, &ref);
                        (void)tgl_chats_message_video_thumb(t, i, &ref);
                    }
                free(ee);
                tgl_chats_free(t3);
            } else {
                CHECK(store_empty(t));
            }
            tgl_chats_free(t);
            iters++;
        }
        printf("video snapshot fuzz: %lu mutations, %lu accepted\n", iters, ok);
    }
    teardown();
}

/* ------------------------------------------------------------ snapshot version 11: photos sent as files, alternative videos */

/* bad: 1 image bit on a text message, 2 image kind 0, 3 image kind 9, 4 image bit without the video-fields bit, 5 alternative on an
 * image, 6 alternative with id 0, 7 alternative reference too long, 8 alternative with absurd width */
static void w11(W *w, int id, unsigned kind, unsigned bad)
{
    int i, video = kind == TGL_MSG_VIDEO, image = kind == TGL_MSG_FILE;
    unsigned fl = 2u | 4u | (image ? 16u : 0) | (video ? 32u : 0);
    if (image && bad == 4) fl &= ~4u;
    if (image && bad == 5) fl |= 32u;
    w32(w, (uint32_t)id); w32(w, 1000u + (unsigned)id); w8(w, 0); w8(w, 0); w8(w, image && bad == 1 ? TGL_MSG_TEXT : kind); w8(w, 0);
    w64(w, 5001); w64(w, 0);
    wstr(w, ""); wstr(w, image ? "IMG_1.JPG" : ""); wstr(w, "");
    w8(w, 0);
    w32(w, 0); w8(w, 0); w8(w, 0); w64(w, 0); wstr(w, "");
    w8(w, fl);
    w64(w, 7001); w64(w, 7002); w32(w, 2); w32(w, image ? 4000000u : 9000000u); w32(w, image ? 0 : 12);
    w8(w, 4); for (i = 0; i < 4; i++) w8(w, 9);
    w8(w, 0);
    if (fl & 4) {
        w32(w, image ? 4032u : 1280u); w32(w, image ? 3024u : 720u);
        w8(w, 0); w8(w, image ? 4u : 1u);
        w8(w, 1); w8(w, 'm'); w32(w, 320); w32(w, 240); w32(w, 9000);
        w32(w, 6); w8(w, 1); for (i = 1; i < 6; i++) w8(w, (unsigned)i);
    }
    if (fl & 16) w8(w, bad == 2 ? 0u : bad == 3 ? 9u : TGL_IMAGE_JPEG);
    if (fl & 32) {
        w64(w, image ? 1u : bad == 6 ? 0u : 8001u); w64(w, 8002); w32(w, 4); w32(w, 555555); w32(w, bad == 8 ? 70000u : 640); w32(w, 360);
        w8(w, bad == 7 ? 200u : 4u); for (i = 0; i < (bad == 7 ? 200 : 4); i++) w8(w, 5);
    }
    w32(w, 0);                                           /* version 10: no reply */
}

static size_t build_snap11(uint8_t *out, unsigned bad)
{
    W w;
    int k;
    memset(&w, 0, sizeof w);
    w.b[0] = 'L'; w.b[1] = 'G'; w.b[2] = 'S'; w.b[3] = '1'; w.n = 4;
    w32(&w, 11);
    w8(&w, 0); w8(&w, 0); w8(&w, 0); w8(&w, 0);
    w64(&w, (uint64_t)SELF); w64(&w, 5);
    w32(&w, 2);
    for (k = 0; k < 2; k++) {
        w8(&w, 1); w64(&w, (uint64_t)(k ? 5001 : SELF)); w64(&w, (uint64_t)((k ? 5001 : SELF) * 3));
        w32(&w, k ? 3u : 1u | 2u | 8u);
        w32(&w, 0); w32(&w, 0); w32(&w, 0); w32(&w, 0); w32(&w, 0);
        w8(&w, 0); w32(&w, 0);
        w64(&w, 0); w32(&w, 0);
        wstr(&w, k ? "Bob" : "Me"); wstr(&w, k ? "Bob" : "Me"); wstr(&w, ""); wstr(&w, ""); wstr(&w, "");
    }
    w8(&w, 1); w32(&w, 0);                               /* dialogs */
    w8(&w, 0); w8(&w, 0); w32(&w, 0); w32(&w, 0);        /* version 8: archive */
    w8(&w, 0);                                           /* contacts */
    w32(&w, 1);
    w32(&w, 1); w8(&w, 0); w32(&w, 2);
    w11(&w, 3, TGL_MSG_FILE, bad);
    w11(&w, 4, TGL_MSG_VIDEO, bad);
    w32(&w, 0);
    memcpy(out, w.b, w.n);
    return w.n;
}

static void test_snapshot_v11_files(void)
{
    static uint8_t snap[8192], bad[8192];
    size_t n, i, en = 0, en2 = 0;
    uint8_t *e = NULL, *e2 = NULL, *jp = NULL;
    size_t jn = 0;
    tgl_message_view m;
    tgl_media_ref ref;
    tgl_chats *t2, *t3;
    unsigned b;
    setup();
    n = build_snap11(snap, 0);
    CHECK(tgl_chats_import(g_s, snap, n) == TGL_OK && tgl_chats_open(g_s, U(5001)) == TGL_OK);
    CHECK(tgl_chats_message_at(g_s, 0, &m) && m.kind == TGL_MSG_FILE && m.has_image && m.image_download && !m.has_voice && !m.has_video &&
          m.image_kind == TGL_IMAGE_JPEG && m.image_w == 4032 && m.image_h == 3024 && m.image_size == 4000000 && m.image_thumb_dl == 1 &&
          strcmp(m.media_name, "IMG_1.JPG") == 0);
    CHECK(tgl_chats_message_image(g_s, 0, &ref) == TGL_OK && ref.kind == TGL_MREF_IMAGE && ref.id == 7001 && ref.size_hint == 4000000);
    CHECK(tgl_chats_message_image_thumb(g_s, 0, &ref) == TGL_OK && ref.kind == TGL_MREF_VIDEO_THUMB && strcmp(ref.thumb_type, "m") == 0);
    CHECK(tgl_image_thumb_jpeg(&m, &jp, &jn) == TGL_OK && jn > 100);
    free(jp);
    CHECK(tgl_chats_message_video(g_s, 0, &ref) == TGL_ERR_ARG && tgl_chats_message_voice(g_s, 0, &ref) == TGL_ERR_ARG);
    CHECK(tgl_chats_message_at(g_s, 1, &m) && m.has_video && !m.has_image && m.video_w == 640 && m.video_h == 360 && m.video_size == 555555);
    CHECK(tgl_chats_message_video(g_s, 1, &ref) == TGL_OK && ref.id == 8001 && ref.access_hash == 8002 && ref.dc_id == 4 &&
          ref.size_hint == 555555);
    CHECK(tgl_chats_message_video_thumb(g_s, 1, &ref) == TGL_OK && ref.id == 7001 && ref.dc_id == 2);    /* the original's */
    CHECK(tgl_chats_message_image(g_s, 1, &ref) == TGL_ERR_ARG && tgl_chats_message_image(g_s, 9, &ref) == TGL_ERR_ARG);
    CHECK(tgl_chats_export(g_s, &e, &en) == TGL_OK && e[4] == 20);
    t2 = tgl_chats_new(g_c); t3 = tgl_chats_new(g_c);
    CHECK(t2 && t3 && tgl_chats_import(t3, e, en) == TGL_OK);
    free(e);
    CHECK(tgl_chats_export(t3, &e, &en) == TGL_OK && tgl_chats_import(t2, e, en) == TGL_OK &&
          tgl_chats_export(t2, &e2, &en2) == TGL_OK && en == en2 && memcmp(e, e2, en) == 0);
    CHECK(tgl_chats_open(t2, U(5001)) == TGL_OK && tgl_chats_message_image(t2, 0, &ref) == TGL_OK && ref.id == 7001 &&
          tgl_chats_message_video(t2, 1, &ref) == TGL_OK && ref.id == 8001);
    tgl_chats_free(t2); tgl_chats_free(t3);
    free(e); free(e2);
    for (i = 0; i < n; i++) {
        tgl_chats *t = tgl_chats_new(g_c);
        CHECK(t && tgl_chats_import(t, snap, i) != TGL_OK && store_empty(t));
        tgl_chats_free(t);
    }
    for (b = 1; b <= 8; b++) {
        size_t bn = build_snap11(bad, b);
        t2 = tgl_chats_new(g_c);
        CHECK(t2 && tgl_chats_import(t2, bad, bn) != TGL_OK && store_empty(t2));
        tgl_chats_free(t2);
    }
    {
        uint64_t x = 0x9E3779B97F4A7C15ull;
        unsigned long iters = 0, ok = 0;
        while (iters < 20000) {
            tgl_chats *t = tgl_chats_new(g_c);
            int k, flips = 1 + (int)(x % 3);
            memcpy(bad, snap, n);
            for (k = 0; k < flips; k++) {
                x ^= x << 13; x ^= x >> 7; x ^= x << 17;
                bad[x % n] = (uint8_t)(x >> 33);
            }
            CHECK(t != NULL);
            if (tgl_chats_import(t, bad, n) == TGL_OK) {
                ok++;
                (void)tgl_chats_open(t, U(5001));
                for (i = 0; i < tgl_chats_message_count(t); i++)
                    if (tgl_chats_message_at(t, i, &m)) {
                        (void)tgl_chats_message_image(t, i, &ref);
                        (void)tgl_chats_message_image_thumb(t, i, &ref);
                        (void)tgl_chats_message_video(t, i, &ref);
                    }
            } else {
                CHECK(store_empty(t));
            }
            tgl_chats_free(t);
            iters++;
        }
        printf("file snapshot fuzz: %lu mutations, %lu accepted\n", iters, ok);
    }
    /* the limits asked before decoding */
    CHECK(tgl_image_decode_ok(TGL_IMAGE_JPEG, 6000, 4000, 0) && !tgl_image_decode_ok(TGL_IMAGE_JPEG, 6000, 4000, 1) &&
          tgl_image_decode_ok(TGL_IMAGE_JPEG, 4032, 3024, 1) && tgl_image_decode_ok(TGL_IMAGE_PNG, 4096, 3072, 0) &&
          !tgl_image_decode_ok(TGL_IMAGE_PNG, 6000, 4000, 0) && !tgl_image_decode_ok(TGL_IMAGE_JPEG, 20000, 10, 0) &&
          !tgl_image_decode_ok(TGL_IMAGE_OTHER, 100, 100, 0) && !tgl_image_decode_ok(TGL_IMAGE_WEBP, 4000, 4000, 0) &&
          !tgl_image_decode_ok(TGL_IMAGE_JPEG, 0, 10, 0));
    teardown();
}

/* ------------------------------------------------------------ snapshot version 7: stickers */

/* variant: 0 static WebP in a set named "cats", 1 Lottie without a set name, 2 label only (no document).
 * bad: 1 sticker doc without the sticker bit, 2 sticker bit on a video, 3 kind byte 9, 4 mask byte 2, 5 set name longer than 47,
 * 6 set name with a bad UTF-8 byte, 7 sticker bit without the video-fields bit */
static void wsticker(W *w, int id, unsigned variant, unsigned bad)
{
    int i;
    int doc = variant != 2;
    w32(w, (uint32_t)id); w32(w, 1000u + (unsigned)id); w8(w, 0); w8(w, 0); w8(w, bad == 2 ? TGL_MSG_VIDEO : TGL_MSG_STICKER); w8(w, 0);
    w64(w, 5001); w64(w, 0);
    wstr(w, ""); wstr(w, "\xf0\x9f\x98\x80"); wstr(w, "");
    w8(w, 0);
    w32(w, 0); w8(w, 0); w8(w, 0); w64(w, 0); wstr(w, "");
    w8(w, doc ? (2u | (bad == 7 ? 0u : 4u) | (bad == 1 ? 0u : 8u)) : 0u);
    if (doc) {
        w64(w, 8001); w64(w, 8002); w32(w, 4); w32(w, variant == 0 ? 23456u : 4000u); w32(w, 0);
        w8(w, 16); for (i = 0; i < 16; i++) w8(w, (unsigned)(i + 3));
        w8(w, 0);
        if (bad == 7) return;
        w32(w, 512); w32(w, 512);
        w8(w, 0); w8(w, 4);
        w8(w, 1); w8(w, 'm'); w32(w, 320); w32(w, 320); w32(w, 7000);
        w32(w, 6); w8(w, 1); for (i = 1; i < 6; i++) w8(w, (unsigned)(i * 3));
        if (bad == 1 || bad == 2) return;
        w8(w, bad == 3 ? 9u : variant == 0 ? 1u : 2u); w8(w, bad == 4 ? 2u : 0u);
        w64(w, 0x1122334455667788ull); w64(w, 99);
        if (bad == 5) { w8(w, 48); for (i = 0; i < 48; i++) w8(w, 'a'); }
        else if (bad == 6) { w8(w, 2); w8(w, 'a'); w8(w, 0xc3); }
        else if (variant == 0) { w8(w, 4); w8(w, 'c'); w8(w, 'a'); w8(w, 't'); w8(w, 's'); }
        else w8(w, 0);
    }
}

static size_t build_snap7(uint8_t *out, unsigned bad, unsigned version)
{
    W w;
    int k;
    memset(&w, 0, sizeof w);
    w.b[0] = 'L'; w.b[1] = 'G'; w.b[2] = 'S'; w.b[3] = '1'; w.n = 4;
    w32(&w, version);
    w8(&w, 0); w8(&w, 0); w8(&w, 0); w8(&w, 0);
    w64(&w, (uint64_t)SELF); w64(&w, 5);
    w32(&w, 2);
    for (k = 0; k < 2; k++) {
        w8(&w, 1); w64(&w, (uint64_t)(k ? 5001 : SELF)); w64(&w, (uint64_t)((k ? 5001 : SELF) * 3));
        w32(&w, k ? 3u : 1u | 2u | 8u);
        w32(&w, 0); w32(&w, 0); w32(&w, 0); w32(&w, 0); w32(&w, 0);
        w8(&w, 0); w32(&w, 0);
        w64(&w, 0); w32(&w, 0);
        wstr(&w, k ? "Bob" : "Me"); wstr(&w, k ? "Bob" : "Me"); wstr(&w, ""); wstr(&w, ""); wstr(&w, "");
    }
    w8(&w, 1); w32(&w, 0);
    w8(&w, 0);
    w32(&w, 1);
    w32(&w, 1); w8(&w, 0); w32(&w, 3);
    wsticker(&w, 3, 0, bad);
    wsticker(&w, 4, 1, bad == 0 ? 0 : 99);
    wsticker(&w, 5, 2, 0);
    w32(&w, 0);
    memcpy(out, w.b, w.n);
    return w.n;
}

static void test_snapshot_v7_sticker(void)
{
    static uint8_t snap[8192], bad[8192];
    size_t n, i, en = 0, en2 = 0;
    tgl_message_view m;
    tgl_media_ref ref;
    tgl_chats *t2;
    uint8_t *e = NULL, *e2 = NULL, *jp = NULL;
    size_t jn = 0;
    unsigned b;
    setup();
    n = build_snap7(snap, 0, 7);
    CHECK(tgl_chats_import(g_s, snap, n) == TGL_OK);
    CHECK(tgl_chats_open(g_s, U(5001)) == TGL_OK && tgl_chats_message_count(g_s) == 3);
    CHECK(tgl_chats_message_at(g_s, 0, &m) && m.kind == TGL_MSG_STICKER && m.has_sticker && !m.has_voice && !m.has_video &&
          m.sticker_kind == 1 && !m.sticker_mask && m.sticker_download && m.sticker_w == 512 && m.sticker_h == 512 &&
          m.sticker_size == 23456 && strcmp(m.sticker_set, "cats") == 0 && strcmp(m.media_name, "\xf0\x9f\x98\x80") == 0 &&
          m.sticker_thumb_dl == 1 && m.sticker_thumb_w == 320 && m.sticker_thumb_len == 6);
    CHECK(tgl_chats_message_sticker(g_s, 0, &ref) == TGL_OK && ref.kind == TGL_MREF_STICKER && ref.id == 8001 && ref.access_hash == 8002 &&
          ref.dc_id == 4 && ref.size_hint == 23456 && ref.msg_id == 3);
    CHECK(tgl_chats_message_sticker_thumb(g_s, 0, &ref) == TGL_OK && ref.kind == TGL_MREF_STICKER_THUMB && strcmp(ref.thumb_type, "m") == 0 &&
          ref.size_hint == 7000 && ref.file_ref_len == 16);
    CHECK(tgl_sticker_thumb_jpeg(&m, &jp, &jn) == TGL_OK && jn > 100 && jp[0] == 0xff && jp[1] == 0xd8);
    free(jp);
    CHECK(tgl_chats_message_at(g_s, 1, &m) && m.has_sticker && m.sticker_kind == 2 && !m.sticker_download && m.sticker_set[0] == 0 && m.sticker_thumb_dl);
    CHECK(tgl_chats_message_sticker(g_s, 1, &ref) == TGL_ERR_ARG && ref.kind == 0);       /* Lottie is never downloaded */
    CHECK(tgl_chats_message_sticker_thumb(g_s, 1, &ref) == TGL_OK);                       /* its thumbnail is */
    CHECK(tgl_chats_message_at(g_s, 2, &m) && m.kind == TGL_MSG_STICKER && !m.has_sticker && strcmp(m.media_name, "\xf0\x9f\x98\x80") == 0);
    CHECK(tgl_chats_message_sticker(g_s, 2, &ref) == TGL_ERR_ARG && tgl_chats_message_sticker_thumb(g_s, 2, &ref) == TGL_ERR_ARG);
    CHECK(tgl_chats_message_video(g_s, 0, &ref) == TGL_ERR_ARG && tgl_chats_message_voice(g_s, 0, &ref) == TGL_ERR_ARG);
    tgl_chats_clear(g_s);
    {   /* export / import / export is stable and keeps the sticker fields */
        tgl_chats *t3 = tgl_chats_new(g_c);
        CHECK(t3 && tgl_chats_import(t3, snap, n) == TGL_OK && tgl_chats_export(t3, &e, &en) == TGL_OK);
        t2 = tgl_chats_new(g_c);
        CHECK(t2 && tgl_chats_import(t2, e, en) == TGL_OK && tgl_chats_export(t2, &e2, &en2) == TGL_OK);
        CHECK(en == en2 && memcmp(e, e2, en) == 0 && e[4] == 20);
        CHECK(tgl_chats_open(t2, U(5001)) == TGL_OK && tgl_chats_message_at(t2, 0, &m) && m.has_sticker && strcmp(m.sticker_set, "cats") == 0);
        tgl_chats_free(t2); tgl_chats_free(t3);
        free(e); free(e2);
    }
    {   /* older snapshots: a version 6 file with a label-only sticker imports; with a sticker document it is refused */
        tgl_chats *t = tgl_chats_new(g_c);
        n = build_snap7(bad, 0, 6);
        CHECK(t && tgl_chats_import(t, bad, n) != TGL_OK && store_empty(t));
        tgl_chats_free(t);
    }
    n = build_snap7(snap, 0, 7);
    for (i = 0; i < n; i++) {                            /* every truncation is refused and leaves nothing behind */
        tgl_chats *t = tgl_chats_new(g_c);
        CHECK(t && tgl_chats_import(t, snap, i) != TGL_OK && store_empty(t));
        tgl_chats_free(t);
    }
    for (b = 1; b <= 7; b++) {
        n = build_snap7(bad, b, 7);
        t2 = tgl_chats_new(g_c);
        CHECK(t2 && tgl_chats_import(t2, bad, n) != TGL_OK && store_empty(t2));
        tgl_chats_free(t2);
    }
    n = build_snap7(snap, 0, 7);
    {
        uint64_t x = 0x9E3779B97F4A7C15ull;
        unsigned long iters = 0, ok = 0;
        while (iters < 20000) {
            tgl_chats *t = tgl_chats_new(g_c);
            int k, flips = 1 + (int)(x % 3);
            memcpy(bad, snap, n);
            for (k = 0; k < flips; k++) {
                x ^= x << 13; x ^= x >> 7; x ^= x << 17;
                bad[x % n] = (uint8_t)(x >> 33);
            }
            CHECK(t != NULL);
            if (tgl_chats_import(t, bad, n) == TGL_OK) {
                tgl_chats *t3 = tgl_chats_new(g_c);
                uint8_t *ee = NULL;
                size_t een = 0;
                ok++;
                CHECK(tgl_chats_export(t, &ee, &een) == TGL_OK && t3 && tgl_chats_import(t3, ee, een) == TGL_OK);
                (void)tgl_chats_open(t, U(5001));
                for (i = 0; i < tgl_chats_message_count(t); i++)
                    if (tgl_chats_message_at(t, i, &m) && m.has_sticker) {
                        (void)tgl_chats_message_sticker(t, i, &ref);
                        (void)tgl_chats_message_sticker_thumb(t, i, &ref);
                    }
                free(ee);
                tgl_chats_free(t3);
            } else {
                CHECK(store_empty(t));
            }
            tgl_chats_free(t);
            iters++;
        }
        printf("sticker snapshot fuzz: %lu mutations, %lu accepted\n", iters, ok);
    }
    teardown();
}

static void test_snapshot_v4_voice(void)
{
    static uint8_t snap[8192], bad[8192], ogg[4096];
    size_t n, i, en = 0, en2 = 0, on;
    tgl_message_view m;
    tgl_media_ref ref;
    tgl_chats *t2;
    uint8_t *e = NULL, *e2 = NULL;
    setup();
    on = make_ogg(ogg, sizeof ogg, 800);
    n = build_snap4(snap, 1, ogg, on, 0);
    CHECK(tgl_chats_import(g_s, snap, n) == TGL_OK);
    CHECK(tgl_chats_open(g_s, U(5001)) == TGL_OK && tgl_chats_message_count(g_s) == 3);
    CHECK(tgl_chats_message_at(g_s, 0, &m) && m.kind == TGL_MSG_VOICE && m.has_voice && m.voice_duration == 7 &&
          m.voice_size == 4321 && m.voice_unread == 1 && m.voice_wave_len == 63 && m.voice_wave[2] == 10);
    CHECK(tgl_chats_message_voice(g_s, 0, &ref) == TGL_OK && ref.kind == TGL_MREF_VOICE && ref.id == 9001 && ref.access_hash == 9002 &&
          ref.dc_id == 4 && ref.file_ref_len == 24 && ref.file_ref[23] == 24 && ref.size_hint == 4321 && ref.msg_id == 3 &&
          ref.msg_peer_id == 5001);
    CHECK(tgl_chats_message_at(g_s, 1, &m) && m.kind == TGL_MSG_VOICE && !m.has_voice && !m.voice_unread);
    CHECK(tgl_chats_message_voice(g_s, 1, &ref) == TGL_ERR_ARG && tgl_chats_message_voice(g_s, 9, &ref) == TGL_ERR_ARG);
    CHECK(tgl_chats_message_at(g_s, 2, &m) && m.kind == TGL_MSG_VOICE && m.send_state == TGL_SEND_FAILED && m.has_voice &&
          m.local_id == 3 && m.voice_duration == 1 && m.voice_wave_len == 63);
    /* the unsent voice message came back FAILED, with its audio; it can be discarded, and a second discard fails */
    CHECK(tgl_chats_send_progress(g_s, 3, &i, &en) == 1 && en == on && i == 0);
    CHECK(tgl_chats_send_discard(g_s, 3) == TGL_OK && tgl_chats_send_discard(g_s, 3) == TGL_ERR_ARG);
    CHECK(tgl_chats_send_progress(g_s, 3, &i, &en) == 0);
    n = build_snap4(snap, 1, ogg, on, 0);
    tgl_chats_clear(g_s);
    /* round trip: export then import then export is identical */
    {
        tgl_chats *t3 = tgl_chats_new(g_c);
        CHECK(t3 && tgl_chats_import(t3, snap, n) == TGL_OK && tgl_chats_export(t3, &e, &en) == TGL_OK);
        t2 = tgl_chats_new(g_c);
        CHECK(t2 && tgl_chats_import(t2, e, en) == TGL_OK && tgl_chats_export(t2, &e2, &en2) == TGL_OK);
        CHECK(en == en2 && memcmp(e, e2, en) == 0 && e[4] == 20);
        tgl_chats_free(t2); tgl_chats_free(t3);
        free(e); free(e2);
    }
    /* strictness: truncations, a document on a non-voice message, an unknown pending kind, a garbage OGG */
    for (i = 0; i < n; i++) {
        tgl_chats *t = tgl_chats_new(g_c);
        CHECK(t && tgl_chats_import(t, snap, i) != TGL_OK && store_empty(t));
        tgl_chats_free(t);
    }
    n = build_snap4(bad, 1, ogg, on, 1);
    t2 = tgl_chats_new(g_c);
    CHECK(t2 && tgl_chats_import(t2, bad, n) != TGL_OK && store_empty(t2));
    tgl_chats_free(t2);
    n = build_snap4(bad, 1, ogg, on, 2);
    t2 = tgl_chats_new(g_c);
    CHECK(t2 && tgl_chats_import(t2, bad, n) != TGL_OK && store_empty(t2));
    tgl_chats_free(t2);
    n = build_snap4(bad, 1, ogg, on, 0);
    bad[n - 20] ^= 0x55;                                 /* inside the OGG: its page CRC must catch it */
    t2 = tgl_chats_new(g_c);
    CHECK(t2 && tgl_chats_import(t2, bad, n) != TGL_OK && store_empty(t2));
    tgl_chats_free(t2);
    /* random corruption: never a crash, and whatever is accepted exports and re-imports */
    n = build_snap4(snap, 1, ogg, on, 0);
    {
        uint64_t x = 88172645463325252ull;
        clock_t t0 = clock();
        unsigned long iters = 0, ok = 0;
        while ((clock() - t0) < 2 * CLOCKS_PER_SEC && iters < 100000) {
            tgl_chats *t = tgl_chats_new(g_c);
            int k, flips = 1 + (int)(x % 3);
            memcpy(bad, snap, n);
            for (k = 0; k < flips; k++) {
                x ^= x << 13; x ^= x >> 7; x ^= x << 17;
                bad[x % n] = (uint8_t)(x >> 33);
            }
            CHECK(t != NULL);
            if (tgl_chats_import(t, bad, n) == TGL_OK) {
                tgl_chats *t3 = tgl_chats_new(g_c);
                uint8_t *ee = NULL;
                size_t een = 0;
                ok++;
                CHECK(tgl_chats_export(t, &ee, &een) == TGL_OK && t3 && tgl_chats_import(t3, ee, een) == TGL_OK);
                (void)tgl_chats_open(t, U(5001));
                for (i = 0; i < tgl_chats_message_count(t); i++)
                    if (tgl_chats_message_at(t, i, &m) && m.has_voice)
                        (void)tgl_chats_message_voice(t, i, &ref);
                free(ee);
                tgl_chats_free(t3);
            } else {
                CHECK(store_empty(t));
            }
            tgl_chats_free(t);
            iters++;
        }
        printf("voice snapshot fuzz: %lu mutations, %lu accepted\n", iters, ok);
        CHECK(iters >= 1000);
    }
    teardown();
}

/* ------------------------------------------------------------ photos: JPEG sanitizer, pending photo, snapshot version 5 */
static size_t put_seg(uint8_t *o, size_t n, unsigned marker, const void *body, size_t blen)
{
    o[n++] = 0xff; o[n++] = (uint8_t)marker;
    o[n++] = (uint8_t)((blen + 2) >> 8); o[n++] = (uint8_t)(blen + 2);
    if (blen) memcpy(o + n, body, blen);
    return n + blen;
}

/* A structurally valid JPEG (the sanitizer never decodes pixels) with every kind of metadata a camera puts in: EXIF with a GPS
 * string, XMP, an ICC profile, a comment, a JFIF thumbnail and bytes after EOI. pad = bytes of entropy coded data. */
static size_t make_jpeg(uint8_t *o, size_t cap, int w, int h, size_t pad, int metadata)
{
    static const uint8_t jfif[14] = {'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0};
    uint8_t sof[15] = {8, (uint8_t)(h >> 8), (uint8_t)h, (uint8_t)(w >> 8), (uint8_t)w, 3, 1, 0x22, 0, 2, 0x11, 1, 3, 0x11, 1};
    uint8_t sos[10] = {3, 1, 0, 2, 0x11, 3, 0x11, 0, 63, 0};
    uint8_t q[65], d[20];
    size_t n = 0, i;
    memset(q, 8, sizeof q); q[0] = 0;
    memset(d, 1, sizeof d);
    CHECK(pad + 4096 < cap);
    o[n++] = 0xff; o[n++] = 0xd8;
    n = put_seg(o, n, 0xe0, jfif, sizeof jfif);
    if (metadata) {
        n = put_seg(o, n, 0xe1, "Exif\0\0II*\0GPSLatitude=45.4642 secret-place", 42);
        n = put_seg(o, n, 0xe1, "http://ns.adobe.com/xap/1.0/\0<x:xmpmeta/>", 40);
        n = put_seg(o, n, 0xe2, "ICC_PROFILE\0\1\1profile", 22);
        n = put_seg(o, n, 0xfe, "shot with a phone", 17);
    }
    n = put_seg(o, n, 0xdb, q, sizeof q);
    n = put_seg(o, n, 0xc0, sof, sizeof sof);
    n = put_seg(o, n, 0xc4, d, sizeof d);
    n = put_seg(o, n, 0xda, sos, sizeof sos);
    for (i = 0; i < pad; i++) {                              /* entropy coded data: stuffed FF00, restart markers, a fill byte */
        uint8_t b = (uint8_t)(i * 131 + 17);
        if (b == 0xff) b = 0xfe;
        if (i % 97 == 5) { o[n++] = 0xff; o[n++] = 0x00; }
        else if (i % 1013 == 7) { o[n++] = 0xff; o[n++] = (uint8_t)(0xd0 + (i / 1013) % 8); }
        else if (i % 4001 == 9) { o[n++] = 0xff; o[n++] = 0xff; o[n++] = 0x00; }
        else o[n++] = b;
    }
    o[n++] = 0xff; o[n++] = 0xd9;
    if (metadata) { memcpy(o + n, "TRAILER-MPF-secret", 18); n += 18; }
    return n;
}

static int has_bytes(const uint8_t *p, size_t n, const char *s)
{
    size_t l = strlen(s), i;
    for (i = 0; i + l <= n; i++)
        if (memcmp(p + i, s, l) == 0)
            return 1;
    return 0;
}

static void test_jpeg_sanitize(void)
{
    static uint8_t a[6000], bad[6000];
    uint8_t *o = NULL;
    size_t n = make_jpeg(a, sizeof a, 640, 480, 1500, 1), on = 0, i;
    int w = 0, h = 0;
    CHECK(tgl_jpeg_has_metadata(a, n) == 1);
    CHECK(tgl_jpeg_sanitize(a, n, &o, &on, &w, &h) == TGL_OK && w == 640 && h == 480);
    CHECK(on < n && tgl_jpeg_has_metadata(o, on) == 0);
    CHECK(!has_bytes(o, on, "Exif") && !has_bytes(o, on, "GPS") && !has_bytes(o, on, "secret") && !has_bytes(o, on, "TRAILER") &&
          !has_bytes(o, on, "xmpmeta") && !has_bytes(o, on, "ICC_PROFILE") && !has_bytes(o, on, "phone"));
    CHECK(has_bytes(o, on, "JFIF"));                             /* the plain JFIF header stays */
    CHECK(o[0] == 0xff && o[1] == 0xd8 && o[on - 2] == 0xff && o[on - 1] == 0xd9);
    {                                                            /* the scan data is copied verbatim */
        uint8_t *o2 = NULL;
        size_t on2 = 0;
        CHECK(tgl_jpeg_sanitize(o, on, &o2, &on2, NULL, NULL) == TGL_OK && on2 == on && memcmp(o, o2, on) == 0);   /* idempotent */
        free(o2);
    }
    free(o);
    n = make_jpeg(a, sizeof a, 640, 480, 1500, 0);
    CHECK(tgl_jpeg_has_metadata(a, n) == 0);
    /* a JFIF header with a thumbnail is metadata too */
    memcpy(bad, a, n);
    bad[18] = 8;                                                  /* xthumb of the JFIF segment */
    CHECK(tgl_jpeg_has_metadata(bad, n) == 1);
    /* hostile input: every truncation and garbage is refused without a crash */
    for (i = 0; i < n; i++) {
        uint8_t *t = NULL;
        size_t tn = 0;
        CHECK(tgl_jpeg_sanitize(a, i, &t, &tn, NULL, NULL) != TGL_OK && t == NULL);
    }
    {
        uint64_t x = 88172645463325252ull;
        int k;
        for (k = 0; k < 20000; k++) {
            uint8_t *t = NULL;
            size_t tn = 0;
            memcpy(bad, a, n);
            x ^= x << 13; x ^= x >> 7; x ^= x << 17;
            bad[x % n] = (uint8_t)(x >> 33);
            if (tgl_jpeg_sanitize(bad, n, &t, &tn, NULL, NULL) == TGL_OK) {
                CHECK(tn <= n && tgl_jpeg_has_metadata(t, tn) == 0);
                free(t);
            }
            (void)tgl_jpeg_has_metadata(bad, n);
        }
    }
    CHECK(tgl_jpeg_sanitize(NULL, 0, &o, &on, NULL, NULL) != TGL_OK);
    memset(bad, 0, 64);
    CHECK(tgl_jpeg_sanitize(bad, 64, &o, &on, NULL, NULL) != TGL_OK);
}

static void test_photo_pending_and_snapshot(void)
{
    static uint8_t snap[8192], jpg[700000], big[700000], ogg[4096];
    size_t jn, bn, on, n, i, en = 0, en2 = 0, dl = 0;
    int64_t a, b, c3, d;
    tgl_message_view m;
    tgl_chats *t2;
    uint8_t *e = NULL, *e2 = NULL;
    const uint8_t *pd = NULL;
    char longcap[1100];
    setup();
    on = make_ogg(ogg, sizeof ogg, 800);
    n = build_snap4(snap, 1, ogg, on, 0);
    CHECK(tgl_chats_import(g_s, snap, n) == TGL_OK && tgl_chats_open(g_s, U(5001)) == TGL_OK);
    jn = make_jpeg(jpg, sizeof jpg, 1280, 853, 3000, 1);
    a = tgl_chats_send_photo_begin(g_s, jpg, jn, "  a caption \n");
    CHECK(a > 0);
    CHECK(tgl_chats_message_at(g_s, 3, &m) && m.kind == TGL_MSG_PHOTO && m.photo_pending && !m.has_photo && m.photo_w == 1280 &&
          m.photo_h == 853 && m.out && m.local_id == a && m.send_state == TGL_SEND_PENDING && strcmp(m.text, "a caption") == 0 &&
          m.rights.can_copy);
    CHECK(tgl_chats_send_photo_data(g_s, a, &pd, &dl) == 1 && dl < jn && !has_bytes(pd, dl, "Exif") && tgl_jpeg_has_metadata(pd, dl) == 0);
    CHECK(tgl_chats_send_progress(g_s, a, &en, &en2) == 1 && en == 0 && en2 == dl);
    CHECK(tgl_chats_send_photo_data(g_s, 3, &pd, &dl) == 0 && pd == NULL);                    /* the voice message is not a photo */
    /* refusals: nothing becomes a pending message */
    CHECK(tgl_chats_send_photo_begin(g_s, jpg, 0, NULL) == TGL_ERR_ARG && tgl_chats_send_photo_begin(g_s, NULL, 5, NULL) == TGL_ERR_ARG);
    CHECK(tgl_chats_send_photo_begin(g_s, ogg, on, NULL) == TGL_ERR_ARG);                       /* not a JPEG */
    CHECK(tgl_chats_send_photo_begin(g_s, jpg, jn / 2, NULL) == TGL_ERR_ARG);                   /* truncated */
    bn = make_jpeg(big, sizeof big, 9000, 1500, 100, 0);
    CHECK(tgl_chats_send_photo_begin(g_s, big, bn, NULL) == TGL_CHATS_ERR_DIMENSIONS);          /* sides add up to more than 10000 */
    bn = make_jpeg(big, sizeof big, 4100, 200, 100, 0);
    CHECK(tgl_chats_send_photo_begin(g_s, big, bn, NULL) == TGL_CHATS_ERR_DIMENSIONS);          /* ratio above 20 */
    bn = make_jpeg(big, sizeof big, 4000, 200, 100, 0);
    d = tgl_chats_send_photo_begin(g_s, big, bn, NULL);                                          /* ratio exactly 20 */
    CHECK(d > 0 && tgl_chats_send_discard(g_s, d) == TGL_OK);
    memset(longcap, 'a', 1024); longcap[1024] = 0;
    d = tgl_chats_send_photo_begin(g_s, jpg, jn, longcap);
    CHECK(d > 0 && tgl_chats_send_discard(g_s, d) == TGL_OK);
    longcap[1024] = 'a'; longcap[1025] = 0;
    CHECK(tgl_chats_send_photo_begin(g_s, jpg, jn, longcap) == TGL_CHATS_ERR_CAPTION);
    CHECK(tgl_chats_send_photo_begin(g_s, jpg, jn, "bad \xff utf8") == TGL_ERR_ARG);
    /* the second and third photo do not fit the 1 MB snapshot budget with the first one */
    bn = make_jpeg(big, sizeof big, 800, 600, 600000, 0);
    b = tgl_chats_send_photo_begin(g_s, big, bn, "second");
    c3 = tgl_chats_send_photo_begin(g_s, big, bn, "third");
    CHECK(b > 0 && c3 > 0 && a != b && b != c3);
    CHECK(tgl_chats_export(g_s, &e, &en) == TGL_OK && e[4] == 20);
    t2 = tgl_chats_new(g_c);
    CHECK(t2 && tgl_chats_import(t2, e, en) == TGL_OK && tgl_chats_export(t2, &e2, &en2) == TGL_OK && en == en2 && memcmp(e, e2, en) == 0);
    CHECK(tgl_chats_open(t2, U(5001)) == TGL_OK);
    CHECK(tgl_chats_send_photo_data(t2, a, &pd, &dl) == 1 && tgl_jpeg_has_metadata(pd, dl) == 0);
    CHECK(tgl_chats_message_at(t2, 3, &m) && m.photo_pending && m.send_state == TGL_SEND_FAILED && strcmp(m.text, "a caption") == 0);
    CHECK(tgl_chats_send_photo_data(t2, b, &pd, &dl) == 0 || tgl_chats_send_photo_data(t2, c3, &pd, &dl) == 0);   /* beyond the budget */
    CHECK(tgl_chats_send_photo_data(t2, c3, &pd, &dl) == 0 && tgl_chats_message_at(t2, 5, &m) && m.photo_pending && m.photo_w == 800 &&
          m.photo_h == 600 && m.send_state == TGL_SEND_FAILED && strcmp(m.text, "third") == 0);
    CHECK(tgl_chats_send_step(t2, c3) == TGL_ERR_ARG && tgl_chats_message_at(t2, 5, &m) && m.send_state == TGL_SEND_FAILED);   /* degraded: no picture, discard only */
    CHECK(tgl_chats_send_discard(t2, c3) == TGL_OK && tgl_chats_send_discard(t2, c3) == TGL_ERR_ARG);
    tgl_chats_free(t2);
    /* strictness: every truncation, a dirty JPEG inside the snapshot, a version 4 file with a photo kind */
    for (i = 0; i < en; i += (i < 600 ? 1 : 37)) {
        tgl_chats *t = tgl_chats_new(g_c);
        CHECK(t && tgl_chats_import(t, e, i) != TGL_OK && store_empty(t));
        tgl_chats_free(t);
    }
    {
        static uint8_t bad[2200000];
        size_t k;
        memcpy(bad, e, en);
        for (k = 0; k + 4 < en; k++)
            if (memcmp(bad + k, "\xff\xd8\xff\xe0", 4) == 0)          /* the sanitized JPEG of photo a: turn the JFIF into an APP1 */
                break;
        CHECK(k + 4 < en);
        bad[k + 3] = 0xe1;
        t2 = tgl_chats_new(g_c);
        CHECK(t2 && tgl_chats_import(t2, bad, en) != TGL_OK && store_empty(t2));
        tgl_chats_free(t2);
        memcpy(bad, e, en);
        bad[4] = 4;                                                 /* the version field is little endian: claim version 4 */
        t2 = tgl_chats_new(g_c);
        CHECK(t2 && tgl_chats_import(t2, bad, en) != TGL_OK && store_empty(t2));
        tgl_chats_free(t2);
        /* random corruption */
        {
            uint64_t x = 88172645463325252ull;
            unsigned long iters = 0, ok = 0;
            clock_t t0 = clock();
            while ((clock() - t0) < 3 * CLOCKS_PER_SEC && iters < 20000) {
                tgl_chats *t = tgl_chats_new(g_c);
                int f, flips = 1 + (int)(x % 3);
                memcpy(bad, e, en);
                for (f = 0; f < flips; f++) {
                    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
                    bad[x % (en < 400000 ? en : 400000)] = (uint8_t)(x >> 33);
                }
                if (tgl_chats_import(t, bad, en) == TGL_OK) {
                    uint8_t *ee = NULL;
                    size_t een = 0;
                    tgl_chats *t3 = tgl_chats_new(g_c);
                    ok++;
                    CHECK(tgl_chats_export(t, &ee, &een) == TGL_OK && t3 && tgl_chats_import(t3, ee, een) == TGL_OK);
                    free(ee);
                    tgl_chats_free(t3);
                } else {
                    CHECK(store_empty(t));
                }
                tgl_chats_free(t);
                iters++;
            }
            printf("photo-send snapshot fuzz: %lu mutations, %lu accepted\n", iters, ok);
            CHECK(iters >= 200);
        }
    }
    free(e); free(e2);
    teardown();
}

/* An older snapshot (version 1 and 2) carries no edit date, forward or flags: all read as absent. */
static void test_snapshot_old_versions(void)
{
    static uint8_t snap[8192];
    tgl_message_view m;
    size_t n;
    setup();
    n = build_snap2(snap);                                     /* version 2 */
    CHECK(tgl_chats_import(g_s, snap, n) == TGL_OK && tgl_chats_open(g_s, U(5001)) == TGL_OK);
    CHECK(tgl_chats_message_at(g_s, 0, &m) && m.edit_date == 0 && !m.forwarded && !m.has_entities && !m.edited);
    teardown();
    setup();
    n = build_snap(snap, SELF, 0, 1);                          /* version 1 */
    CHECK(tgl_chats_import(g_s, snap, n) == TGL_OK && tgl_chats_open(g_s, U(5001)) == TGL_OK);
    CHECK(tgl_chats_message_at(g_s, 0, &m) && m.edit_date == 0 && !m.forwarded);
    teardown();
}

/* Replies: the pending message keeps its reply through a snapshot (version 10), bad arguments change nothing. */
static void test_reply_pending(void)
{
    tgl_message_view m;
    tgl_chats *t2;
    tgl_reply_preview pv;
    uint8_t *e = NULL;
    size_t en = 0;
    int64_t a, b;
    setup();
    apply(upd_new(msg(10, 5000, 0, 1000, "hello"), 0, vec1(user(5000, "Ada", 1, 0))));
    CHECK(tgl_chats_open(g_s, U(5000)) == TGL_OK);
    a = tgl_chats_send_begin(g_s, "answer");
    b = tgl_chats_send_begin(g_s, "plain");
    CHECK(a > 0 && b > 0);
    CHECK(tgl_chats_send_set_reply(g_s, a, 0) == TGL_ERR_ARG && tgl_chats_send_set_reply(g_s, a, -4) == TGL_ERR_ARG);
    CHECK(tgl_chats_send_set_reply(g_s, 999, 10) == TGL_ERR_ARG);
    CHECK(tgl_chats_message_at(g_s, 0, &m) && m.reply_to_id == 0);
    CHECK(tgl_chats_send_set_reply(g_s, a, 10) == TGL_OK);
    CHECK(tgl_chats_message_at(g_s, 0, &m) && m.local_id == a && m.reply_to_id == 10);
    CHECK(tgl_chats_message_at(g_s, 1, &m) && m.local_id == b && m.reply_to_id == 0);
    CHECK(tgl_chats_send_perform(g_s, a) != TGL_OK);                      /* offline: FAILED, the reply stays */
    CHECK(tgl_chats_message_at(g_s, 0, &m) && m.send_state == TGL_SEND_FAILED && m.reply_to_id == 10);
    CHECK(tgl_chats_reply_preview(g_s, U(5000), 10, &pv) == TGL_REPLY_UNKNOWN);   /* history not loaded: not in any cache */
    CHECK(tgl_chats_reply_preview(g_s, U(5000), 0, &pv) == TGL_REPLY_GONE);
    CHECK(tgl_chats_reply_fetch(g_s) == 0);                               /* nothing loaded, nothing to ask */
    CHECK(tgl_chats_export(g_s, &e, &en) == TGL_OK && e[4] == 20);
    t2 = tgl_chats_new(g_c);
    CHECK(t2 && tgl_chats_import(t2, e, en) == TGL_OK && tgl_chats_open(t2, U(5000)) == TGL_OK);
    CHECK(tgl_chats_message_at(t2, 0, &m) && m.local_id == a && m.reply_to_id == 10 && m.send_state == TGL_SEND_FAILED);
    CHECK(tgl_chats_message_at(t2, 1, &m) && m.local_id == b && m.reply_to_id == 0);
    tgl_chats_free(t2);
    free(e);
    teardown();
}

/* Deleting through updates queues events for the notification layer, and the queue is bounded. */
static void del1(int id, int pts)
{
    tgl_value *ids = tgl_v_vector();
    CHECK(ids && tgl_v_push(ids, tgl_v_int(id)) == TGL_OK);
    apply(vobj("updateShort", "update", vobj("updateDeleteMessages", "messages", ids, "pts", tgl_v_int(pts),
                                              "pts_count", tgl_v_int(1), END), "date", tgl_v_int(1), END));
}

static void test_deleted_events(void)
{
    tgl_deleted_event ev[8];
    int i;
    setup();
    apply(upd_new(msg(10, 5000, 0, 2000, "a"), 1, vec1(user(5000, "Ann", 1, 0))));
    apply(upd_new(msg(11, 5000, 0, 2001, "b"), 2, NULL));
    del1(10, 3);
    CHECK(tgl_chats_deleted_take(g_s, ev, 8) == 1 && ev[0].channel_id == 0 && ev[0].msg_id == 10);
    CHECK(tgl_chats_deleted_take(g_s, ev, 8) == 0);
    for (i = 0; i < 100; i++) {
        int mid = 100 + i;
        apply(upd_new(msg(mid, 5000, 0, 3000 + i, "x"), 4 + 2 * i, NULL));
        del1(mid, 5 + 2 * i);
    }
    CHECK(tgl_chats_deleted_take(g_s, ev, 8) == 8);            /* bounded, newest kept or oldest dropped: never more than asked */
    teardown();
}

/* Saved Messages: no `out` from the server */
static void test_saved_rules(void)
{
    static uint8_t snap[8192];
    tgl_message_view v;
    size_t n;
    setup();
    n = build_snap(snap, SELF, 0, 1);
    CHECK(tgl_chats_import(g_s, snap, n) == TGL_OK);
    CHECK(tgl_chats_open(g_s, U(SELF)) == TGL_OK);
    CHECK(tgl_chats_send_begin(g_s, "mine") > 0);
    CHECK(tgl_chats_message_at(g_s, 0, &v) && v.out == 1);
    teardown();
}


/* ------------------------------------------------------------ notification events */
static void feed(tgl_value *m, int pts, tgl_value *users) { apply(upd_new(m, pts, users)); }

static void test_notify_events(void);

/* Album number of a received message: in the view, and kept by a snapshot (version 15; a version 1 file has none). */
static void test_album_snapshot(void)
{
    static uint8_t snap[8192];
    tgl_dialog_view d;
    tgl_chats *t2;
    tgl_value *m;
    uint8_t *e = NULL;
    size_t en = 0, n, i;
    int found = 0;
    setup();
    n = build_snap(snap, SELF, 0, 1);
    CHECK(tgl_chats_import(g_s, snap, n) == TGL_OK);
    CHECK(tgl_chats_dialog_at(g_s, 1, &d) && d.peer.id == 5000 && d.last.grouped_id == 0);
    m = msg(20, 5000, 0, 2000, "one");
    CHECK(tgl_v_set(m, "grouped_id", tgl_v_int(777777777777LL)) == TGL_OK);
    apply(upd_new(m, 0, NULL));
    CHECK(tgl_chats_export(g_s, &e, &en) == TGL_OK && e[4] == 20);
    t2 = tgl_chats_new(g_c);
    CHECK(t2 && tgl_chats_import(t2, e, en) == TGL_OK);
    for (i = 0; i < tgl_chats_dialog_count(t2); i++) {
        CHECK(tgl_chats_dialog_at(t2, i, &d));
        if (d.peer.id != 5000)
            CHECK(d.last.grouped_id == 0);
        else
            found = d.last.id == 20 && d.last.grouped_id == 777777777777LL;
    }
    CHECK(found);
    tgl_chats_free(t2);
    free(e);
    teardown();
}

static void test_notify_events(void)
{
    tgl_notify_event ev[TGL_NOTIFY_SUMMARY_AFTER];
    tgl_value *m;
    int i, pts = 10;
    setup();
    /* before the first complete dialog load nothing is queued */
    feed(msg(1, 5000, 0, 100, "too early"), pts++, vec1(user(5000, "Ann", 1, 0)));
    CHECK(tgl_chats_notify_pending(g_s) == 0);
    tgl_chats_test_arm(g_s);

    feed(msg(2, 5000, 0, 101, "hello"), pts++, NULL);
    CHECK(tgl_chats_notify_pending(g_s) == 1);
    feed(msg(2, 5000, 0, 101, "hello"), pts++, NULL);                      /* same peer + id again: no duplicate */
    CHECK(tgl_chats_notify_pending(g_s) == 1);
    feed(msg(3, 5000, 1, 102, "mine"), pts++, NULL);                       /* our own */
    m = vobj("messageService", "id", tgl_v_int(4), "peer_id", vobj("peerUser", "user_id", tgl_v_int(5000), END),
             "from_id", vobj("peerUser", "user_id", tgl_v_int(5000), END), "date", tgl_v_int(103),
             "action", vobj("messageActionChatDeletePhoto", END), END);          /* service message */
    feed(m, pts++, NULL);
    feed(msg(5, SELF, 0, 104, "note"), pts++, vec1(user(SELF, "Me", 0, 0)));              /* Saved Messages */
    feed(msg(6, SELF, 1, 105, "note 2"), pts++, NULL);
    CHECK(tgl_chats_notify_pending(g_s) == 1);
    CHECK(tgl_chats_notify_take(g_s, ev, 2) == 0 && tgl_chats_notify_pending(g_s) == 1);   /* room too small: nothing lost */
    CHECK(tgl_chats_notify_take(g_s, ev, TGL_NOTIFY_SUMMARY_AFTER) == 1);
    CHECK(ev[0].peer.type == TGL_PEER_USER && ev[0].peer.id == 5000 && ev[0].msg_id == 2 && ev[0].count == 1 && !ev[0].summary);
    CHECK(strcmp(ev[0].text, "hello") == 0 && strcmp(ev[0].sender, "Ann") == 0 && strcmp(ev[0].title, "Ann") == 0 && ev[0].date == 101);
    CHECK(tgl_chats_notify_pending(g_s) == 0 && tgl_chats_notify_take(g_s, ev, TGL_NOTIFY_SUMMARY_AFTER) == 0);
    feed(msg(2, 5000, 0, 101, "hello"), pts++, NULL);                      /* the ring remembers it after take */
    CHECK(tgl_chats_notify_pending(g_s) == 0);

    /* media without text: the kind travels, the UI makes the label */
    m = msg(7, 5000, 0, 106, "");
    CHECK(tgl_v_set(m, "media", vobj("messageMediaPhoto", END)) == TGL_OK);
    feed(m, pts++, NULL);
    CHECK(tgl_chats_notify_take(g_s, ev, TGL_NOTIFY_SUMMARY_AFTER) == 1 && ev[0].kind == TGL_MSG_PHOTO && ev[0].text[0] == 0);

    /* a long text is cut on a character boundary (here 2-byte characters: the length stays even) */
    {
        char big[600];
        for (i = 0; i < 400; i += 2) { big[i] = (char)0xc3; big[i + 1] = (char)0xa8; }
        big[400] = 0;
        feed(msg(8, 5000, 0, 107, big), pts++, NULL);
        CHECK(tgl_chats_notify_take(g_s, ev, TGL_NOTIFY_SUMMARY_AFTER) == 1);
        CHECK(strlen(ev[0].text) > 100 && strlen(ev[0].text) < sizeof ev[0].text && strlen(ev[0].text) % 2 == 0);
        CHECK(strchr(ev[0].text, '?') == NULL);
    }

    /* exactly 5 stay single, 6 collapse into one summary; the queue overflows by dropping the oldest */
    for (i = 0; i < TGL_NOTIFY_SUMMARY_AFTER; i++)
        feed(msg(20 + i, 5000, 0, 200 + i, "x"), pts++, NULL);
    CHECK(tgl_chats_notify_take(g_s, ev, TGL_NOTIFY_SUMMARY_AFTER) == TGL_NOTIFY_SUMMARY_AFTER && !ev[0].summary);
    for (i = 0; i < TGL_NOTIFY_SUMMARY_AFTER + 1; i++)
        feed(msg(30 + i, 5000, 0, 300 + i, "y"), pts++, NULL);
    CHECK(tgl_chats_notify_take(g_s, ev, TGL_NOTIFY_SUMMARY_AFTER) == 1);
    CHECK(ev[0].summary && ev[0].count == TGL_NOTIFY_SUMMARY_AFTER + 1 && ev[0].peer.id == 5000 && ev[0].text[0] == 0 &&
          ev[0].sender[0] == 0);                                           /* one chat: the summary keeps it for the tap */
    for (i = 0; i < TGL_NOTIFY_QUEUE + 4; i++)
        feed(msg(100 + i, 5000, 0, 400 + i, "z"), pts++, NULL);
    CHECK(tgl_chats_notify_pending(g_s) == TGL_NOTIFY_QUEUE);
    CHECK(tgl_chats_notify_take(g_s, ev, TGL_NOTIFY_SUMMARY_AFTER) == 1 && ev[0].summary && ev[0].count == TGL_NOTIFY_QUEUE + 4);

    /* read elsewhere purges the event, and a deletion too */
    feed(msg(200, 5000, 0, 500, "a"), pts++, NULL);
    feed(msg(201, 5000, 0, 501, "b"), pts++, NULL);
    {
        tgl_value *u = vobj("updateReadHistoryInbox", "peer", vobj("peerUser", "user_id", tgl_v_int(5000), END),
                            "max_id", tgl_v_int(200), "still_unread_count", tgl_v_int(1), "pts", tgl_v_int(pts++),
                            "pts_count", tgl_v_int(1), END);
        apply(vobj("updateShort", "update", u, "date", tgl_v_int(1), END));
    }
    CHECK(tgl_chats_notify_pending(g_s) == 1);
    {
        tgl_value *ids = tgl_v_vector();
        tgl_value *u;
        CHECK(tgl_v_push(ids, tgl_v_int(201)) == TGL_OK);
        u = vobj("updateDeleteMessages", "messages", ids, "pts", tgl_v_int(pts++), "pts_count", tgl_v_int(1), END);
        apply(vobj("updateShort", "update", u, "date", tgl_v_int(1), END));
    }
    CHECK(tgl_chats_notify_pending(g_s) == 0);
    feed(msg(150, 5000, 0, 502, "old"), pts++, NULL);                      /* already read when it arrives: id <= read_in */
    CHECK(tgl_chats_notify_pending(g_s) == 0);

    /* clear drops everything, including the ring */
    feed(msg(300, 5000, 0, 600, "secret"), pts++, vec1(user(5000, "Ann", 1, 0)));
    CHECK(tgl_chats_notify_pending(g_s) == 1);
    tgl_chats_clear(g_s);
    CHECK(tgl_chats_notify_pending(g_s) == 0 && tgl_chats_notify_take(g_s, ev, TGL_NOTIFY_SUMMARY_AFTER) == 0);
    teardown();
}


/* BUG HUNT "no notification once the app is closed": each rule that could silence everything, one by one. A conversation left open
 * must not suppress or consume an event (the UI marks it read only while the app is active), and a default "muted" must only
 * apply to its own class and only while it lasts. */
static void set_mute(const char *notify_peer, int user, int has_mute, int until, int pts)
{
    tgl_value *np = user ? vobj("notifyPeer", "peer", vobj("peerUser", "user_id", tgl_v_int(user), END), END)
                         : vobj(notify_peer, END);
    tgl_value *st = has_mute ? vobj("peerNotifySettings", "mute_until", tgl_v_int(until), END) : vobj("peerNotifySettings", END);
    tgl_value *u = vobj("updateNotifySettings", "peer", np, "notify_settings", st, END);
    (void)pts;
    apply(vobj("updateShort", "update", u, "date", tgl_v_int(1), END));
}

static void test_notify_rules(void)
{
    tgl_notify_event ev[TGL_NOTIFY_SUMMARY_AFTER];
    int pts = 10, now = (int)time(NULL);
    setup();
    feed(msg(1, 5000, 0, 100, "seed"), pts++, vec1(user(5000, "Ann", 1, 0)));
    feed(msg(2, 5001, 0, 100, "seed"), pts++, vec1(user(5001, "Bob", 1, 0)));
    tgl_chats_test_arm(g_s);
    /* 1. the chat is open (left open when the app went to background): the event is still produced and the message stays unread */
    CHECK(tgl_chats_open(g_s, U(5000)) == TGL_OK);
    feed(msg(3, 5000, 0, 101, "while open"), pts++, NULL);
    CHECK(tgl_chats_notify_pending(g_s) == 1);
    CHECK(tgl_chats_notify_take(g_s, ev, TGL_NOTIFY_SUMMARY_AFTER) == 1 && strcmp(ev[0].text, "while open") == 0);
    /* 2. a default that mutes users silences users, whatever its value is in the past or not set */
    set_mute("notifyUsers", 0, 1, now + 3600, pts++);
    feed(msg(4, 5001, 0, 102, "muted by default"), pts++, NULL);
    CHECK(tgl_chats_notify_pending(g_s) == 0);
    set_mute("notifyUsers", 0, 1, now - 10, pts++);                       /* expired */
    feed(msg(5, 5001, 0, 103, "expired"), pts++, NULL);
    CHECK(tgl_chats_notify_pending(g_s) == 1);
    (void)tgl_chats_notify_take(g_s, ev, TGL_NOTIFY_SUMMARY_AFTER);
    set_mute("notifyUsers", 0, 0, 0, pts++);                              /* no mute_until at all: not muted */
    feed(msg(6, 5001, 0, 104, "unset"), pts++, NULL);
    CHECK(tgl_chats_notify_pending(g_s) == 1);
    (void)tgl_chats_notify_take(g_s, ev, TGL_NOTIFY_SUMMARY_AFTER);
    /* 3. another class (groups) muted does not touch users; a chat's own "not muted" beats a muted default */
    set_mute("notifyChats", 0, 1, now + 3600, pts++);
    feed(msg(7, 5001, 0, 105, "users unaffected"), pts++, NULL);
    CHECK(tgl_chats_notify_pending(g_s) == 1);
    (void)tgl_chats_notify_take(g_s, ev, TGL_NOTIFY_SUMMARY_AFTER);
    set_mute("notifyUsers", 0, 1, now + 3600, pts++);
    set_mute(NULL, 5001, 1, 0, pts++);
    feed(msg(8, 5001, 0, 106, "own override"), pts++, NULL);
    CHECK(tgl_chats_notify_pending(g_s) == 1);
    (void)tgl_chats_notify_take(g_s, ev, TGL_NOTIFY_SUMMARY_AFTER);
    {
        unsigned st[TGL_NSTAT_COUNT];                                     /* the diagnostics counters saw all of it */
        tgl_chats_notify_stats_take(g_s, st);
        CHECK(st[TGL_NSTAT_QUEUED] == 5 && st[TGL_NSTAT_MUTED] == 1 && st[TGL_NSTAT_EARLY] == 2);
        tgl_chats_notify_stats_take(g_s, st);
        CHECK(st[TGL_NSTAT_QUEUED] == 0 && st[TGL_NSTAT_MUTED] == 0);     /* take resets */
    }
    teardown();
}

/* Shared media: a hostile Message never crashes the parser or gets listed, and the lists ignore a chat that is not theirs. */
static void test_shared_bounds(void)
{
    tgl_shared_state st;
    tgl_shared_item it;
    tgl_message_view v;
    tgl_media_ref ref;
    tgl_peer p = { TGL_PEER_USER, 12345 };
    size_t at = 0;
    int c;
    setup();
    CHECK(tgl_chats_shared_state(g_s, p, TGL_SHARED_MEDIA, &st) == 0 && st.total == -1);
    CHECK(tgl_chats_shared_load(g_s, p, TGL_SHARED_MEDIA, 0) == TGL_ERR_ARG);          /* a chat the store does not know */
    CHECK(tgl_chats_shared_counters(g_s, p) == TGL_ERR_ARG);
    for (c = -1; c <= TGL_SHARED_CATS; c++) {
        CHECK(tgl_chats_shared_at(g_s, p, c, 0, &it) == 0);
        CHECK(tgl_chats_shared_load(g_s, p, c, 1) == TGL_ERR_ARG);
    }
    CHECK(tgl_chats_shared_index(g_s, p, 1, &at) == 0);
    CHECK(tgl_chats_message_at(g_s, TGL_SHARED_BASE, &v) == 0);
    CHECK(tgl_chats_message_at(g_s, TGL_SHARED_BASE + (size_t)TGL_SHARED_CATS * TGL_SHARED_MAX + 7, &v) == 0);
    CHECK(tgl_chats_message_at(g_s, (size_t)-1, &v) == 0);
    CHECK(tgl_chats_message_photo(g_s, TGL_SHARED_BASE + 5, 100, 100, &ref, NULL, NULL) == TGL_ERR_ARG);
    CHECK(tgl_chats_message_voice(g_s, (size_t)-1, &ref) == TGL_ERR_ARG);
    CHECK(tgl_chats_message_video_thumb(g_s, TGL_SHARED_BASE, &ref) == TGL_ERR_ARG);
    tgl_chats_shared_close(g_s, p);
    teardown();
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    load_schema();
    test_empty();
    test_updates_offline();
    test_utf16_limit();
    test_hostile_updates();
    test_stress_and_caps();
    test_min_users();
    test_saved_messages();
    test_shared_bounds();
    test_snapshot();
    test_photo_snapshot();
    test_snapshot_v3();
    test_snapshot_v4_voice();
    test_snapshot_v6_video();
    test_snapshot_v11_files();
    test_snapshot_v7_sticker();
    test_snapshot_v8_archive();
    test_snapshot_v19_threads();
    test_jpeg_sanitize();
    test_photo_pending_and_snapshot();
    test_snapshot_old_versions();
    test_reply_pending();
    test_album_snapshot();
    test_deleted_events();
    test_saved_rules();
    test_notify_events();
    test_notify_rules();
    tgl_schema_free(S);
    free(g_schema_text);
    printf("chats tests passed\n");
    return 0;
}
