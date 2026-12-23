/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Offline tests for core/tgl_stickers.c and the sticker side of the chat store: parsing sticker documents, the cache blob (with
 * hostile input) and a pending sticker (view, snapshot). Server behaviour is in tests/test_chats.py (sticker_* scenarios). */
#include "tgl_chats.h"
#include "tgl_chats_int.h"
#include "tgl_tl.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static tgl_value *attr_sticker(const char *alt, int mask)
{
    tgl_value *a = vobj("documentAttributeSticker", "alt", tgl_v_str(alt),
                        "stickerset", vobj("inputStickerSetID", "id", tgl_v_int(55), "access_hash", tgl_v_int(66), END), END);
    if (mask) CHECK(tgl_v_set(a, "mask", tgl_v_bool(1)) == TGL_OK);
    return a;
}

static tgl_value *document(int64_t id, const char *mime, tgl_value *attr)
{
    tgl_value *thumbs = tgl_v_vector();
    CHECK(tgl_v_push(thumbs, vobj("photoSize", "type", tgl_v_str("m"), "w", tgl_v_int(128), "h", tgl_v_int(128),
                                  "size", tgl_v_int(900), END)) == TGL_OK);
    return vobj("document", "id", tgl_v_int(id), "access_hash", tgl_v_int(9), "file_reference", tgl_v_bytes("ref", 3), "date", tgl_v_int(1),
                "mime_type", tgl_v_str(mime), "size", tgl_v_int(1234), "thumbs", thumbs, "dc_id", tgl_v_int(2),
                "attributes", vec1(attr), END);
}

static void test_parse(void)
{
    static const struct { const char *mime; int kind; } M[] = { { "image/webp", 1 }, { "application/x-tgsticker", 2 }, { "video/webm", 3 }, { "image/png", 0 } };
    tgl_sticker_doc d;
    tgl_value *v;
    size_t i;
    for (i = 0; i < 4; i++) {
        v = document(100 + (int64_t)i, M[i].mime, attr_sticker("x", 0));
        CHECK(tgl_chats_x_sticker_doc(v, &d));
        CHECK(d.id == 100 + (int64_t)i && d.access_hash == 9 && d.kind == M[i].kind && d.set_id == 55 && d.set_hash == 66 && d.dc == 2 &&
              d.size == 1234 && d.file_ref_len == 3 && strcmp(d.thumb_type, "m") == 0 && strcmp(d.alt, "x") == 0 && !d.mask);
        tgl_value_free(v);
    }
    v = document(1, "image/webp", attr_sticker("x", 1));
    CHECK(tgl_chats_x_sticker_doc(v, &d) && d.mask);
    tgl_value_free(v);
    /* a custom emoji and a plain file are not stickers */
    v = document(1, "image/webp", vobj("documentAttributeCustomEmoji", "alt", tgl_v_str("x"),
                                       "stickerset", vobj("inputStickerSetEmpty", END), END));
    CHECK(!tgl_chats_x_sticker_doc(v, &d));
    tgl_value_free(v);
    v = document(1, "image/webp", vobj("documentAttributeFilename", "file_name", tgl_v_str("a.webp"), END));
    CHECK(!tgl_chats_x_sticker_doc(v, &d));
    tgl_value_free(v);
    CHECK(!tgl_chats_x_sticker_doc(NULL, &d));
}

