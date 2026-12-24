/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Unit tests of core/tgl_reactn.c (the store's rules: tests/test_reactn.py). */
#include "tgl_reactn.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static tgl_schema *S;

static tgl_value *obj(const char *n) { tgl_value *v = tgl_v_object(S, n); CHECK(v != NULL); return v; }
static void set(tgl_value *o, const char *k, tgl_value *v) { CHECK(tgl_v_set(o, k, v) == TGL_OK); }

static tgl_value *emoji(const char *e, size_t n)
{
    tgl_value *r = obj("reactionEmoji");
    set(r, "emoticon", tgl_v_bytes((const uint8_t *)e, n));
    return r;
}

static tgl_value *reactor(int64_t uid, int date, tgl_value *rx)
{
    tgl_value *o = obj("messagePeerReaction"), *p = obj("peerUser");
    set(p, "user_id", tgl_v_int(uid));
    set(o, "unread", tgl_v_bool(1));
    set(o, "peer_id", p);
    set(o, "date", tgl_v_int(date));
    set(o, "reaction", rx);
    return o;
}

int main(void)
{
    char err[200], big[100];
    FILE *f = fopen("schema/api.tl", "rb");
    char *txt;
    long len, total = 0;
    tgl_rn_settings st;
    tgl_rn_item it[4];
    tgl_rn_ring ring;
    tgl_rn_key k;
    tgl_value *v, *vec, *res, *c;
    size_t n, i;
    if (!f) return 1;
    fseek(f, 0, SEEK_END); len = ftell(f); fseek(f, 0, SEEK_SET);
    txt = malloc((size_t)len);
    if (!txt || fread(txt, 1, (size_t)len, f) != (size_t)len) return 1;
    fclose(f);
    S = tgl_schema_parse(txt, (size_t)len, err, sizeof err);
    if (!S) return 1;

    tgl_reactn_settings_default(&st);
    CHECK(st.from == TGL_RN_CONTACTS && st.previews && !st.silent);
    CHECK(!tgl_reactn_settings_parse(NULL, &st) && st.from == TGL_RN_CONTACTS);
    v = obj("reactionsNotifySettings");
    set(v, "sound", obj("notificationSoundNone"));
    set(v, "show_previews", tgl_v_bool(0));
    CHECK(tgl_reactn_settings_parse(v, &st) && st.from == TGL_RN_NOBODY && !st.previews && st.silent);
    set(v, "messages_notify_from", obj("reactionNotificationsFromAll"));
    CHECK(tgl_reactn_settings_parse(v, &st) && st.from == TGL_RN_ALL);
    tgl_value_free(v);

    /* hostile: a NUL or an overlong emoji, no date, a wrong object, more entries than we take, absurd counts */
    CHECK(tgl_reactn_recent(NULL, it, 4, &total) == 0 && total == 0);
    memset(big, 'x', sizeof big);
    v = obj("messageReactions");
    vec = tgl_v_vector();
    res = tgl_v_vector();
    tgl_v_push(vec, reactor(1, 10, emoji("a\0b", 3)));
    tgl_v_push(vec, reactor(2, 10, emoji(big, sizeof big)));
    tgl_v_push(vec, reactor(3, 0, emoji("x", 1)));
    tgl_v_push(vec, reactor(-4, 10, emoji("x", 1)));
    tgl_v_push(vec, obj("reactionPaid"));
    tgl_v_push(vec, tgl_v_int(7));
    for (i = 0; i < 40; i++)
        tgl_v_push(vec, reactor(100 + (int64_t)i, 10, emoji("x", 1)));
    c = obj("reactionCount");
    set(c, "reaction", emoji("x", 1));
    set(c, "count", tgl_v_int(2000000000));
    tgl_v_push(res, c);
    set(v, "results", res);
    set(v, "recent_reactions", vec);
    n = tgl_reactn_recent(v, it, 4, &total);
    CHECK(n == 4 && it[0].who_id == 100 && it[0].unread && !it[0].my && it[0].kind == TGL_REACT_UNICODE && total == 1000000);
    CHECK(tgl_reactn_count_of(v, &it[0]) == 1000000);
    it[1] = it[0];
    it[1].emoji[0] = 'y';
    CHECK(tgl_reactn_count_of(v, &it[1]) == 0 && tgl_reactn_hash(&it[0]) != tgl_reactn_hash(&it[1]));
    tgl_value_free(v);

    memset(&ring, 0, sizeof ring);
    memset(&k, 0, sizeof k);
    for (i = 0; i < TGL_RN_RING + 1; i++) {
        k.msg = (int)i;
        CHECK(tgl_reactn_ring_add(&ring, &k) == 1);
    }
    CHECK(tgl_reactn_ring_add(&ring, &k) == 0);
    k.msg = 0;                                              /* the oldest was forgotten */
    CHECK(tgl_reactn_ring_add(&ring, &k) == 1);
    k.rx = 5;
    CHECK(tgl_reactn_ring_add(&ring, &k) == 1);

    tgl_schema_free(S);
    free(txt);
    printf("reactn: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
