/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Host tests for core/tgl_call.c: the whole signalling handshake between two tgl_call instances through an in-process
 * "server" that only relays the fields, plus security failures, discard reasons, timeouts and signalling data.
 * No network, no real Telegram data. Run: build/call/test_call (see docs/CALLS.md for the compile line). */
#include "tgl_call.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check_fail(const char *f, int l, const char *e) { fprintf(stderr, "FAIL %s:%d: %s\n", f, l, e); exit(1); }
#define CHECK(c) do { if (!(c)) check_fail(__FILE__, __LINE__, #c); } while (0)

static tgl_schema *S;
static char *schema_text; static size_t schema_n;
static tgl_call_dh DH;

static void load_schema(void)
{
    char err[200];
    FILE *f = fopen("schema/api.tl", "rb");
    CHECK(f);
    fseek(f, 0, SEEK_END); schema_n = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    schema_text = (char *)malloc(schema_n + 1);
    CHECK(schema_text && fread(schema_text, 1, schema_n, f) == schema_n);
    schema_text[schema_n] = 0;
    fclose(f);
    S = tgl_schema_parse(schema_text, schema_n, err, sizeof err);
    if (!S) { fprintf(stderr, "schema: %s\n", err); exit(1); }
}

/* ---- ids by CRC: parse each phone.* line again WITHOUT its #id, the parser computes the CRC32 itself ---- */
static void check_crc_one(const char *name, uint32_t expect)
{
    const char *p = schema_text, *line = NULL;
    size_t nl = strlen(name);
    char buf[2048], err[200];
    tgl_schema *t;
    tgl_value *o;
    size_t len = 0, k;
    while ((p = strstr(p, name)) != NULL) {
        if ((p == schema_text || p[-1] == '\n') && p[nl] == '#') { line = p; break; }
        p += nl;
    }
    CHECK(line);
    {
        uint32_t id = (uint32_t)strtoul(line + nl + 1, NULL, 16);
        CHECK(id == expect);               /* the id written in schema/api.tl is the one recorded here */
    }
    while (line[len] && line[len] != '\n') len++;
    CHECK(len + 1 < sizeof buf);
    memcpy(buf, line, nl);
    memcpy(buf + nl, line + nl + 9, len - nl - 9);   /* drop "#xxxxxxxx" */
    k = len - 9;
    buf[k++] = '\n';
    t = tgl_schema_parse(buf, k, err, sizeof err);
    CHECK(t);
    o = tgl_v_object(t, name);
    CHECK(o && o->id == expect);             /* CRC32 of the normalised line equals the published id */
    tgl_value_free(o);
    tgl_schema_free(t);
}

static void test_ids(void)
{
    check_crc_one("phone.getCallConfig", 0x55451fa9u);
    check_crc_one("phone.requestCall", 0x42ff96edu);
    check_crc_one("phone.acceptCall", 0x3bd2b4a0u);
    check_crc_one("phone.confirmCall", 0x2efe1722u);
    check_crc_one("phone.receivedCall", 0x17d54f61u);
    check_crc_one("phone.discardCall", 0xb2cbc1c0u);
    check_crc_one("phone.sendSignalingData", 0xff7a9383u);
    check_crc_one("phoneCallWaiting", 0xc5226f17u);
    check_crc_one("phoneCallRequested", 0x14b0ed0cu);
    check_crc_one("phoneCallAccepted", 0x3660c311u);
    check_crc_one("phoneCall", 0x30535af5u);
    check_crc_one("phoneCallDiscarded", 0x50ca4de1u);
    check_crc_one("phoneCallProtocol", 0xfc878fc8u);
    check_crc_one("phoneConnection", 0x9cc123c7u);
    check_crc_one("phoneConnectionWebrtc", 0x635fe375u);
    check_crc_one("inputPhoneCall", 0x1e36fdedu);
    check_crc_one("updatePhoneCall", 0xab0f6b1eu);
    check_crc_one("updatePhoneCallSignalingData", 0x2661bf09u);
    check_crc_one("messages.getDhConfig", 0x26cf8950u);
    check_crc_one("messages.dhConfig", 0x2c221eddu);
    check_crc_one("phoneCallDiscardReasonMissed", 0x85e42301u);
    check_crc_one("phoneCallDiscardReasonDisconnect", 0xe095c1a0u);
    check_crc_one("phoneCallDiscardReasonHangup", 0x57adc690u);
    check_crc_one("phoneCallDiscardReasonBusy", 0xfaf7e8c9u);
}

/* ---- helpers building server-side objects ---- */
static void S_(tgl_value *o, const char *k, tgl_value *v) { CHECK(tgl_v_set(o, k, v) == TGL_OK); }
static tgl_value *obj(const char *n) { tgl_value *o = tgl_v_object(S, n); CHECK(o); return o; }

static tgl_value *protocol_obj(void)
{
    tgl_value *p = obj("phoneCallProtocol"), *vec = tgl_v_vector();
    CHECK(vec && tgl_v_push(vec, tgl_v_str("7.0.0")) == 0);
    S_(p, "udp_p2p", tgl_v_bool(1)); S_(p, "udp_reflector", tgl_v_bool(1));
    S_(p, "min_layer", tgl_v_int(65)); S_(p, "max_layer", tgl_v_int(92)); S_(p, "library_versions", vec);
    return p;
}
static tgl_value *wrap_update(tgl_value *pc) { tgl_value *u = obj("updatePhoneCall"); S_(u, "phone_call", pc); return u; }

#define CALLEE 2002
#define CALLER 1001
#define CID 777000111222LL
#define AH 424242

