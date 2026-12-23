/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Offline tests for core/tgl_chats.c: the client is logged in (preloaded state/key) but its server does not exist, so
 * every network call must fail cleanly while updates are applied locally. Server-side behaviour (paging, pts gaps,
 * sync, sending, races) is covered by tests/test_chats.py against a fake server written from the Telegram docs. */
#include "tgl_chats.h"
#include "tgl_chats_more.h"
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

/* ---- typing ---- */
static void typing_in(const char *ctor, const char *idname, int64_t id, int64_t from, const char *action)
{
    tgl_value *a = strncmp(action, "sendMessageUpload", 17) == 0 ? vobj(action, "progress", tgl_v_int(0), END) : vobj(action, END);
    tgl_value *u = from ? vobj(ctor, idname, tgl_v_int(id), "from_id", vobj("peerUser", "user_id", tgl_v_int(from), END), "action", a, END)
                        : vobj(ctor, idname, tgl_v_int(id), "action", a, END);
    apply(vobj("updateShort", "update", u, "date", tgl_v_int(1), END));
}

static void test_typing(void)
{
    tgl_typing_view v;
    tgl_peer peers[4], g = P(TGL_PEER_GROUP, 70);
    unsigned rev;
    setup();
    apply(upd_new(msg(10, 5000, 0, 1000, "hi"), 0, vec1(user(5000, "Anna", 1, 0))));
    apply(upd_new(msg(11, 5001, 0, 1001, "yo"), 0, vec1(user(5001, "Bruno", 1, 0))));
    rev = tgl_chats_more_rev(g_s);
    CHECK(!tgl_chats_typing(g_s, U(5000), &v));
    typing_in("updateUserTyping", "user_id", 5000, 0, "sendMessageTypingAction");
    CHECK(tgl_chats_more_rev(g_s) != rev);
    CHECK(tgl_chats_typing(g_s, U(5000), &v) && v.count == 1 && v.action == TGL_TYPING_TEXT && !strcmp(v.name, ""));
    CHECK(v.left_ms > 5000 && v.left_ms <= TGL_TYPING_TTL_MS);
    CHECK(tgl_chats_typing_peers(g_s, peers, 4) == 1 && peers[0].id == 5000);
    apply(upd_new(msg(12, 5000, 0, 1002, "done"), 0, NULL));          /* the message ends it */
    CHECK(!tgl_chats_typing(g_s, U(5000), &v));
    typing_in("updateChatUserTyping", "chat_id", 70, 5000, "sendMessageRecordAudioAction");
    CHECK(tgl_chats_typing(g_s, g, &v) && v.action == TGL_TYPING_REC_VOICE && !strcmp(v.name, "Anna"));
    typing_in("updateChatUserTyping", "chat_id", 70, 5001, "sendMessageUploadPhotoAction");
    CHECK(tgl_chats_typing(g_s, g, &v) && v.count == 2 && !strcmp(v.name, "Bruno") && v.action == TGL_TYPING_SEND_PHOTO);
    typing_in("updateChatUserTyping", "chat_id", 70, 5001, "sendMessageCancelAction");
    CHECK(tgl_chats_typing(g_s, g, &v) && v.count == 1);
    typing_in("updateChatUserTyping", "chat_id", 70, SELF, "sendMessageTypingAction");
    CHECK(tgl_chats_typing(g_s, g, &v) && v.count == 1);              /* our own other device is not shown */
    typing_in("updateChannelUserTyping", "channel_id", 90, 5000, "sendMessageChooseStickerAction");
    CHECK(!tgl_chats_typing(g_s, P(TGL_PEER_CHANNEL, 90), &v));
    tgl_chats_clear(g_s);
    CHECK(tgl_chats_typing_peers(g_s, peers, 4) == 0);
    teardown();
}