static void test_blob(void)
{
    /* magic, version, list known with one set (no cover), recents and favourites empty */
    static const uint8_t head[] = { 0x54, 0x4c, 0x53, 0x54, 1, 0, 0, 0 };
    uint8_t blob[256], *out = NULL;
    size_t n = 0, on = 0, i;
    tgl_stickers *l = tgl_stickers_new(g_s);
    tgl_sticker_set_view v;
    int k;
    CHECK(l != NULL);
#define PUT(x, bytes) do { uint64_t x_ = (uint64_t)(x); for (k = 0; k < (bytes); k++) blob[n++] = (uint8_t)(x_ >> (8 * k)); } while (0)
    memcpy(blob, head, sizeof head); n = sizeof head;
    PUT(1, 1); PUT(777, 8); PUT(1, 2);
    PUT(1001, 8); PUT(5, 8); PUT(3, 4); PUT(2, 4); PUT(0, 1); PUT(0, 4); PUT(0, 1);
    PUT(4, 1); memcpy(blob + n, "Cats", 4); n += 4;
    PUT(1, 1); blob[n++] = 'c';
    PUT(0, 1);
    PUT(1, 1); PUT(2, 8); PUT(0, 2);
    PUT(1, 1); PUT(3, 8); PUT(0, 2);
    CHECK(tgl_stickers_import(l, blob, n) == TGL_OK);
    CHECK(tgl_stickers_sets_loaded(l) && tgl_stickers_set_count(l) == 1 && tgl_stickers_set_at(l, 0, &v));
    CHECK(v.id == 1001 && v.count == 2 && !v.loaded && strcmp(v.title, "Cats") == 0);
    CHECK(tgl_stickers_import(l, blob, n) == TGL_ERR_ARG);              /* only into an empty library */
    CHECK(tgl_stickers_export(l, &out, &on) == TGL_OK && on == n && memcmp(out, blob, n) == 0);
    free(out);
    for (i = 0; i < n; i++) {                                           /* truncated: refused, nothing kept */
        uint8_t *t = malloc(i ? i : 1);
        tgl_stickers_clear(l);
        memcpy(t, blob, i);
        CHECK(tgl_stickers_import(l, t, i) != TGL_OK && tgl_stickers_set_count(l) == 0);
        free(t);
    }
    srand(7);
    for (i = 0; i < 20000; i++) {                                       /* mutations: never a crash or a leak (sanitizers) */
        uint8_t m[256];
        memcpy(m, blob, n);
        m[rand() % n] ^= (uint8_t)(1 + rand() % 255);
        m[rand() % n] = (uint8_t)rand();
        tgl_stickers_clear(l);
        (void)tgl_stickers_import(l, m, n);
    }
    tgl_stickers_free(l);
}

static void test_pending(void)
{
    tgl_sticker_doc d;
    tgl_message_view v;
    tgl_value *users = vec1(user(5001, "Ann", 1, 0)), *doc = document(42, "image/webp", attr_sticker("x", 0));
    uint8_t *a = NULL, *b = NULL;
    size_t an = 0, bn = 0;
    int64_t id;
    apply(upd_new(msg(1, 5001, 0, 100, "hi"), 1, users));
    CHECK(tgl_chats_open(g_s, U(5001)) == TGL_OK);
    CHECK(tgl_chats_x_sticker_doc(doc, &d));
    CHECK(tgl_chats_export(g_s, &a, &an) == TGL_OK);
    id = tgl_chats_send_sticker_begin(g_s, &d);
    CHECK(id > 0 && tgl_chats_send_set_reply(g_s, id, 1) == TGL_OK);
    CHECK(tgl_chats_message_at(g_s, tgl_chats_message_count(g_s) - 1, &v));
    CHECK(v.kind == TGL_MSG_STICKER && v.has_sticker && v.sticker_id == 42 && v.id == 0 && v.send_state == TGL_SEND_PENDING &&
          v.reply_to_id == 1 && strcmp(v.media_name, "x") == 0);
    CHECK(!tgl_chats_send_progress(g_s, id, NULL, NULL));               /* one call sends it, like a text message */
    CHECK(tgl_chats_send_perform(g_s, id) != TGL_OK);                   /* nobody listens */
    CHECK(tgl_chats_message_at(g_s, tgl_chats_message_count(g_s) - 1, &v) && v.send_state == TGL_SEND_FAILED);
    CHECK(tgl_chats_export(g_s, &b, &bn) == TGL_OK);
    CHECK(an > 16 && bn == an);                                         /* the snapshot does not hold it (no format change) */
    {
        tgl_chats *t = tgl_chats_new(g_c);
        CHECK(t && tgl_chats_import(t, b, bn) == TGL_OK);
        tgl_chats_free(t);
    }
    CHECK(tgl_chats_send_discard(g_s, id) == TGL_OK);
    CHECK(tgl_chats_send_sticker_begin(g_s, NULL) == TGL_ERR_ARG);
    tgl_value_free(doc);
    free(a); free(b);
}

int main(void)
{
    load_schema();
    setup();
    test_parse();
    test_blob();
    test_pending();
    teardown();
    tgl_schema_free(S);
    free(g_schema_text);
    printf("stickers: ok\n");
    return 0;
}