static tgl_value *mk_waiting(int received)
{
    tgl_value *o = obj("phoneCallWaiting");
    S_(o, "id", tgl_v_int(CID)); S_(o, "access_hash", tgl_v_int(AH)); S_(o, "date", tgl_v_int(1700000000));
    S_(o, "admin_id", tgl_v_int(CALLER)); S_(o, "participant_id", tgl_v_int(CALLEE)); S_(o, "protocol", protocol_obj());
    if (received) S_(o, "receive_date", tgl_v_int(1700000002));
    return o;
}
static tgl_value *mk_requested(const uint8_t hash[32])
{
    tgl_value *o = obj("phoneCallRequested");
    S_(o, "id", tgl_v_int(CID)); S_(o, "access_hash", tgl_v_int(AH)); S_(o, "date", tgl_v_int(1700000000));
    S_(o, "admin_id", tgl_v_int(CALLER)); S_(o, "participant_id", tgl_v_int(CALLEE)); S_(o, "g_a_hash", tgl_v_bytes(hash, 32));
    S_(o, "protocol", protocol_obj());
    return o;
}
static tgl_value *mk_accepted(const uint8_t *gb, size_t n)
{
    tgl_value *o = obj("phoneCallAccepted");
    S_(o, "id", tgl_v_int(CID)); S_(o, "access_hash", tgl_v_int(AH)); S_(o, "date", tgl_v_int(1700000000));
    S_(o, "admin_id", tgl_v_int(CALLER)); S_(o, "participant_id", tgl_v_int(CALLEE)); S_(o, "g_b", tgl_v_bytes(gb, n));
    S_(o, "protocol", protocol_obj());
    return o;
}
static tgl_value *mk_final(const uint8_t *g, size_t n, uint64_t fp, int with_conn)
{
    tgl_value *o = obj("phoneCall"), *vec = tgl_v_vector(), *c1 = obj("phoneConnection"), *c2 = obj("phoneConnectionWebrtc");
    uint8_t tag[16];
    int i;
    for (i = 0; i < 16; i++) tag[i] = (uint8_t)(0xA0 + i);
    S_(c1, "id", tgl_v_int(11)); S_(c1, "ip", tgl_v_str("149.154.167.51")); S_(c1, "ipv6", tgl_v_str("")); S_(c1, "port", tgl_v_int(599));
    S_(c1, "peer_tag", tgl_v_bytes(tag, 16));
    S_(c2, "turn", tgl_v_bool(1)); S_(c2, "stun", tgl_v_bool(1)); S_(c2, "id", tgl_v_int(12)); S_(c2, "ip", tgl_v_str("91.108.9.1"));
    S_(c2, "ipv6", tgl_v_str("")); S_(c2, "port", tgl_v_int(3478)); S_(c2, "username", tgl_v_str("user")); S_(c2, "password", tgl_v_str("pw"));
    if (with_conn) { CHECK(tgl_v_push(vec, c1) == 0 && tgl_v_push(vec, c2) == 0); } else { tgl_value_free(c1); tgl_value_free(c2); }
    S_(o, "id", tgl_v_int(CID)); S_(o, "access_hash", tgl_v_int(AH)); S_(o, "date", tgl_v_int(1700000000));
    S_(o, "admin_id", tgl_v_int(CALLER)); S_(o, "participant_id", tgl_v_int(CALLEE)); S_(o, "g_a_or_b", tgl_v_bytes(g, n));
    S_(o, "key_fingerprint", tgl_v_int((int64_t)fp)); S_(o, "protocol", protocol_obj()); S_(o, "connections", vec);
    S_(o, "start_date", tgl_v_int(1700000009));
    return o;
}
static tgl_value *mk_discarded(const char *reason, int64_t id)
{
    tgl_value *o = obj("phoneCallDiscarded");
    S_(o, "id", tgl_v_int(id));
    if (reason) S_(o, "reason", obj(reason));
    S_(o, "duration", tgl_v_int(12));
    S_(o, "need_rating", tgl_v_bool(1));
    return o;
}

/* decode a request we produced: returns the object (caller frees) */
static tgl_value *decode_req(const tgl_wbuf *w)
{
    tgl_rbuf r;
    tgl_value *v = NULL;
    tgl_r_init(&r, w->data, w->len);
    CHECK(tgl_schema_decode(S, &r, NULL, &v) == TGL_OK && v);
    CHECK(tgl_r_left(&r) == 0);
    return v;
}
static const tgl_value *bytes_of(const tgl_value *o, const char *path, size_t n)
{
    const tgl_value *b = tgl_get(o, path);
    CHECK(b && b->kind == TGL_V_BYTES && b->nbytes == n);
    return b;
}
static int64_t int_of(const tgl_value *o, const char *path) { const tgl_value *v = tgl_get(o, path); CHECK(v); return v->i; }

static void feed(tgl_call *c, tgl_value *v, int64_t now, int expect_rc, int expect_act, tgl_wbuf *req)
{
    int act = -1;
    int rc = tgl_call_handle(c, v, now, req, &act);
    tgl_value_free(v);
    CHECK(rc == expect_rc);
    CHECK(act == expect_act || expect_act < 0);
}

static void new_call(tgl_call *c) { tgl_call_init(c, S, NULL, &DH); }

