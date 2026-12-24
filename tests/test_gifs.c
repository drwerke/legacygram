/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Offline tests of sending GIFs (core/tgl_gifs.c, tgl_chats_gifs.inc): parsing GIF documents (hostile values too), the query
 * rules, rights, a pending GIF (view, snapshot) and updateSavedGifs. Server behaviour is in tests/test_gifs.py. */
#include "tgl_gifs.h"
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

static tgl_peer P(tgl_peer_type t, int64_t id) { tgl_peer p; p.type = t; p.id = id; return p; }
static void apply(tgl_value *u) { tgl_chats_on_update(g_s, u); tgl_value_free(u); }
static tgl_value *attr_sticker(void)
{
    return vobj("documentAttributeSticker", "alt", tgl_v_str("x"), "stickerset", vobj("inputStickerSetEmpty", END), END);
}

static tgl_value *video_attr(int w, int h)
{
    return vobj("documentAttributeVideo", "duration", tgl_v_double(2.5), "w", tgl_v_int(w), "h", tgl_v_int(h), END);
}

/* A document with the given attributes and one stripped (nstripped bytes) and one real thumbnail. */
static tgl_value *doc(int64_t id, const char *mime, int64_t size, int dc, size_t nref, size_t nstripped, const char *ttype,
                      tgl_value *a1, tgl_value *a2)
{
    static uint8_t big[2048];
    tgl_value *thumbs = tgl_v_vector(), *attrs = tgl_v_vector();
    big[0] = 1; big[1] = 40; big[2] = 40;
    CHECK(tgl_v_push(thumbs, vobj("photoStrippedSize", "type", tgl_v_str("i"), "bytes", tgl_v_bytes(big, nstripped), END)) == TGL_OK);
    CHECK(tgl_v_push(thumbs, vobj("photoSize", "type", tgl_v_str(ttype), "w", tgl_v_int(320), "h", tgl_v_int(240),
                                  "size", tgl_v_int(900), END)) == TGL_OK);
    if (a1) CHECK(tgl_v_push(attrs, a1) == TGL_OK);
    if (a2) CHECK(tgl_v_push(attrs, a2) == TGL_OK);
    return vobj("document", "id", tgl_v_int(id), "access_hash", tgl_v_int(9), "file_reference", tgl_v_bytes(big, nref),
                "date", tgl_v_int(1), "mime_type", tgl_v_str(mime), "size", tgl_v_int(size), "thumbs", thumbs,
                "dc_id", tgl_v_int(dc), "attributes", attrs, END);
}

static int parse(tgl_value *d, tgl_gif_doc *out)
{
    int ok = tgl_chats_x_gif_doc(d, out);
    tgl_value_free(d);
    return ok;
}

static tgl_value *anim(void) { return vobj("documentAttributeAnimated", END); }

static void test_parse(void)
{
    tgl_gif_doc d;
    CHECK(parse(doc(5, "video/mp4", 5000, 2, 3, 40, "m", anim(), video_attr(320, 240)), &d));
    CHECK(d.mp4 == 1 && d.doc.id == 5 && d.doc.w == 320 && d.doc.h == 240 && d.doc.dc == 2 && d.doc.size == 5000);
    CHECK(d.nthumb == 40 && strcmp(d.doc.thumb_type, "m") == 0 && d.doc.file_ref_len == 3);
    CHECK(parse(doc(6, "image/gif", 5000, 2, 3, 40, "m", vobj("documentAttributeImageSize", "w", tgl_v_int(10), "h", tgl_v_int(20), END), NULL), &d));
    CHECK(d.mp4 == 0 && d.doc.w == 10 && d.doc.h == 20);
    /* not animations */
    CHECK(!parse(doc(5, "video/mp4", 5000, 2, 3, 40, "m", video_attr(3, 3), NULL), &d));
    CHECK(!parse(doc(5, "video/webm", 5000, 2, 3, 40, "m", anim(), video_attr(3, 3)), &d));
    CHECK(!parse(doc(5, "image/jpeg", 5000, 2, 3, 40, "m", anim(), NULL), &d));
    CHECK(!parse(doc(5, "video/mp4", 5000, 2, 3, 40, "m", anim(), attr_sticker()), &d));
    /* hostile values */
    CHECK(!parse(doc(0, "video/mp4", 5000, 2, 3, 40, "m", anim(), video_attr(3, 3)), &d));
    CHECK(!parse(doc(5, "video/mp4", 0, 2, 3, 40, "m", anim(), video_attr(3, 3)), &d));
    CHECK(!parse(doc(5, "video/mp4", -1, 2, 3, 40, "m", anim(), video_attr(3, 3)), &d));
    CHECK(!parse(doc(5, "video/mp4", (int64_t)1 << 40, 2, 3, 40, "m", anim(), video_attr(3, 3)), &d));
    CHECK(!parse(doc(5, "video/mp4", 5000, 0, 3, 40, "m", anim(), video_attr(3, 3)), &d));
    CHECK(!parse(doc(5, "video/mp4", 5000, 99, 3, 40, "m", anim(), video_attr(3, 3)), &d));
    CHECK(!parse(doc(5, "video/mp4", 5000, 2, 1000, 40, "m", anim(), video_attr(3, 3)), &d));
    CHECK(parse(doc(5, "video/mp4", 5000, 2, 3, 2000, "\x01x", anim(), video_attr(-1, 1 << 20)), &d));
    CHECK(d.nthumb == 0 && d.doc.thumb_type[0] == 0 && d.doc.w == 0 && d.doc.h == 0);
}

