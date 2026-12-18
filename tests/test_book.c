/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Offline tests for core/tgl_book.c: normalisation, dedupe, diff against the saved state, the sealed state blob (also
 * truncated and bit-flipped ones) and the guarantee that preparing a sync never touches the network. The client is logged in
 * (preloaded state/key) but its server does not exist. Server behaviour (batches, retry, flood, delete) is covered by
 * tests/test_chats.py. All numbers and names are invented. */
#include "tgl_book.h"
#include "tgl_cache.h"
#include "tgl_crypto.h"
#include "tgl_tl.h"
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

/* ---- a state blob built by hand, independent of the exporter (format: see tgl_book.c) ---- */
typedef struct { const char *ph; int64_t uid; int was; const char *first, *last; } ent;

static void put32(uint8_t *p, uint32_t v) { int i; for (i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void put64(uint8_t *p, uint64_t v) { int i; for (i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i)); }

static void hash_of(const char *f, const char *l, uint8_t out[16])
{
    tgl_slice sl[3];
    uint8_t d[32], z = 0;
    sl[0].p = f; sl[0].n = strlen(f); sl[1].p = &z; sl[1].n = 1; sl[2].p = l; sl[2].n = strlen(l);
    CHECK(tgl_sha256(sl, 3, d) == TGL_OK);
    memcpy(out, d, 16);
}

static uint8_t *mkblob(const ent *e, size_t n, size_t *len)
{
    size_t i, pos = 24;
    uint8_t *b = malloc(24 + n * 40 + 1);
    CHECK(b != NULL);
    memcpy(b, "LGB1", 4); put32(b + 4, 1);
    b[8] = 0; b[9] = b[10] = b[11] = 0;
    put64(b + 12, SELF); put32(b + 20, (uint32_t)n);
    for (i = 0; i < n; i++) {
        size_t pl = strlen(e[i].ph);
        put64(b + pos, (uint64_t)e[i].uid); pos += 8;
        b[pos++] = (uint8_t)e[i].was; b[pos++] = (uint8_t)pl;
        memcpy(b + pos, e[i].ph, pl); pos += pl;
        hash_of(e[i].first, e[i].last, b + pos); pos += 16;
    }
    *len = pos;
    return b;
}

static void test_normalize(void)
{
    char o[32];
    CHECK(tgl_book_normalize_phone("+39 (333) 123-4567", o, sizeof o) == 12 && !strcmp(o, "+393331234567"));
    CHECK(tgl_book_normalize_phone("333.123.4567", o, sizeof o) == 10 && !strcmp(o, "3331234567"));     /* no country code guessed */
    CHECK(tgl_book_normalize_phone("  00 39 333 1234567 ", o, sizeof o) == 14 && !strcmp(o, "00393331234567"));
    CHECK(tgl_book_normalize_phone("+39 +333 1234567", o, sizeof o) == 12 && !strcmp(o, "+393331234567"));      /* inner '+' = separator */
    CHECK(tgl_book_normalize_phone("\xc2\xa0" "3331234567", o, sizeof o) == 10 && !strcmp(o, "3331234567"));     /* NBSP */
    CHECK(tgl_book_normalize_phone("1234", o, sizeof o) == -1 && o[0] == 0);                  /* too short */
    CHECK(tgl_book_normalize_phone("12345", o, sizeof o) == 5);
    CHECK(tgl_book_normalize_phone("1234567890123456", o, sizeof o) == -1);                   /* 16 digits */
    CHECK(tgl_book_normalize_phone("123456789012345", o, sizeof o) == 15);
    CHECK(tgl_book_normalize_phone("1-800-FLOWERS", o, sizeof o) == -1);
    CHECK(tgl_book_normalize_phone("", o, sizeof o) == -1 && tgl_book_normalize_phone(NULL, o, sizeof o) == -1);
    CHECK(tgl_book_normalize_phone("+", o, sizeof o) == -1);
    CHECK(tgl_book_normalize_phone("3331234567", o, 8) == -1);                                /* buffer too small */
}

static tgl_book *newbook(void)
{
    tgl_book *b = tgl_book_new(g_s);
    CHECK(b != NULL);
    return b;
}

static void test_prepare(void)
{
    tgl_book *b;
    tgl_book_info i;
    tgl_book_progress p;
    tgl_book_contact in[] = {
        { "+39 333 100 0001", "Anna", "Rossi" },
        { "393331000001", "Anna", "Duplicate" },          /* same digits: dropped, the first wins */
        { "333-100-0002", NULL, NULL },                    /* nameless: its number is the name */
        { "12", "Short", "" },                             /* invalid */
        { "call me", "Letters", "" },                      /* invalid */
        { "3331000003", "\xff\xfe bad utf8", "" },        /* invalid UTF-8 name: falls back to the number */
        { NULL, "NoPhone", "" },                           /* NULL phone: invalid, no crash */
    };
    setup();
    b = newbook();
    CHECK(tgl_book_prepare(b, in, 7, &i) == TGL_OK);
    CHECK(i.input == 7 && i.invalid == 3 && i.duplicates == 1 && i.over_cap == 0 && i.total == 3 && i.unchanged == 0 && i.to_send == 3);
    tgl_book_get_progress(b, &p);
    CHECK(p.status == TGL_BOOK_RUNNING && p.total == 3 && p.sent == 0 && !p.done && p.uploaded == 0);
    /* nothing was sent: the dead server was never contacted and the state did not change */
    CHECK(tgl_book_rev(b) == 0);
    /* a step with an unreachable server fails cleanly, keeps the work and does not change the state */
    CHECK(tgl_book_step(b) < 0);
    tgl_book_get_progress(b, &p);
    CHECK(p.status == TGL_BOOK_ERROR && p.error < 0 && p.sent == 0 && p.total == 3 && p.uploaded == 0);
    CHECK(tgl_book_step(b) < 0);                                 /* repeating is allowed and equally harmless */
    tgl_book_cancel(b);
    tgl_book_get_progress(b, &p);
    CHECK(p.status == TGL_BOOK_IDLE);
    CHECK(tgl_book_step(b) == TGL_OK);                           /* nothing prepared: nothing to do, no network */
    /* empty input */
    CHECK(tgl_book_prepare(b, NULL, 0, &i) == TGL_OK && i.to_send == 0 && i.total == 0);
    tgl_book_get_progress(b, &p);
    CHECK(p.status == TGL_BOOK_IDLE && p.done);
    CHECK(tgl_book_prepare(b, NULL, 3, &i) == TGL_ERR_ARG);
    CHECK(tgl_book_prepare(NULL, in, 1, &i) == TGL_ERR_ARG);
    tgl_book_free(b);
    teardown();
}

static void test_cap(void)
{
    tgl_book *b;
    tgl_book_info i;
    size_t n = 5200, k;
    tgl_book_contact *in = calloc(n, sizeof *in);
    char (*ph)[16] = calloc(n, 16);
    CHECK(in && ph);
    for (k = 0; k < n; k++) {
        snprintf(ph[k], 16, "39333%07u", (unsigned)(2000000 + k));
        in[k].phone = ph[k]; in[k].first = "N"; in[k].last = "";
    }
    setup();
    b = newbook();
    CHECK(tgl_book_prepare(b, in, n, &i) == TGL_OK);
    CHECK(i.input == n && i.total == TGL_BOOK_MAX_ENTRIES && i.to_send == TGL_BOOK_MAX_ENTRIES && i.over_cap == n - TGL_BOOK_MAX_ENTRIES);
    tgl_book_free(b);
    teardown();
    free(in); free(ph);
}

static void test_diff(void)
{
    tgl_book *b;
    tgl_book_info i;
    tgl_book_progress p;
    uint8_t *blob;
    size_t bl;
    ent st[] = {
        { "393331000001", 501, 0, "Anna", "Rossi" },
        { "393331000002", 0, 0, "Bruno", "" },
        { "393331000003", 503, 1, "Carla", "Neri" },
    };
    tgl_book_contact in[] = {
        { "+393331000001", "Anna", "Rossi" },             /* unchanged */
        { "393331000002", "Bruno", "Verdi" },             /* renamed */
        { "393331000003", "Carla", "Neri" },              /* unchanged */
        { "393331000004", "Dino", "" },                   /* new */
    };
    setup();
    b = newbook();
    blob = mkblob(st, 3, &bl);
    CHECK(tgl_book_import(b, blob, bl) == TGL_OK);
    tgl_book_get_progress(b, &p);
    CHECK(p.uploaded == 3 && p.uploaded_matched == 2 && p.status == TGL_BOOK_IDLE);
    CHECK(tgl_book_prepare(b, in, 4, &i) == TGL_OK);
    CHECK(i.total == 4 && i.unchanged == 2 && i.to_send == 2);
    /* the same address book without the entries that disappeared: they stay in the state (never deleted by a sync) */
    CHECK(tgl_book_prepare(b, in + 3, 1, &i) == TGL_OK && i.unchanged == 0 && i.to_send == 1);
    tgl_book_get_progress(b, &p);
    CHECK(p.uploaded == 3);
    /* nothing to do when all is known */
    CHECK(tgl_book_prepare(b, in, 1, &i) == TGL_OK && i.unchanged == 1 && i.to_send == 0);
    tgl_book_get_progress(b, &p);
    CHECK(p.done && p.status == TGL_BOOK_IDLE);
    /* unmatched numbers can be made eligible again */
    CHECK(tgl_book_forget_unmatched(b) == 1);
    CHECK(tgl_book_prepare(b, in, 2, &i) == TGL_OK && i.unchanged == 1 && i.to_send == 1);
    /* a pending delete blocks a new sync */
    CHECK(tgl_book_delete_begin(b, 0) == TGL_OK);
    tgl_book_get_progress(b, &p);
    CHECK(p.delete_pending && p.deleting && p.total == 1);     /* the pre-existing contact (503) is forgotten, not removed */
    CHECK(tgl_book_prepare(b, in, 1, &i) == TGL_ERR_ARG);
    tgl_book_delete_abort(b);
    CHECK(tgl_book_prepare(b, in, 1, &i) == TGL_OK);
    free(blob);
    tgl_book_free(b);
    teardown();
}

static void test_blob(void)
{
    tgl_book *b, *b2;
    ent st[] = {
        { "393331000001", 501, 0, "Anna", "Rossi" },
        { "393331000002", 0, 0, "Bruno", "" },
        { "393331000003", 503, 1, "Carla", "Neri" },
    };
    uint8_t *blob, *e1 = NULL, *bad, *box = NULL, *box2 = NULL;
    size_t bl, n1 = 0, i, bn = 0, bn2 = 0;
    uint8_t key[32], key2[32];
    int bit;
    setup();
    memset(key, 7, 32); memset(key2, 8, 32);
    blob = mkblob(st, 3, &bl);
    b = newbook();
    CHECK(tgl_book_import(b, blob, bl) == TGL_OK);
    CHECK(tgl_book_import(b, blob, bl) == TGL_ERR_ARG);                  /* only into an empty book */
    CHECK(tgl_book_export(b, &e1, &n1) == TGL_OK && n1 == bl && memcmp(e1, blob, bl) == 0);   /* byte-exact round trip */
    free(e1);
    /* sealed: never in clear */
    CHECK(tgl_book_export_sealed(b, key, &box, &bn) == TGL_OK && bn == bl + TGL_CACHE_OVERHEAD);
    for (i = 0; i + 12 <= bn; i++)
        CHECK(memcmp(box + i, "393331000001", 12) != 0);
    b2 = newbook();
    CHECK(tgl_book_import_sealed(b2, key2, box, bn) == TGL_ERR_SECURITY);   /* wrong key */
    CHECK(tgl_book_import_sealed(b2, key, box, bn) == TGL_OK);
    CHECK(tgl_book_export_sealed(b2, key, &box2, &bn2) == TGL_OK && bn2 == bn);
    free(box2);
    /* every truncation and every flipped bit of the sealed box fails closed */
    for (i = 0; i < bn; i++) {
        tgl_book *t = newbook();
        CHECK(tgl_book_import_sealed(t, key, box, i) != TGL_OK);
        tgl_book_free(t);
    }
    bad = malloc(bn);
    CHECK(bad != NULL);
    for (i = 0; i < bn; i++)
        for (bit = 0; bit < 8; bit++) {
            tgl_book *t = newbook();
            memcpy(bad, box, bn);
            bad[i] ^= (uint8_t)(1u << bit);
            CHECK(tgl_book_import_sealed(t, key, bad, bn) != TGL_OK);
            tgl_book_free(t);
        }
    free(bad);
    free(box);
    /* the plaintext parser on its own (the seal is not there to hide parser bugs): truncations, flips, never a crash;
     * anything accepted must export again as a valid blob */
    for (i = 0; i < bl; i++) {
        tgl_book *t = newbook();
        CHECK(tgl_book_import(t, blob, i) != TGL_OK);
        tgl_book_free(t);
    }
    bad = malloc(bl + 1);
    CHECK(bad != NULL);
    for (i = 0; i < bl; i++)
        for (bit = 0; bit < 8; bit++) {
            tgl_book *t = newbook();
            memcpy(bad, blob, bl);
            bad[i] ^= (uint8_t)(1u << bit);
            if (tgl_book_import(t, bad, bl) == TGL_OK) {
                uint8_t *x = NULL;
                size_t xn = 0;
                CHECK(tgl_book_export(t, &x, &xn) == TGL_OK);       /* e.g. a flipped name hash or uid: still well formed */
                free(x);
            } else {
                tgl_book_progress p;
                tgl_book_get_progress(t, &p);
                CHECK(p.uploaded == 0 && !p.delete_pending);        /* rejected: still empty */
            }
            tgl_book_free(t);
        }
    /* trailing byte, wrong magic/version, other account, bad counts, unsorted, non-digits */
    {
        tgl_book *t = newbook();
        memcpy(bad, blob, bl); bad[bl] = 0;
        CHECK(tgl_book_import(t, bad, bl + 1) == TGL_ERR_PROTO);
        memcpy(bad, blob, bl); bad[0] = 'X';
        CHECK(tgl_book_import(t, bad, bl) == TGL_ERR_PROTO);
        memcpy(bad, blob, bl); put64(bad + 12, SELF + 1);
        CHECK(tgl_book_import(t, bad, bl) == TGL_ERR_ARG);
        memcpy(bad, blob, bl); bad[8] = 1;                                   /* the test environment is not ours */
        CHECK(tgl_book_import(t, bad, bl) == TGL_ERR_ARG);
        memcpy(bad, blob, bl); put32(bad + 20, 0xffffffffu);
        CHECK(tgl_book_import(t, bad, bl) == TGL_ERR_PROTO);
        memcpy(bad, blob, bl); put32(bad + 20, 2);
        CHECK(tgl_book_import(t, bad, bl) == TGL_ERR_PROTO);                 /* count smaller than the data: trailing bytes */
        memcpy(bad, blob, bl); bad[24 + 10] = 'x';                           /* a letter inside the phone */
        CHECK(tgl_book_import(t, bad, bl) == TGL_ERR_PROTO);
        memcpy(bad, blob, bl); bad[9] = 0; bad[10] = 1;                      /* reset requested without a pending delete */
        CHECK(tgl_book_import(t, bad, bl) == TGL_ERR_PROTO);
        CHECK(tgl_book_import(t, NULL, 5) == TGL_ERR_ARG);
        tgl_book_free(t);
    }
    {   /* unsorted / duplicate phones */
        ent un[] = { { "393331000002", 0, 0, "B", "" }, { "393331000001", 0, 0, "A", "" } };
        ent du[] = { { "393331000001", 0, 0, "A", "" }, { "393331000001", 0, 0, "B", "" } };
        size_t ul;
        uint8_t *u = mkblob(un, 2, &ul);
        tgl_book *t = newbook();
        CHECK(tgl_book_import(t, u, ul) == TGL_ERR_PROTO);
        free(u);
        u = mkblob(du, 2, &ul);
        CHECK(tgl_book_import(t, u, ul) == TGL_ERR_PROTO);
        free(u);
        tgl_book_free(t);
    }
    {   /* a pending delete survives the blob */
        tgl_book_progress p;
        uint8_t *x = NULL;
        size_t xn = 0;
        tgl_book *t = newbook();
        CHECK(tgl_book_import(t, blob, bl) == TGL_OK && tgl_book_delete_begin(t, 1) == TGL_OK);
        CHECK(tgl_book_export(t, &x, &xn) == TGL_OK);
        tgl_book_free(t);
        t = newbook();
        CHECK(tgl_book_import(t, x, xn) == TGL_OK);
        tgl_book_get_progress(t, &p);
        CHECK(p.delete_pending && !p.deleting && p.status == TGL_BOOK_IDLE && p.uploaded == 2);
        free(x);
        tgl_book_free(t);
    }
    free(bad);
    free(blob);
    tgl_book_free(b); tgl_book_free(b2);
    teardown();
}

static void test_clear(void)
{
    tgl_book *b = NULL;
    tgl_book_info i;
    tgl_book_progress p;
    tgl_book_contact in[] = { { "393331000009", "Zed", "" } };
    setup();
    b = newbook();
    CHECK(tgl_book_prepare(b, in, 1, &i) == TGL_OK && i.to_send == 1);
    tgl_book_clear(b);
    tgl_book_get_progress(b, &p);
    CHECK(p.status == TGL_BOOK_IDLE && p.total == 0 && !p.done);
    CHECK(tgl_book_step(b) == TGL_OK);
    CHECK(tgl_book_delete_begin(b, 0) == TGL_ERR_ARG);             /* nothing uploaded */
    tgl_book_free(b);
    teardown();
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    load_schema();
    test_normalize();
    test_prepare();
    test_cap();
    test_diff();
    test_blob();
    test_clear();
    tgl_schema_free(S);
    free(g_schema_text);
    printf("book tests passed\n");
    return 0;
}