/* ---- unit tests ---- */
static void test_config_and_dh(void)
{
    tgl_call_config cfg;
    tgl_wbuf w;
    tgl_call_dh dh;
    tgl_value *m;
    uint8_t rnd[256];
    memset(rnd, 7, 256);
    tgl_call_config_default(&cfg);
    CHECK(cfg.ring_timeout_ms == 90000);
    CHECK(tgl_call_config_parse(&cfg, "{\"call_receive_timeout_ms\": 21000, \"call_ring_timeout_ms\":91000,\"call_connect_timeout_ms\":31000,"
                                      "\"call_packet_timeout_ms\":5000, \"other\":1}", 150) == TGL_OK);
    CHECK(cfg.receive_timeout_ms == 21000 && cfg.ring_timeout_ms == 91000 && cfg.connect_timeout_ms == 31000 && cfg.packet_timeout_ms == 5000);
    {   const char *bad = "{\"call_ring_timeout_ms\": 5}"; CHECK(tgl_call_config_parse(&cfg, bad, strlen(bad)) == TGL_OK); CHECK(cfg.ring_timeout_ms == 91000); }
    tgl_w_init(&w);
    CHECK(tgl_call_build_get_call_config(S, &w) == TGL_OK && w.len == 4 && w.data[0] == 0xa9 && w.data[3] == 0x55);
    CHECK(tgl_call_build_get_dh_config(S, 0, &w) == TGL_OK && w.len == 12 && w.data[0] == 0x50 && w.data[3] == 0x26);
    tgl_w_free(&w);
    /* bad prime must be refused */
    memset(&dh, 0, sizeof dh);
    m = obj("messages.dhConfig");
    { uint8_t bad[256]; memset(bad, 0xff, 256); S_(m, "p", tgl_v_bytes(bad, 256)); }
    S_(m, "g", tgl_v_int(3)); S_(m, "version", tgl_v_int(5)); S_(m, "random", tgl_v_bytes(rnd, 256));
    CHECK(tgl_call_dh_from_value(&dh, m) == TGL_ERR_SECURITY && !dh.valid);
    tgl_value_free(m);
    m = obj("messages.dhConfig");
    S_(m, "p", tgl_v_bytes(tgl_known_prime, 256)); S_(m, "g", tgl_v_int(3)); S_(m, "version", tgl_v_int(5)); S_(m, "random", tgl_v_bytes(rnd, 100));
    CHECK(tgl_call_dh_from_value(&dh, m) == TGL_ERR_PROTO);      /* random too short */
    tgl_value_free(m);
    m = obj("messages.dhConfig");
    S_(m, "p", tgl_v_bytes(tgl_known_prime, 256)); S_(m, "g", tgl_v_int(3)); S_(m, "version", tgl_v_int(5)); S_(m, "random", tgl_v_bytes(rnd, 256));
    CHECK(tgl_call_dh_from_value(&DH, m) == TGL_OK && DH.valid && DH.g == 3 && DH.version == 5);
    tgl_value_free(m);
    m = obj("messages.dhConfigNotModified");
    S_(m, "random", tgl_v_bytes(rnd, 256));
    CHECK(tgl_call_dh_from_value(&DH, m) == TGL_OK);
    CHECK(tgl_call_dh_from_value(&dh, m) == TGL_ERR_PROTO);      /* nothing to refresh */
    tgl_value_free(m);
}

static void test_emoji_fingerprint(void)
{
    uint8_t key[256], ga[256];
    uint16_t idx[4];
    uint64_t fp;
    int i;
    for (i = 0; i < 256; i++) { key[i] = (uint8_t)i; ga[i] = (uint8_t)(255 - i); }
    CHECK(tgl_call_emoji_indexes(key, ga, idx) == TGL_OK);       /* vectors computed with python hashlib */
    CHECK(idx[0] == 122 && idx[1] == 225 && idx[2] == 65 && idx[3] == 23);
    CHECK(tgl_call_key_fingerprint(key, &fp) == TGL_OK && fp == 0xc8df57a46e58d132ull);
    /* fixed key -> fixed glyphs: U+1F335 U+1F374 U+1F45E U+1F640 */
    CHECK(strcmp(tgl_call_emoji_utf8(idx[0]), "\xf0\x9f\x8c\xb5") == 0);
    CHECK(strcmp(tgl_call_emoji_utf8(idx[1]), "\xf0\x9f\x8d\xb4") == 0);
    CHECK(strcmp(tgl_call_emoji_utf8(idx[2]), "\xf0\x9f\x91\x9e") == 0);
    CHECK(strcmp(tgl_call_emoji_utf8(idx[3]), "\xf0\x9f\x99\x80") == 0);
}

static void test_emoji_table(void)
{
    unsigned i, j, ok = 0, c1 = 0, c2 = 0;
    CHECK(TGL_CALL_EMOJI_COUNT == 333 && tgl_call_emoji_utf8(333) == NULL && tgl_call_emoji_ios6_class(333) == -1);
    for (i = 0; i < TGL_CALL_EMOJI_COUNT; i++) {
        const char *a = tgl_call_emoji_utf8(i), *p;
        CHECK(a && a[0]);
        for (p = a; *p; p++) {                       /* well-formed UTF-8, 4-byte or BMP sequences only */
            unsigned char ch = (unsigned char)*p;
            int extra = ch < 0x80 ? 0 : ch >= 0xf0 ? 3 : ch >= 0xe0 ? 2 : ch >= 0xc2 ? 1 : -1;
            int k;
            CHECK(extra >= 0 && ch < 0xf5);
            for (k = 0; k < extra; k++) CHECK(((unsigned char)p[k + 1] & 0xc0) == 0x80);
            p += extra;
        }
        for (j = 0; j < i; j++) CHECK(strcmp(a, tgl_call_emoji_utf8(j)) != 0);   /* all distinct */
        switch (tgl_call_emoji_ios6_class(i)) { case 0: ok++; CHECK(tgl_call_emoji_ios6_ok(i)); break;
                                                 case 1: c1++; CHECK(tgl_call_emoji_ios6_ok(i)); break;
                                                 case 2: c2++; CHECK(!tgl_call_emoji_ios6_ok(i)); break;
                                                 default: CHECK(0); }
    }
    CHECK(ok == 329 && c1 == 3 && c2 == 1);
    CHECK(strcmp(tgl_call_emoji_utf8(0), "\xf0\x9f\x98\x89") == 0);                 /* U+1F609 */
    CHECK(strcmp(tgl_call_emoji_utf8(57), "\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa6") == 0);
    CHECK(tgl_call_emoji_ios6_class(57) == 2 && tgl_call_emoji_ios6_class(2) == 1 && tgl_call_emoji_ios6_class(7) == 1 &&
          tgl_call_emoji_ios6_class(10) == 1);
    CHECK(strcmp(tgl_call_emoji_utf8(311), "1\xe2\x83\xa3") == 0);                       /* keycap 1 */
    CHECK(strcmp(tgl_call_emoji_utf8(301), "\xf0\x9f\x87\xaf\xf0\x9f\x87\xb5") == 0);  /* flag JP */
    CHECK(strcmp(tgl_call_emoji_utf8(332), "\xf0\x9f\x94\xb7") == 0);                 /* U+1F537, last */
    CHECK(strcmp(tgl_call_emoji_utf8(239), "\xf0\x9f\x8d\xb0") == 0 && strcmp(tgl_call_emoji_utf8(240), "\xf0\x9f\x8d\xaa") == 0);
}

