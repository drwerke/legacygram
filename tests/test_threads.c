/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* core/tgl_chats_thread.c: the messageReplies of a message, counting, the thread of a reply header, the snapshot form. */
#include "tgl_chats_thread_int.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check_fail(int line, const char *expr)
{
    fprintf(stderr, "FAIL test_threads.c:%d: %s\n", line, expr);
    exit(1);
}
#define CHECK(c) do { if (!(c)) check_fail(__LINE__, #c); } while (0)

static tgl_schema *S;

static void load_schema(void)
{
    char err[200], *text;
    size_t n;
    FILE *f = fopen("schema/api.tl", "rb");
    CHECK(f && fseek(f, 0, SEEK_END) == 0);
    n = (size_t)ftell(f);
    CHECK(fseek(f, 0, SEEK_SET) == 0);
    text = calloc(1, n + 1);
    CHECK(text && fread(text, 1, n, f) == n);
    fclose(f);
    S = tgl_schema_parse(text, n, err, sizeof err);
    CHECK(S != NULL);
    free(text);
}

static tgl_value *vobj(const char *name, ...)
{
    va_list ap;
    tgl_value *o = tgl_v_object(S, name);
    const char *k;
    CHECK(o != NULL);
    va_start(ap, name);
    while ((k = va_arg(ap, const char *)) != NULL) {
        tgl_value *v = va_arg(ap, tgl_value *);
        CHECK(v && tgl_v_set(o, k, v) == TGL_OK);
    }
    va_end(ap);
    return o;
}
#define END ((const char *)NULL)

static tgl_value *vec(void) { tgl_value *v = tgl_v_vector(); CHECK(v != NULL); return v; }
static tgl_value *chan(int64_t id) { return vobj("peerChannel", "channel_id", tgl_v_int(id), END); }
static tgl_value *user(int64_t id) { return vobj("peerUser", "user_id", tgl_v_int(id), END); }
static void add(tgl_value *v, tgl_value *x) { CHECK(x && tgl_v_push(v, x) == TGL_OK); }
static void set(tgl_value *o, const char *k, int64_t v) { CHECK(tgl_v_set(o, k, tgl_v_int(v)) == TGL_OK); }

static tgl_value *replies(int comments, int count, int64_t channel)
{
    tgl_value *o = vobj("messageReplies", "replies", tgl_v_int(count), "replies_pts", tgl_v_int(1), END);
    if (comments)
        CHECK(tgl_v_set(o, "comments", tgl_v_bool(1)) == TGL_OK);
    if (channel)
        set(o, "channel_id", channel);
    return o;
}

static void test_parse(void)
{
    tgl_value *v, *f;
    tgl_replies *r;
    int i;
    CHECK(!tgl_replies_parse(NULL));
    v = user(1); CHECK(!tgl_replies_parse(v)); tgl_value_free(v);
    v = replies(1, 0, 900);                                    /* a post nobody commented yet: shown */
    r = tgl_replies_parse(v);
    CHECK(r && r->comments && r->count == 0 && r->channel_id == 900 && !tgl_replies_unread(r));
    free(r); tgl_value_free(v);
    v = replies(1, 4, 0); CHECK(!tgl_replies_parse(v)); tgl_value_free(v);       /* comments without a group: hidden */
    v = replies(1, 4, -5); CHECK(!tgl_replies_parse(v)); tgl_value_free(v);
    v = replies(0, 0, 0); CHECK(!tgl_replies_parse(v)); tgl_value_free(v);
    v = replies(0, -7, 0); CHECK(!tgl_replies_parse(v)); tgl_value_free(v);
    v = replies(0, 3, 0); r = tgl_replies_parse(v); CHECK(r && !r->comments && r->count == 3 && !r->channel_id); free(r); tgl_value_free(v);
    v = replies(1, 9, 900);
    f = vec();
    add(f, chan(3)); add(f, user(-1));
    for (i = 0; i < 40; i++)
        add(f, user(100 + i));
    CHECK(tgl_v_set(v, "recent_repliers", f) == TGL_OK);
    set(v, "max_id", 50); set(v, "read_max_id", 40);
    r = tgl_replies_parse(v);
    CHECK(r && r->n_faces == 3 && r->face[0].type == TGL_PEER_CHANNEL && r->face[1].id == 100 && r->face[2].id == 101);
    CHECK(tgl_replies_unread(r) && r->max_id == 50);
    free(r); tgl_value_free(v);
    v = replies(1, 9, 900); set(v, "max_id", -3); set(v, "read_max_id", 0x7fffffff);
    r = tgl_replies_parse(v);
    CHECK(r && r->max_id == 0 && r->read_max == 0);
    free(r); tgl_value_free(v);
}