/* ---- drafts ---- */
static void draft_in(int64_t user_id, const char *text, int reply, int date)
{
    tgl_value *d;
    if (!text)
        d = vobj("draftMessageEmpty", "date", tgl_v_int(date), END);
    else if (reply)
        d = vobj("draftMessage", "reply_to", vobj("inputReplyToMessage", "reply_to_msg_id", tgl_v_int(reply), END), "message", tgl_v_str(text),
                 "date", tgl_v_int(date), END);
    else
        d = vobj("draftMessage", "message", tgl_v_str(text), "date", tgl_v_int(date), END);
    apply(vobj("updateShort", "update", vobj("updateDraftMessage", "peer", vobj("peerUser", "user_id", tgl_v_int(user_id), END), "draft", d, END),
               "date", tgl_v_int(1), END));
}

static void test_drafts(void)
{
    tgl_draft_view v;
    tgl_chats *other;
    uint8_t *snap = NULL;
    size_t n = 0, i;
    char big[5000];
    unsigned rev, crev;
    setup();
    apply(upd_new(msg(10, 5000, 0, 1000, "hi"), 0, vec1(user(5000, "Anna", 1, 0))));
    CHECK(!tgl_chats_draft(g_s, U(5000), &v));
    CHECK(tgl_chats_set_draft(g_s, U(999), "x", 0) == TGL_ERR_ARG);
    CHECK(tgl_chats_set_draft(g_s, U(5000), "bad \xff", 0) == TGL_ERR_ARG);
    CHECK(tgl_chats_set_draft(g_s, U(5000), "  \n ", 0) == TGL_OK && tgl_chats_draft_count(g_s) == 0);
    rev = tgl_chats_more_rev(g_s);
    crev = tgl_chats_cache_rev(g_s);
    CHECK(tgl_chats_set_draft(g_s, U(5000), "half a thought", 10) == TGL_OK);
    CHECK(tgl_chats_more_rev(g_s) != rev && tgl_chats_cache_rev(g_s) != crev);
    CHECK(tgl_chats_draft(g_s, U(5000), &v) && !strcmp(v.text, "half a thought") && v.reply_id == 10 && v.unsynced);
    CHECK(tgl_chats_needs_sync(g_s));
    rev = tgl_chats_more_rev(g_s);
    CHECK(tgl_chats_set_draft(g_s, U(5000), "half a thought", 10) == TGL_OK && tgl_chats_more_rev(g_s) == rev);
    draft_in(5000, "from the other phone", 0, 2000000000);           /* ours is not on the server yet: it stays */
    CHECK(tgl_chats_draft(g_s, U(5000), &v) && !strcmp(v.text, "half a thought"));
    /* the snapshot keeps drafts */
    CHECK(tgl_chats_export(g_s, &snap, &n) == TGL_OK);
    other = tgl_chats_new(g_c);
    CHECK(tgl_chats_import(other, snap, n) == TGL_OK);
    CHECK(tgl_chats_draft(other, U(5000), &v) && !strcmp(v.text, "half a thought") && v.reply_id == 10 && v.unsynced);
    tgl_chats_free(other);
    for (i = 8; i < n; i += 7) {                                     /* hostile bytes never crash */
        other = tgl_chats_new(g_c);
        snap[i] ^= 0x5a;
        (void)tgl_chats_import(other, snap, n);
        snap[i] ^= 0x5a;
        tgl_chats_free(other);
    }
    free(snap);
    /* sending replaces the draft */
    CHECK(tgl_chats_open(g_s, U(5000)) == TGL_OK && tgl_chats_send_begin(g_s, "sent") > 0);
    CHECK(!tgl_chats_draft(g_s, U(5000), &v) && tgl_chats_draft_count(g_s) == 0);
    tgl_chats_clear(g_s);
    apply(upd_new(msg(10, 5000, 0, 1000, "hi"), 0, vec1(user(5000, "Anna", 1, 0))));
    /* with nothing waiting, the other devices are followed */
    draft_in(5000, "typed elsewhere", 7, 100);
    CHECK(tgl_chats_draft(g_s, U(5000), &v) && !strcmp(v.text, "typed elsewhere") && v.reply_id == 7 && !v.unsynced);
    CHECK(!tgl_chats_needs_sync(g_s) || !v.unsynced);
    draft_in(5000, NULL, 0, 101);
    CHECK(!tgl_chats_draft(g_s, U(5000), &v));
    memset(big, 'a', sizeof big - 1);
    big[sizeof big - 1] = 0;
    CHECK(tgl_chats_set_draft(g_s, U(5000), big, 0) == TGL_OK && tgl_chats_draft(g_s, U(5000), &v) &&
          strlen(v.text) == TGL_CHATS_MAX_TEXT);
    teardown();
}