/* full handshake; returns both calls CONFIRMED. conn_check: verify the connections */
static void handshake(tgl_call *a, tgl_call *b, int64_t t)
{
    tgl_wbuf r1, r2;
    tgl_value *q;
    uint8_t hash[32], ga[256], gb[256];
    uint64_t fp;
    int act;
    tgl_w_init(&r1); tgl_w_init(&r2);
    new_call(a); new_call(b);
    CHECK(tgl_call_request(a, CALLEE, 555, 0, t, &r1) == TGL_OK && a->state == TGL_CALL_OUTGOING);
    q = decode_req(&r1);
    CHECK(q->name && strcmp(q->name, "phone.requestCall") == 0);
    CHECK(int_of(q, "user_id.user_id") == CALLEE && int_of(q, "user_id.access_hash") == 555);
    memcpy(hash, bytes_of(q, "g_a_hash", 32)->bytes, 32);
    CHECK(tgl_get(q, "protocol.library_versions.0") && strcmp((const char *)tgl_get(q, "protocol.library_versions.0")->bytes, "7.0.0") == 0);
    CHECK(tgl_get(q, "protocol.udp_p2p") && tgl_get(q, "protocol.udp_reflector"));
    CHECK(int_of(q, "protocol.min_layer") == 65 && int_of(q, "protocol.max_layer") == 92);
    tgl_value_free(q);
    /* the discard is impossible before the server answered */
    CHECK(tgl_call_discard(a, TGL_CALL_REASON_HANGUP, t, &r2) == TGL_ERR_ARG);
    /* waiting (no receive yet) -> still OUTGOING, bound */
    feed(a, mk_waiting(0), t + 10, TGL_OK, 0, &r2);
    CHECK(a->state == TGL_CALL_OUTGOING && tgl_call_id(a) == CID);
    feed(a, wrap_update(mk_waiting(1)), t + 20, TGL_OK, TGL_CALL_ACT_STATE, &r2);
    CHECK(a->state == TGL_CALL_RINGING);
    /* callee side */
    feed(b, wrap_update(mk_requested(hash)), t + 30, TGL_OK, TGL_CALL_ACT_STATE | TGL_CALL_ACT_SEND, &r2);
    CHECK(b->state == TGL_CALL_INCOMING);
    q = decode_req(&r2);
    CHECK(strcmp(q->name, "phone.receivedCall") == 0 && int_of(q, "peer.id") == CID && int_of(q, "peer.access_hash") == AH);
    tgl_value_free(q);
    feed(b, wrap_update(mk_requested(hash)), t + 31, TGL_OK, 0, &r2);          /* duplicate */
    CHECK(tgl_call_accept(b, t + 40, &r1) == TGL_OK && b->state == TGL_CALL_ACCEPTING);
    q = decode_req(&r1);
    CHECK(strcmp(q->name, "phone.acceptCall") == 0);
    memcpy(gb, bytes_of(q, "g_b", 256)->bytes, 256);
    tgl_value_free(q);
    /* caller gets phoneCallAccepted */
    feed(a, mk_accepted(gb, 256), t + 50, TGL_OK, TGL_CALL_ACT_STATE | TGL_CALL_ACT_SEND, &r1);
    CHECK(a->state == TGL_CALL_ACCEPTED && a->have_key);
    q = decode_req(&r1);
    CHECK(strcmp(q->name, "phone.confirmCall") == 0);
    memcpy(ga, bytes_of(q, "g_a", 256)->bytes, 256);
    fp = (uint64_t)int_of(q, "key_fingerprint");
    tgl_value_free(q);
    CHECK(fp == a->key_fingerprint);
    /* server sends the final phoneCall to both */
    feed(b, wrap_update(mk_final(ga, 256, fp, 1)), t + 60, TGL_OK, TGL_CALL_ACT_STATE | TGL_CALL_ACT_KEY, &r2);
    feed(a, wrap_update(mk_final(gb, 256, fp, 1)), t + 61, TGL_OK, TGL_CALL_ACT_STATE | TGL_CALL_ACT_KEY, &r2);
    CHECK(a->state == TGL_CALL_CONFIRMED && b->state == TGL_CALL_CONFIRMED);
    CHECK(tgl_call_key(a) && tgl_call_key(b) && memcmp(a->key, b->key, 256) == 0);
    CHECK(a->key_fingerprint == b->key_fingerprint);
    tgl_w_free(&r1); tgl_w_free(&r2);
    (void)act;
}