static void group(int64_t id, const char *banned)
{
    tgl_value *r = vobj("chatBannedRights", "until_date", tgl_v_int(0), END), *c;
    if (banned) CHECK(tgl_v_set(r, banned, tgl_v_bool(1)) == TGL_OK);
    c = vobj("channel", "id", tgl_v_int(id), "access_hash", tgl_v_int(1), "title", tgl_v_str("g"), "megagroup", tgl_v_bool(1),
             "photo", vobj("chatPhotoEmpty", END), "date", tgl_v_int(1), "default_banned_rights", r, END);
    tgl_chats_x_merge_chat(g_s, c);
    tgl_value_free(c);
}

static void test_rights_and_pending(void)
{
    static const char *const banned[] = { "send_gifs", "send_media", "send_stickers" };
    tgl_gif_doc d;
    tgl_dialog_view dv;
    tgl_message_view v;
    tgl_gifs *g;
    int64_t local;
    unsigned rev, q, q2;
    uint8_t *blob = NULL;
    size_t n = 0;
    int i;
    setup();
    g = tgl_gifs_new(g_s);
    CHECK(g != NULL);
    CHECK(parse(doc(5, "video/mp4", 5000, 2, 3, 40, "m", anim(), video_attr(320, 240)), &d));
    CHECK(tgl_chats_send_gif_begin(g_s, &d, 0, NULL) == TGL_ERR_ARG);             /* no chat open */
    for (i = 0; i < 3; i++) {
        group(70 + i, banned[i]);
        CHECK(tgl_chats_peer_info(g_s, P(TGL_PEER_CHANNEL, 70 + i), &dv));
        CHECK(dv.can_gifs == (i == 2));
        CHECK(tgl_chats_open(g_s, P(TGL_PEER_CHANNEL, 70 + i)) == TGL_OK);
        local = tgl_chats_send_gif_begin(g_s, &d, 0, NULL);
        CHECK(i == 2 ? local > 0 : local == TGL_CHATS_ERR_RIGHTS);
        if (local > 0) CHECK(tgl_chats_send_discard(g_s, local) == TGL_OK);
    }
    local = tgl_chats_send_gif_begin(g_s, &d, 7, "r1");
    CHECK(local > 0 && tgl_chats_message_count(g_s) == 1);
    CHECK(tgl_chats_message_at(g_s, 0, &v));
    CHECK(v.kind == TGL_MSG_GIF && v.has_gif && v.send_state == TGL_SEND_PENDING && v.local_id == local && v.gif_id == 5);
    CHECK(v.video_w == 320 && v.video_thumb_len == 40 && !v.gif_savable);
    CHECK(tgl_chats_send_gif_begin(g_s, &d, 7, "0123456789012345678901234567890123456789012345678901234567890123456789") == TGL_ERR_ARG);
    CHECK(tgl_chats_send_discard(g_s, local) == TGL_OK);
    local = tgl_chats_send_gif_begin(g_s, &d, 7, "r1");
    CHECK(tgl_chats_export(g_s, &blob, &n) == TGL_OK);               /* memory only, like a pending sticker */
    tgl_gifs_free(g);
    teardown();
    setup();
    g = tgl_gifs_new(g_s);
    CHECK(tgl_chats_import(g_s, blob, n) == TGL_OK);
    free(blob);
    group(72, NULL);
    CHECK(tgl_chats_open(g_s, P(TGL_PEER_CHANNEL, 72)) == TGL_OK && tgl_chats_message_count(g_s) == 0);

    /* the query: trimmed, two characters at least, the same one keeps its number */
    q = tgl_gifs_query(g, P(TGL_PEER_CHANNEL, 72), "  a ");
    CHECK(q && tgl_gifs_searched(g) && tgl_gifs_complete(g));
    CHECK(tgl_gifs_search(g, q, 0) == TGL_OK);                       /* nothing asked (no server here) */
    q2 = tgl_gifs_query(g, P(TGL_PEER_CHANNEL, 72), "\xc3\xa9t\xc3\xa9");
    CHECK(q2 != q && !tgl_gifs_searched(g));
    CHECK(tgl_gifs_query(g, P(TGL_PEER_CHANNEL, 72), " \xc3\xa9t\xc3\xa9\n") == q2);
    CHECK(tgl_gifs_query(g, P(TGL_PEER_CHANNEL, 71), "\xc3\xa9t\xc3\xa9") != q2);
    CHECK(tgl_gifs_search(g, q, 0) == TGL_OK);                       /* an old number does nothing */
    CHECK(strcmp(tgl_gifs_bot_name(g), "gif") == 0);                 /* no configuration yet */
    CHECK(tgl_gifs_saved_stale(g) && !tgl_gifs_saved_loaded(g));

    rev = tgl_gifs_rev(g);
    apply(vobj("updateShort", "update", vobj("updateSavedGifs", END), "date", tgl_v_int(1), END));
    CHECK(tgl_gifs_rev(g) != rev);
    CHECK(tgl_gifs_send_begin(g, TGL_GIFS_SAVED, 5) == TGL_ERR_ARG);
    tgl_gifs_free(g);
    teardown();
}

int main(void)
{
    load_schema();
    test_parse();
    test_rights_and_pending();
    tgl_schema_free(S);
    free(g_schema_text);
    puts("test_gifs: ok");
    return 0;
}