/* ---- pinned chats, unread mark ---- */
static tgl_value *dpeer(int64_t user_id)
{
    return vobj("dialogPeer", "peer", vobj("peerUser", "user_id", tgl_v_int(user_id), END), END);
}

/* The rows themselves need a dialog page: the fake-server scenarios cover them. Here: updates for chats without a row, and errors. */
static void test_pins(void)
{
    tgl_pin_view pv;
    setup();
    apply(upd_new(msg(10, 5000, 0, 1000, "a"), 0, vec1(user(5000, "Anna", 1, 0))));
    apply(vobj("updateShort", "update", vobj("updateDialogPinned", "pinned", tgl_v_bool(1), "peer", dpeer(5000), END), "date", tgl_v_int(1), END));
    apply(vobj("updateShort", "update", vobj("updatePinnedDialogs", "order", vec1(dpeer(5001)), END), "date", tgl_v_int(1), END));
    apply(vobj("updateShort", "update", vobj("updateDialogUnreadMark", "unread", tgl_v_bool(1), "peer", dpeer(5000), END),
               "date", tgl_v_int(1), END));
    CHECK(tgl_chats_needs_sync(g_s));                                /* a chat of the order is unknown: ask */
    CHECK(tgl_chats_can_pin(g_s, U(5000)) && !tgl_chats_can_pin(g_s, U(999)));
    CHECK(tgl_chats_pin_count(g_s, U(5000)) == 0 && !tgl_chats_pin_at(g_s, U(5000), 0, &pv) && !tgl_chats_pins_hidden(g_s, U(5000)));
    tgl_chats_hide_pins(g_s, U(5000));                               /* nothing loaded: nothing to hide */
    CHECK(tgl_chats_set_pinned(g_s, U(999), 1) == TGL_ERR_ARG && tgl_chats_set_unread(g_s, U(999), 1) == TGL_ERR_ARG);
    teardown();
}

/* ---- search, the window around a message ---- */
static void test_search_offline(void)
{
    tgl_hit_view h;
    tgl_peer none = { TGL_PEER_NONE, 0 };
    char big[600];
    setup();
    apply(upd_new(msg(10, 5000, 0, 1000, "a"), 0, vec1(user(5000, "Anna", 1, 0))));
    memset(big, 'a', sizeof big - 1);
    big[sizeof big - 1] = 0;
    CHECK(tgl_chats_search(g_s, none, "") == TGL_ERR_ARG && tgl_chats_search(g_s, none, big) == TGL_ERR_ARG);
    CHECK(tgl_chats_search(g_s, none, "bad \xff") == TGL_ERR_ARG && tgl_chats_search(g_s, U(999), "x") == TGL_ERR_ARG);
    CHECK(tgl_chats_search_more(g_s) == TGL_ERR_ARG && tgl_chats_search_count(g_s) == 0 && !tgl_chats_search_at(g_s, 0, &h));
    CHECK(tgl_chats_search_wait(g_s) == 0 && !tgl_chats_search_has_more(g_s));
    tgl_chats_search_clear(g_s);
    CHECK(tgl_chats_jump(g_s, 5) == TGL_ERR_ARG && !tgl_chats_history_detached(g_s));     /* no chat open */
    CHECK(tgl_chats_open(g_s, U(5000)) == TGL_OK);
    CHECK(tgl_chats_jump(g_s, 0) == TGL_ERR_ARG && tgl_chats_load_newer(g_s) == TGL_OK && tgl_chats_latest(g_s) == TGL_OK);
    teardown();
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    load_schema();
    test_typing();
    test_drafts();
    test_pins();
    test_search_offline();
    tgl_schema_free(S);
    free(g_schema_text);
    printf("more tests passed\n");
    return 0;
}