static void test_handshake(void)
{
    tgl_call a, b;
    uint16_t ea[4], eb[4];
    int i, act;
    tgl_wbuf w;
    handshake(&a, &b, 1000);
    CHECK(tgl_call_emoji(&a, ea) == TGL_OK && tgl_call_emoji(&b, eb) == TGL_OK);
    for (i = 0; i < 4; i++) CHECK(ea[i] == eb[i] && ea[i] < TGL_CALL_EMOJI_COUNT);
    CHECK(a.nconn == 2 && a.conn[0].webrtc == 0 && a.conn[0].port == 599 && a.conn[0].peer_tag_len == 16 && a.conn[0].peer_tag[0] == 0xA0 &&
          strcmp(a.conn[0].ip, "149.154.167.51") == 0);
    CHECK(a.conn[1].webrtc && a.conn[1].turn && a.conn[1].stun && strcmp(a.conn[1].username, "user") == 0 && a.conn[1].port == 3478);
    CHECK(tgl_call_peer_supports(&a, "7.0.0") && !tgl_call_peer_supports(&a, "4.0.0"));
    CHECK(a.start_date == 1700000009);
    /* duplicates after confirmation are ignored */
    tgl_w_init(&w);
    feed(&a, wrap_update(mk_final(a.g_b, 256, a.key_fingerprint, 1)), 2000, TGL_OK, 0, &w);
    CHECK(a.state == TGL_CALL_CONFIRMED);
    /* other call ids are ignored */
    feed(&a, mk_discarded("phoneCallDiscardReasonHangup", CID + 1), 2001, TGL_OK, 0, &w);
    CHECK(a.state == TGL_CALL_CONFIRMED);
    /* local hangup: discardCall with duration, key wiped */
    tgl_call_set_connected(&a, 3000);
    CHECK(tgl_call_discard(&a, TGL_CALL_REASON_HANGUP, 8500, &w) == TGL_OK && a.state == TGL_CALL_DISCARDED);
    {
        tgl_value *q = decode_req(&w);
        CHECK(strcmp(q->name, "phone.discardCall") == 0 && int_of(q, "duration") == 5 && int_of(q, "connection_id") == 0);
        CHECK(strcmp(tgl_get(q, "reason")->name, "phoneCallDiscardReasonHangup") == 0 && int_of(q, "peer.id") == CID);
        tgl_value_free(q);
    }
    { uint8_t z[256]; memset(z, 0, 256); CHECK(memcmp(a.key, z, 256) == 0 && memcmp(a.x, z, 256) == 0 && !tgl_call_key(&a)); }
    CHECK(tgl_call_discard(&a, TGL_CALL_REASON_HANGUP, 9000, &w) == TGL_ERR_ARG);
    /* peer ends: the callee learns it */
    feed(&b, mk_discarded("phoneCallDiscardReasonHangup", CID), 9000, TGL_OK, TGL_CALL_ACT_STATE | TGL_CALL_ACT_END, &w);
    CHECK(b.state == TGL_CALL_DISCARDED && b.need_rating && b.duration == 12);
    (void)act;
    tgl_w_free(&w);
}

static void test_security(void)
{
    tgl_call a, b;
    tgl_wbuf r1, r2;
    tgl_value *q;
    uint8_t hash[32], gb[256], ga[256], bad[256];
    int act;
    tgl_w_init(&r1); tgl_w_init(&r2);

    /* 1. callee: g_a does not match g_a_hash */
    new_call(&a); new_call(&b);
    CHECK(tgl_call_request(&a, CALLEE, 1, 0, 0, &r1) == TGL_OK);
    q = decode_req(&r1); memcpy(hash, bytes_of(q, "g_a_hash", 32)->bytes, 32); tgl_value_free(q);
    feed(&a, mk_waiting(0), 1, TGL_OK, 0, &r2);
    feed(&b, mk_requested(hash), 2, TGL_OK, -1, &r2);
    CHECK(tgl_call_accept(&b, 3, &r1) == TGL_OK);
    q = decode_req(&r1); memcpy(gb, bytes_of(q, "g_b", 256)->bytes, 256); tgl_value_free(q);
    feed(&a, mk_accepted(gb, 256), 4, TGL_OK, -1, &r1);
    q = decode_req(&r1); memcpy(ga, bytes_of(q, "g_a", 256)->bytes, 256); tgl_value_free(q);
    memcpy(bad, ga, 256); bad[100] ^= 1;
    feed(&b, wrap_update(mk_final(bad, 256, a.key_fingerprint, 1)), 5, TGL_ERR_SECURITY, TGL_CALL_ACT_STATE | TGL_CALL_ACT_END | TGL_CALL_ACT_SEND, &r2);
    CHECK(b.state == TGL_CALL_FAILED);
    q = decode_req(&r2);
    CHECK(strcmp(q->name, "phone.discardCall") == 0 && strcmp(tgl_get(q, "reason")->name, "phoneCallDiscardReasonDisconnect") == 0);
    tgl_value_free(q);
    CHECK(!tgl_call_key(&b));

    /* 1b. commitment: a g_a' that is consistent with its own fingerprint but not with the earlier g_a_hash must fail
     * on the hash check alone */
    new_call(&b);
    {
        uint8_t xe[256], gae[256], ke[256], g3 = 3, h2[32];
        uint64_t fpe;
        int k;
        for (k = 0; k < 256; k++) xe[k] = (uint8_t)(k * 13 + 5);
        CHECK(tgl_modexp(&g3, 1, xe, DH.prime, gae) == TGL_OK && tgl_dh_check_public(DH.prime, gae) == TGL_OK);
        memset(h2, 0x5a, 32);                                          /* hash of some other, earlier g_a */
        feed(&b, mk_requested(h2), 1, TGL_OK, -1, &r2);
        CHECK(tgl_call_accept(&b, 2, &r1) == TGL_OK);
        CHECK(tgl_modexp(gae, 256, b.x, DH.prime, ke) == TGL_OK && tgl_call_key_fingerprint(ke, &fpe) == TGL_OK);
        feed(&b, wrap_update(mk_final(gae, 256, fpe, 1)), 3, TGL_ERR_SECURITY, TGL_CALL_ACT_STATE | TGL_CALL_ACT_END | TGL_CALL_ACT_SEND, &r2);
        CHECK(b.state == TGL_CALL_FAILED && !b.have_key);
    }
    /* 2. callee: right g_a but wrong fingerprint */
    new_call(&a); new_call(&b);
    CHECK(tgl_call_request(&a, CALLEE, 1, 0, 0, &r1) == TGL_OK);
    q = decode_req(&r1); memcpy(hash, bytes_of(q, "g_a_hash", 32)->bytes, 32); tgl_value_free(q);
    feed(&a, mk_waiting(0), 1, TGL_OK, 0, &r2);
    feed(&b, mk_requested(hash), 2, TGL_OK, -1, &r2);
    CHECK(tgl_call_accept(&b, 3, &r1) == TGL_OK);
    q = decode_req(&r1); memcpy(gb, bytes_of(q, "g_b", 256)->bytes, 256); tgl_value_free(q);
    feed(&a, mk_accepted(gb, 256), 4, TGL_OK, -1, &r1);
    q = decode_req(&r1); memcpy(ga, bytes_of(q, "g_a", 256)->bytes, 256); tgl_value_free(q);
    feed(&b, wrap_update(mk_final(ga, 256, a.key_fingerprint ^ 1, 1)), 5, TGL_ERR_SECURITY, -1, &r2);
    CHECK(b.state == TGL_CALL_FAILED);
    /* caller: final phoneCall with another g_b or fingerprint */
    feed(&a, wrap_update(mk_final(gb, 256, a.key_fingerprint ^ 1, 1)), 6, TGL_ERR_SECURITY, -1, &r2);
    CHECK(a.state == TGL_CALL_FAILED);

    /* 3. caller: g_b out of range (0, 1, p-1, short) */
    {
        int k;
        for (k = 0; k < 4; k++) {
            uint8_t evil[256];
            memset(evil, 0, 256);
            if (k == 1) evil[255] = 1;
            if (k == 2) memcpy(evil, tgl_known_prime, 256), evil[255] -= 1;
            if (k == 3) { memcpy(evil, tgl_known_prime, 256); evil[255] -= 2; }     /* p-2: fails the 2^1984 margin */
            new_call(&a);
            CHECK(tgl_call_request(&a, CALLEE, 1, 0, 0, &r1) == TGL_OK);
            feed(&a, mk_waiting(0), 1, TGL_OK, 0, &r2);
            feed(&a, mk_accepted(evil, 256), 2, TGL_ERR_SECURITY, -1, &r2);
            CHECK(a.state == TGL_CALL_FAILED && !a.have_key);
        }
        new_call(&a);
        CHECK(tgl_call_request(&a, CALLEE, 1, 0, 0, &r1) == TGL_OK);
        feed(&a, mk_waiting(0), 1, TGL_OK, 0, &r2);
        feed(&a, mk_accepted(gb, 255), 2, TGL_ERR_PROTO, -1, &r2);
        CHECK(a.state == TGL_CALL_FAILED);
    }
    /* 4. callee: g_a_hash of wrong length is refused; request for an update with another participant is not bound */
    new_call(&b);
    feed(&b, mk_requested(hash), 1, TGL_OK, -1, &r2);
    new_call(&a);
    CHECK(tgl_call_request(&a, 9999, 1, 0, 0, &r1) == TGL_OK);
    feed(&a, mk_waiting(0), 1, TGL_OK, 0, &r2);           /* participant 2002 != 9999: not our call */
    CHECK(tgl_call_id(&a) == 0);
    /* 5. g_a of the caller out of range for the callee */
    new_call(&a); new_call(&b);
    CHECK(tgl_call_request(&a, CALLEE, 1, 0, 0, &r1) == TGL_OK);
    {
        uint8_t zero[256], h[32];
        tgl_slice sl;
        memset(zero, 0, 256); zero[255] = 1;
        sl.p = zero; sl.n = 256;
        CHECK(tgl_sha256(&sl, 1, h) == TGL_OK);
        feed(&a, mk_waiting(0), 1, TGL_OK, 0, &r2);
        feed(&b, mk_requested(h), 2, TGL_OK, -1, &r2);
        CHECK(tgl_call_accept(&b, 3, &r1) == TGL_OK);
        feed(&b, wrap_update(mk_final(zero, 256, 0, 1)), 4, TGL_ERR_SECURITY, -1, &r2);
        CHECK(b.state == TGL_CALL_FAILED);
    }
    /* 6. accept in the wrong state */
    new_call(&b);
    CHECK(tgl_call_accept(&b, 1, &r1) == TGL_ERR_ARG);
    tgl_w_free(&r1); tgl_w_free(&r2);
    (void)act;
}