static void test_count(void)
{
    tgl_replies a, b;
    tgl_peer u1 = { TGL_PEER_USER, 1 }, u2 = { TGL_PEER_USER, 2 }, u3 = { TGL_PEER_USER, 3 }, u4 = { TGL_PEER_USER, 4 };
    tgl_peer none = { TGL_PEER_NONE, 0 };
    memset(&a, 0, sizeof a);
    CHECK(tgl_replies_add(&a, 10, u1) && !tgl_replies_add(&a, 10, u2) && !tgl_replies_add(&a, 9, u2) && a.count == 1);
    CHECK(tgl_replies_add(&a, 11, u2) && tgl_replies_add(&a, 12, u3) && tgl_replies_add(&a, 13, u4));
    CHECK(a.count == 4 && a.n_faces == 3 && a.face[0].id == 4 && a.face[1].id == 3 && a.face[2].id == 2);
    CHECK(tgl_replies_add(&a, 14, u2) && a.face[0].id == 2 && a.face[1].id == 4 && a.face[2].id == 3);
    CHECK(tgl_replies_add(&a, 15, none) && a.count == 6 && a.face[0].id == 2);
    CHECK(!tgl_replies_add(&a, 0, u1) && !tgl_replies_add(NULL, 99, u1));
    memset(&b, 0, sizeof b);
    a.read_max = 12;
    b.read_max = 3;
    tgl_replies_keep(&b, &a);
    CHECK(b.read_max == 12);
    tgl_replies_keep(&a, NULL);
    tgl_replies_keep(NULL, &a);
}

static void test_top(void)
{
    tgl_peer g = { TGL_PEER_CHANNEL, 7 };
    tgl_value *h = vobj("messageReplyHeader", END);
    CHECK(tgl_thread_top(h, g) == 0 && tgl_thread_top(NULL, g) == 0);
    set(h, "reply_to_msg_id", 5);
    CHECK(tgl_thread_top(h, g) == 5);
    set(h, "reply_to_top_id", 3);
    CHECK(tgl_thread_top(h, g) == 3);
    CHECK(tgl_v_set(h, "reply_to_peer_id", chan(7)) == TGL_OK);
    CHECK(tgl_thread_top(h, g) == 3);
    CHECK(tgl_v_set(h, "reply_to_peer_id", chan(8)) == TGL_OK);
    CHECK(tgl_thread_top(h, g) == 0);
    tgl_value_free(h);
}

static void test_pack(void)
{
    tgl_replies r, *q;
    uint8_t b[64], t[64];
    size_t n, i;
    unsigned seed = 1;
    int bad, round;
    memset(&r, 0, sizeof r);
    r.comments = 1; r.count = 12; r.max_id = 90; r.read_max = 80; r.channel_id = 900; r.n_faces = 3;
    for (i = 0; i < 3; i++) {
        r.face[i].type = TGL_PEER_USER;
        r.face[i].id = (int64_t)i + 1;
    }
    CHECK(tgl_replies_pack(NULL, b) == 0);
    n = tgl_replies_pack(&r, NULL);
    CHECK(n > 0 && n <= sizeof b && tgl_replies_pack(&r, b) == n);
    q = tgl_replies_unpack(b, n, &bad);
    CHECK(q && !bad && q->count == 12 && q->read_max == 80 && q->channel_id == 900 && q->n_faces == 3 && q->face[2].id == 3);
    free(q);
    CHECK(!tgl_replies_unpack(b, 0, &bad) && !bad);
    for (i = 1; i < n; i++) {                              /* every truncation is refused */
        CHECK(!tgl_replies_unpack(b, i, &bad) && bad);
    }
    memcpy(t, b, n); t[n] = 0;
    CHECK(!tgl_replies_unpack(t, n + 1, &bad) && bad);
    memcpy(t, b, n); t[0] = 2; CHECK(!tgl_replies_unpack(t, n, &bad) && bad);
    memcpy(t, b, n); t[0] = 0; CHECK(!tgl_replies_unpack(t, n, &bad) && bad);        /* a group without comments */
    memcpy(t, b, n); t[1] = 4; CHECK(!tgl_replies_unpack(t, n, &bad) && bad);
    memcpy(t, b, n); t[5] = 0x80; CHECK(!tgl_replies_unpack(t, n, &bad) && bad);
    memcpy(t, b, n); t[22] = 9; CHECK(!tgl_replies_unpack(t, n, &bad) && bad);
    for (round = 0; round < 20000; round++) {
        uint8_t *m = malloc(n);                            /* exact size: the sanitizer sees any overrun */
        CHECK(m != NULL);
        memcpy(m, b, n);
        for (i = 0; i < 3; i++) {
            seed = seed * 1103515245u + 12345u;
            m[(seed >> 8) % n] = (uint8_t)seed;
        }
        q = tgl_replies_unpack(m, n, &bad);
        if (q)
            CHECK(q->n_faces <= TGL_THREAD_FACES && q->count >= 0 && q->max_id >= 0);
        free(q);
        free(m);
    }
}

int main(void)
{
    load_schema();
    test_parse();
    test_count();
    test_top();
    test_pack();
    tgl_schema_free(S);
    printf("test_threads: all passed\n");
    return 0;
}