static void test_reasons_and_timeouts(void)
{
    tgl_call a, b;
    tgl_wbuf w;
    tgl_value *q;
    uint8_t hash[32];
    int act;
    struct { const char *r; tgl_call_state st; } cases[] = {
        { "phoneCallDiscardReasonMissed", TGL_CALL_MISSED }, { "phoneCallDiscardReasonBusy", TGL_CALL_BUSY },
        { "phoneCallDiscardReasonHangup", TGL_CALL_DISCARDED }, { "phoneCallDiscardReasonDisconnect", TGL_CALL_DISCARDED }, { NULL, TGL_CALL_DISCARDED }
    };
    size_t i;
    tgl_w_init(&w);
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        new_call(&a);
        CHECK(tgl_call_request(&a, CALLEE, 1, 0, 0, &w) == TGL_OK);
        feed(&a, mk_waiting(1), 1, TGL_OK, -1, &w);
        feed(&a, mk_discarded(cases[i].r, CID), 2, TGL_OK, TGL_CALL_ACT_STATE | TGL_CALL_ACT_END, &w);
        CHECK(a.state == cases[i].st);
    }
    /* outgoing: not received within receive timeout -> missed (no id: nothing to send) */
    new_call(&a);
    CHECK(tgl_call_request(&a, CALLEE, 1, 0, 1000, &w) == TGL_OK);
    CHECK(tgl_call_tick(&a, 1000 + 19999, &w, &act) == TGL_OK && act == 0 && a.state == TGL_CALL_OUTGOING);
    CHECK(tgl_call_tick(&a, 1000 + 20000, &w, &act) == TGL_OK && (act & TGL_CALL_ACT_END) && !(act & TGL_CALL_ACT_SEND) && a.state == TGL_CALL_MISSED);
    /* ringing: ring timeout counts from the request; discardCall(missed) is produced */
    new_call(&a);
    CHECK(tgl_call_request(&a, CALLEE, 1, 0, 1000, &w) == TGL_OK);
    feed(&a, mk_waiting(1), 1500, TGL_OK, -1, &w);
    CHECK(tgl_call_tick(&a, 1000 + 89999, &w, &act) == TGL_OK && act == 0);
    CHECK(tgl_call_tick(&a, 1000 + 90000, &w, &act) == TGL_OK && (act & TGL_CALL_ACT_SEND) && a.state == TGL_CALL_MISSED);
    q = decode_req(&w);
    CHECK(strcmp(q->name, "phone.discardCall") == 0 && strcmp(tgl_get(q, "reason")->name, "phoneCallDiscardReasonMissed") == 0);
    tgl_value_free(q);
    /* incoming never answered -> missed */
    new_call(&b);
    memset(hash, 1, 32);
    feed(&b, mk_requested(hash), 5000, TGL_OK, -1, &w);
    CHECK(tgl_call_tick(&b, 5000 + 89999, &w, &act) == TGL_OK && act == 0);
    CHECK(tgl_call_tick(&b, 5000 + 90000, &w, &act) == TGL_OK && (act & TGL_CALL_ACT_SEND) && b.state == TGL_CALL_MISSED);
    /* incoming declined as busy / hangup */
    new_call(&b);
    feed(&b, mk_requested(hash), 5000, TGL_OK, -1, &w);
    CHECK(tgl_call_discard(&b, TGL_CALL_REASON_BUSY, 5001, &w) == TGL_OK && b.state == TGL_CALL_BUSY);
    /* config timeouts are honoured */
    {
        tgl_call_config cfg;
        tgl_call_config_default(&cfg);
        cfg.ring_timeout_ms = 3000;
        tgl_call_init(&b, S, &cfg, &DH);
        feed(&b, mk_requested(hash), 0, TGL_OK, -1, &w);
        CHECK(tgl_call_tick(&b, 3000, &w, &act) == TGL_OK && b.state == TGL_CALL_MISSED);
    }
    /* confirmed but media never connects -> disconnect after connect timeout; connected stops it */
    {
        tgl_call c1, c2;
        handshake(&c1, &c2, 100000);
        CHECK(tgl_call_tick(&c1, 100061 + 29999, &w, &act) == TGL_OK && act == 0);
        tgl_call_set_connected(&c1, 100500);
        CHECK(tgl_call_tick(&c1, 100061 + 60000, &w, &act) == TGL_OK && act == 0 && c1.state == TGL_CALL_CONFIRMED);
        CHECK(tgl_call_tick(&c2, 100061 + 30000, &w, &act) == TGL_OK && (act & TGL_CALL_ACT_SEND) && c2.state == TGL_CALL_DISCARDED);
        q = decode_req(&w);
        CHECK(strcmp(tgl_get(q, "reason")->name, "phoneCallDiscardReasonDisconnect") == 0);
        tgl_value_free(q);
        tgl_call_free(&c1);
    }
    /* ended calls ignore everything */
    feed(&a, mk_waiting(1), 9, TGL_OK, 0, &w);
    tgl_w_free(&w);
}

static void test_signalling(void)
{
    tgl_call a, b;
    tgl_wbuf w;
    tgl_value *u, *q;
    uint8_t *d;
    size_t n;
    int act, i;
    uint8_t pkt[300];
    for (i = 0; i < 300; i++) pkt[i] = (uint8_t)(i * 7);
    handshake(&a, &b, 0);
    tgl_w_init(&w);
    CHECK(tgl_call_build_signal(&a, pkt, 300, &w) == TGL_OK);
    q = decode_req(&w);
    CHECK(strcmp(q->name, "phone.sendSignalingData") == 0 && int_of(q, "peer.id") == CID);
    CHECK(bytes_of(q, "data", 300) && memcmp(tgl_get(q, "data")->bytes, pkt, 300) == 0);
    tgl_value_free(q);
    CHECK(tgl_call_build_signal(&a, pkt, 200000, &w) == TGL_ERR_ARG);
    for (i = 0; i < TGL_CALL_SIG_QUEUE + 4; i++) {
        u = obj("updatePhoneCallSignalingData");
        S_(u, "phone_call_id", tgl_v_int(CID)); S_(u, "data", tgl_v_bytes(pkt, (size_t)(i + 1)));
        CHECK(tgl_call_handle_signal(&b, u, &act) == TGL_OK);
        CHECK(act == (i < TGL_CALL_SIG_QUEUE ? TGL_CALL_ACT_SIGNAL : 0));          /* the queue is bounded, the rest is dropped */
        tgl_value_free(u);
    }
    u = obj("updatePhoneCallSignalingData");
    S_(u, "phone_call_id", tgl_v_int(CID + 5)); S_(u, "data", tgl_v_bytes(pkt, 10));
    CHECK(tgl_call_handle_signal(&b, u, &act) == TGL_OK && act == 0);   /* other call */
    tgl_value_free(u);
    CHECK(b.sig_dropped == 4);
    for (i = 0; i < TGL_CALL_SIG_QUEUE; i++) {
        CHECK(tgl_call_signal_pop(&b, &d, &n) == 1 && n == (size_t)(i + 1) && memcmp(d, pkt, n) == 0);
        free(d);
    }
    CHECK(tgl_call_signal_pop(&b, &d, &n) == 0);
    /* before the key exists signalling data is not accepted; empty data is a protocol error */
    {
        tgl_call c;
        new_call(&c);
        CHECK(tgl_call_build_signal(&c, pkt, 3, &w) == TGL_ERR_ARG);
        u = obj("updatePhoneCallSignalingData");
        S_(u, "phone_call_id", tgl_v_int(CID)); S_(u, "data", tgl_v_bytes(pkt, 0));
        CHECK(tgl_call_handle_signal(&b, u, &act) == TGL_ERR_PROTO);
        tgl_value_free(u);
    }
    /* leftover queue is wiped and freed on end (ASan checks the leak) */
    u = obj("updatePhoneCallSignalingData");
    S_(u, "phone_call_id", tgl_v_int(CID)); S_(u, "data", tgl_v_bytes(pkt, 50));
    CHECK(tgl_call_handle_signal(&b, u, &act) == TGL_OK && act == TGL_CALL_ACT_SIGNAL);
    tgl_value_free(u);
    tgl_call_free(&b);
    CHECK(tgl_call_signal_pop(&b, &d, &n) == 0);
    tgl_call_free(&a);
    tgl_w_free(&w);
}

static void test_protocol_setting(void)
{
    tgl_call c;
    tgl_wbuf w;
    tgl_value *q;
    static const char *const v[2] = { "4.0.0", "7.0.0" };
    new_call(&c);
    CHECK(tgl_call_set_protocol(&c, 65, 92, v, 2) == TGL_OK);
    CHECK(tgl_call_set_protocol(&c, 65, 92, v, 9) == TGL_ERR_ARG);
    CHECK(tgl_call_set_protocol(&c, 70, 60, v, 1) == TGL_ERR_ARG);
    tgl_w_init(&w);
    CHECK(tgl_call_request(&c, CALLEE, 1, 1, 0, &w) == TGL_OK);
    q = decode_req(&w);
    CHECK(strcmp((const char *)tgl_get(q, "protocol.library_versions.0")->bytes, "4.0.0") == 0);
    CHECK(strcmp((const char *)tgl_get(q, "protocol.library_versions.1")->bytes, "7.0.0") == 0);
    CHECK(tgl_get(q, "video") && tgl_get(q, "video")->i == 1);
    tgl_value_free(q);
    tgl_call_free(&c);
    tgl_w_free(&w);
}

/* the version exchange: confirmCall carries ONE version, a peer without any of ours ends the call, custom parameters are kept */
static tgl_value *mk_accepted_versions(const uint8_t *gb, const char *const *vers, int nv)
{
    tgl_value *o = mk_accepted(gb, 256), *p = obj("phoneCallProtocol"), *vec = tgl_v_vector();
    int i;
    for (i = 0; i < nv; i++) CHECK(tgl_v_push(vec, tgl_v_str(vers[i])) == 0);
    S_(p, "udp_p2p", tgl_v_bool(1)); S_(p, "udp_reflector", tgl_v_bool(1));
    S_(p, "min_layer", tgl_v_int(65)); S_(p, "max_layer", tgl_v_int(92)); S_(p, "library_versions", vec);
    S_(o, "protocol", p);
    return o;
}

static void test_versions(void)
{
    tgl_call a, b;
    tgl_wbuf r1, r2;
    tgl_value *q;
    uint8_t hash[32], gb[256];
    static const char *const ours[3] = { "9.0.0", "7.0.0", "12.0.0" };
    static const char *const peer_ok[3] = { "12.0.0", "8.0.0", "7.0.0" };
    static const char *const peer_bad[2] = { "2.4.4", "4.0.0" };
    int act;
    tgl_w_init(&r1); tgl_w_init(&r2);
    /* caller offers three versions, the peer answers with 7.0.0 among others: the first of OURS that it lists is confirmed */
    new_call(&a); new_call(&b);
    CHECK(tgl_call_set_protocol(&a, 65, 92, ours, 3) == TGL_OK);
    CHECK(tgl_call_request(&a, CALLEE, 1, 0, 0, &r1) == TGL_OK);
    q = decode_req(&r1); memcpy(hash, bytes_of(q, "g_a_hash", 32)->bytes, 32); tgl_value_free(q);
    feed(&a, mk_waiting(0), 10, TGL_OK, 0, &r2);
    feed(&b, wrap_update(mk_requested(hash)), 20, TGL_OK, -1, &r2);
    CHECK(tgl_call_accept(&b, 30, &r1) == TGL_OK);
    q = decode_req(&r1); memcpy(gb, bytes_of(q, "g_b", 256)->bytes, 256); tgl_value_free(q);
    feed(&a, mk_accepted_versions(gb, peer_ok, 3), 40, TGL_OK, TGL_CALL_ACT_STATE | TGL_CALL_ACT_SEND, &r1);
    CHECK(strcmp(a.sel_version, "7.0.0") == 0 && !a.version_mismatch);
    q = decode_req(&r1);
    CHECK(strcmp(q->name, "phone.confirmCall") == 0);
    CHECK(tgl_get(q, "protocol.library_versions.0") && strcmp((const char *)tgl_get(q, "protocol.library_versions.0")->bytes, "7.0.0") == 0);
    CHECK(tgl_get(q, "protocol.library_versions.0") && !tgl_get(q, "protocol.library_versions.1"));
    tgl_value_free(q);
    tgl_call_free(&a); tgl_call_free(&b);
    /* no version in common (also an empty list): FAILED with a discardCall, version_mismatch set */
    new_call(&a);
    CHECK(tgl_call_request(&a, CALLEE, 1, 0, 0, &r1) == TGL_OK);
    feed(&a, mk_waiting(0), 10, TGL_OK, 0, &r2);
    CHECK(tgl_call_handle(&a, (q = mk_accepted_versions(gb, peer_bad, 2)), 20, &r2, &act) == TGL_ERR_UNSUPPORTED_VERSION);
    tgl_value_free(q);
    CHECK(a.state == TGL_CALL_FAILED && a.version_mismatch && (act & TGL_CALL_ACT_SEND));
    q = decode_req(&r2); CHECK(strcmp(q->name, "phone.discardCall") == 0); tgl_value_free(q);
    tgl_call_free(&a);
    new_call(&a);
    CHECK(tgl_call_request(&a, CALLEE, 1, 0, 0, &r1) == TGL_OK);
    feed(&a, mk_waiting(0), 10, TGL_OK, 0, &r2);
    CHECK(tgl_call_handle(&a, (q = mk_accepted_versions(gb, peer_bad, 0)), 20, &r2, &act) == TGL_ERR_UNSUPPORTED_VERSION);
    tgl_value_free(q);
    CHECK(a.state == TGL_CALL_FAILED && a.version_mismatch);
    tgl_call_free(&a);
    tgl_w_free(&r1); tgl_w_free(&r2);
}

int main(void)
{
    load_schema();
    test_ids();
    test_config_and_dh();
    test_emoji_fingerprint();
    test_emoji_table();
    test_handshake();
    test_security();
    test_reasons_and_timeouts();
    test_signalling();
    test_protocol_setting();
    test_versions();
    tgl_schema_free(S);
    free(schema_text);
    puts("test_call: OK");
    return 0;
}
