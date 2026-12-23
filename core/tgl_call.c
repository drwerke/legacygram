/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Call signalling core: see tgl_call.h. C99, no I/O. */
#include "tgl_call.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define SIG_MAX_PKT (128u * 1024u)
#define SIG_QUEUE TGL_CALL_SIG_QUEUE

/* ---------- small helpers ---------- */
static int vi(const tgl_value *o, const char *path, int64_t def)
{
    const tgl_value *v = tgl_get(o, path);
    int64_t x = v && (v->kind == TGL_V_INT || v->kind == TGL_V_BOOL) ? v->i : def;
    return x > INT32_MAX || x < INT32_MIN ? (int)def : (int)x;
}
static int64_t vl(const tgl_value *o, const char *path, int64_t def)
{
    const tgl_value *v = tgl_get(o, path);
    return v && (v->kind == TGL_V_INT || v->kind == TGL_V_BOOL) ? v->i : def;
}
static int vflag(const tgl_value *o, const char *path)
{
    const tgl_value *v = tgl_get(o, path);
    return v && (v->kind == TGL_V_INT || v->kind == TGL_V_BOOL) && v->i != 0;
}
static const tgl_value *vb(const tgl_value *o, const char *path)
{
    const tgl_value *v = tgl_get(o, path);
    return v && v->kind == TGL_V_BYTES ? v : NULL;
}
static int is(const tgl_value *o, const char *name)
{
    return o && o->kind == TGL_V_OBJECT && o->name && strcmp(o->name, name) == 0;
}
static int setv(tgl_value *o, const char *k, tgl_value *v)
{
    if (!v) return TGL_ERR_MEM;
    return tgl_v_set(o, k, v);
}
/* encodes obj into req (req overwritten) and frees obj */
static int finish(const tgl_schema *s, tgl_value *obj, tgl_wbuf *req)
{
    int rc;
    if (!obj) return TGL_ERR_MEM;
    tgl_w_free(req);
    tgl_w_init(req);
    rc = tgl_schema_encode(s, obj, req);
    tgl_value_free(obj);
    if (rc == TGL_OK && req->err) rc = TGL_ERR_MEM;
    if (rc != TGL_OK) tgl_w_free(req);
    return rc;
}
static void copy_str(char *dst, size_t cap, const tgl_value *v)
{
    size_t n;
    dst[0] = 0;
    if (!v || v->kind != TGL_V_BYTES || !v->bytes) return;
    n = v->nbytes < cap - 1 ? v->nbytes : cap - 1;
    memcpy(dst, v->bytes, n);
    dst[n] = 0;
}

/* ---------- config ---------- */
void tgl_call_config_default(tgl_call_config *cfg)
{
    cfg->receive_timeout_ms = 20000;   /* ASSUMPTION: defaults of the official clients */
    cfg->ring_timeout_ms = 90000;
    cfg->connect_timeout_ms = 30000;
    cfg->packet_timeout_ms = 10000;
}

static int json_int(const char *j, size_t n, const char *key, int64_t *out)
{
    size_t kl = strlen(key), i;
    for (i = 0; i + kl + 2 < n; i++) {
        size_t k;
        int64_t v = 0;
        int neg = 0, digits = 0;
        if (j[i] != '"' || memcmp(j + i + 1, key, kl) != 0 || j[i + 1 + kl] != '"') continue;
        k = i + kl + 2;
        while (k < n && (j[k] == ' ' || j[k] == '\t' || j[k] == '\n' || j[k] == '\r')) k++;
        if (k >= n || j[k] != ':') continue;
        k++;
        while (k < n && (j[k] == ' ' || j[k] == '\t' || j[k] == '\n' || j[k] == '\r')) k++;
        if (k < n && j[k] == '-') { neg = 1; k++; }
        while (k < n && j[k] >= '0' && j[k] <= '9' && digits < 12) { v = v * 10 + (j[k] - '0'); k++; digits++; }
        if (!digits) continue;
        *out = neg ? -v : v;
        return 1;
    }
    return 0;
}

int tgl_call_config_parse(tgl_call_config *cfg, const char *json, size_t n)
{
    int64_t v;
    if (!cfg || (!json && n)) return TGL_ERR_ARG;
    /* sane window: 1 s .. 10 min */
    if (json_int(json, n, "call_receive_timeout_ms", &v) && v >= 1000 && v <= 600000) cfg->receive_timeout_ms = (int)v;
    if (json_int(json, n, "call_ring_timeout_ms", &v) && v >= 1000 && v <= 600000) cfg->ring_timeout_ms = (int)v;
    if (json_int(json, n, "call_connect_timeout_ms", &v) && v >= 1000 && v <= 600000) cfg->connect_timeout_ms = (int)v;
    if (json_int(json, n, "call_packet_timeout_ms", &v) && v >= 1000 && v <= 600000) cfg->packet_timeout_ms = (int)v;
    return TGL_OK;
}

int tgl_call_config_from_value(tgl_call_config *cfg, const tgl_value *d)
{
    const tgl_value *s = d && d->kind == TGL_V_OBJECT ? tgl_get(d, "data") : d;
    if (!s || s->kind != TGL_V_BYTES) return TGL_ERR_PROTO;
    return tgl_call_config_parse(cfg, (const char *)s->bytes, s->nbytes);
}

/* ---------- plain requests ---------- */
int tgl_call_build_get_call_config(const tgl_schema *s, tgl_wbuf *req)
{
    return finish(s, tgl_v_object(s, "phone.getCallConfig"), req);
}

int tgl_call_build_get_dh_config(const tgl_schema *s, int version, tgl_wbuf *req)
{
    tgl_value *o = tgl_v_object(s, "messages.getDhConfig");
    if (!o) return TGL_ERR_MEM;
    if (setv(o, "version", tgl_v_int(version)) || setv(o, "random_length", tgl_v_int(256))) { tgl_value_free(o); return TGL_ERR_MEM; }
    return finish(s, o, req);
}

int tgl_call_dh_from_value(tgl_call_dh *dh, const tgl_value *v)
{
    const tgl_value *p, *r;
    int g, rc;
    if (!dh || !v) return TGL_ERR_ARG;
    r = vb(v, "random");
    if (is(v, "messages.dhConfigNotModified")) {
        if (!dh->valid || !r || r->nbytes < 256) return TGL_ERR_PROTO;
        memcpy(dh->random, r->bytes, 256);
        dh->have_random = 1;
        return TGL_OK;
    }
    if (!is(v, "messages.dhConfig")) return TGL_ERR_PROTO;
    p = vb(v, "p");
    g = vi(v, "g", 0);
    if (!p || p->nbytes != 256 || g < 2 || g > 7 || !r || r->nbytes < 256) return TGL_ERR_PROTO;
    rc = tgl_dh_check_params(p->bytes, g);
    if (rc != TGL_OK) return rc;   /* TGL_ERR_SECURITY */
    memcpy(dh->prime, p->bytes, 256);
    dh->g = g;
    dh->version = vi(v, "version", 0);
    memcpy(dh->random, r->bytes, 256);
    dh->have_random = 1;
    dh->valid = 1;
    return TGL_OK;
}

/* ---------- lifecycle ---------- */
void tgl_call_init(tgl_call *c, const tgl_schema *s, const tgl_call_config *cfg, const tgl_call_dh *dh)
{
    static const char *const def[1] = { "7.0.0" };
    memset(c, 0, sizeof *c);
    c->schema = s;
    if (cfg) c->cfg = *cfg; else tgl_call_config_default(&c->cfg);
    if (dh) c->dh = *dh;
    c->discard_reason = -1;
    tgl_call_set_protocol(c, 65, 92, def, 1);
}

void tgl_call_wipe(tgl_call *c)
{
    int i;
    tgl_wipe(c->x, sizeof c->x);
    tgl_wipe(c->key, sizeof c->key);
    tgl_wipe(c->g_a, sizeof c->g_a);
    tgl_wipe(c->g_b, sizeof c->g_b);
    tgl_wipe(c->dh.random, sizeof c->dh.random);
    c->have_key = 0;
    c->key_fingerprint = 0;
    for (i = 0; i < c->nconn; i++) tgl_wipe(c->conn[i].password, sizeof c->conn[i].password);
    for (i = 0; i < SIG_QUEUE; i++) {
        if (c->sig[i]) { tgl_wipe(c->sig[i], c->sig_n[i]); free(c->sig[i]); c->sig[i] = NULL; c->sig_n[i] = 0; }
    }
    c->sig_head = c->sig_count = 0;
}

void tgl_call_free(tgl_call *c)
{
    tgl_call_wipe(c);
    c->state = TGL_CALL_IDLE;
}

int tgl_call_set_protocol(tgl_call *c, int min_layer, int max_layer, const char *const *versions, int n)
{
    int i;
    if (!c || n < 0 || n > TGL_CALL_MAX_VERS || (n && !versions) || min_layer < 0 || max_layer < min_layer) return TGL_ERR_ARG;
    for (i = 0; i < n; i++)
        if (!versions[i] || strlen(versions[i]) >= sizeof c->versions[0]) return TGL_ERR_ARG;
    c->min_layer = min_layer;
    c->max_layer = max_layer;
    c->nvers = n;
    for (i = 0; i < n; i++) { memset(c->versions[i], 0, sizeof c->versions[i]); strcpy(c->versions[i], versions[i]); }
    return TGL_OK;
}

int tgl_call_peer_supports(const tgl_call *c, const char *version)
{
    int i;
    for (i = 0; i < c->peer_nvers; i++)
        if (strcmp(c->peer_versions[i], version) == 0) return 1;
    return 0;
}

int64_t tgl_call_id(const tgl_call *c) { return c->bound ? c->id : 0; }
const uint8_t *tgl_call_key(const tgl_call *c) { return c->have_key ? c->key : NULL; }

/* ---------- crypto pieces ---------- */
int tgl_call_key_fingerprint(const uint8_t key[256], uint64_t *fp)
{
    uint8_t h[20];
    tgl_slice p;
    uint64_t v = 0;
    int i, rc;
    p.p = key; p.n = 256;
    rc = tgl_sha1(&p, 1, h);
    if (rc != TGL_OK) return rc;
    for (i = 7; i >= 0; i--) v = (v << 8) | h[12 + i];
    *fp = v;
    return TGL_OK;
}

int tgl_call_emoji_indexes(const uint8_t key[256], const uint8_t g_a[256], uint16_t idx[4])
{
    uint8_t h[32];
    tgl_slice p[2];
    int i, j, rc;
    p[0].p = key; p[0].n = 256;
    p[1].p = g_a; p[1].n = 256;
    rc = tgl_sha256(p, 2, h);
    if (rc != TGL_OK) return rc;
    for (i = 0; i < 4; i++) {
        uint64_t v = (uint64_t)(h[i * 8] & 0x7f);
        for (j = 1; j < 8; j++) v = (v << 8) | h[i * 8 + j];
        idx[i] = (uint16_t)(v % TGL_CALL_EMOJI_COUNT);
    }
    tgl_wipe(h, sizeof h);
    return TGL_OK;
}

int tgl_call_emoji(const tgl_call *c, uint16_t idx[4])
{
    if (!c->have_key) return TGL_ERR_ARG;
    return tgl_call_emoji_indexes(c->key, c->g_a, idx);
}

/* x = random 256 bytes (own secret) mixed with the server random, then out = g^x mod p; retry until the public value
 * passes the range check. */
static int dh_make(tgl_call *c, uint8_t pub[256])
{
    int t, i;
    uint8_t gb;
    if (!c->dh.valid) return TGL_ERR_ARG;
    gb = (uint8_t)c->dh.g;
    for (t = 0; t < 8; t++) {
        int rc = tgl_random(c->x, sizeof c->x);
        if (rc != TGL_OK) return rc;
        if (c->dh.have_random)
            for (i = 0; i < 256; i++) c->x[i] ^= c->dh.random[i];
        rc = tgl_modexp(&gb, 1, c->x, c->dh.prime, pub);
        if (rc != TGL_OK) return rc;
        if (tgl_dh_check_public(c->dh.prime, pub) == TGL_OK) return TGL_OK;
    }
    tgl_wipe(c->x, sizeof c->x);
    return TGL_ERR_CRYPTO;
}

/* key = peer_pub^x mod p, after the range check of peer_pub; sets fingerprint. */
static int dh_key(tgl_call *c, const uint8_t *peer_pub, size_t n)
{
    uint8_t pb[256];
    int rc;
    if (!c->dh.valid || n != 256) return TGL_ERR_PROTO;
    memcpy(pb, peer_pub, 256);
    rc = tgl_dh_check_public(c->dh.prime, pb);
    if (rc != TGL_OK) return rc;
    rc = tgl_modexp(pb, 256, c->x, c->dh.prime, c->key);
    if (rc != TGL_OK) return rc;
    rc = tgl_call_key_fingerprint(c->key, &c->key_fingerprint);
    if (rc != TGL_OK) return rc;
    c->have_key = 1;
    return TGL_OK;
}

/* ---------- builders ---------- */
static tgl_value *build_protocol(const tgl_call *c)
{
    tgl_value *p = tgl_v_object(c->schema, "phoneCallProtocol"), *vec;
    int i;
    if (!p) return NULL;
    vec = tgl_v_vector();
    if (!vec) { tgl_value_free(p); return NULL; }
    for (i = 0; i < c->nvers; i++) {
        tgl_value *s = tgl_v_str(c->versions[i]);
        if (!s || tgl_v_push(vec, s)) { if (s) tgl_value_free(s); tgl_value_free(vec); tgl_value_free(p); return NULL; }
    }
    if (setv(p, "udp_p2p", tgl_v_bool(1)) || setv(p, "udp_reflector", tgl_v_bool(1)) ||
        setv(p, "min_layer", tgl_v_int(c->min_layer)) || setv(p, "max_layer", tgl_v_int(c->max_layer)) ||
        setv(p, "library_versions", vec)) {
        tgl_value_free(p);
        return NULL;
    }
    return p;
}

static tgl_value *build_peer(const tgl_call *c)
{
    tgl_value *o = tgl_v_object(c->schema, "inputPhoneCall");
    if (!o) return NULL;
    if (setv(o, "id", tgl_v_int(c->id)) || setv(o, "access_hash", tgl_v_int(c->access_hash))) { tgl_value_free(o); return NULL; }
    return o;
}

/* object with peer (+ optionally more fields set by the caller afterwards) */
static tgl_value *method_with_peer(const tgl_call *c, const char *name)
{
    tgl_value *o = tgl_v_object(c->schema, name), *peer;
    if (!o) return NULL;
    peer = build_peer(c);
    if (!peer || setv(o, "peer", peer)) { tgl_value_free(o); return NULL; }
    return o;
}

static int build_received(tgl_call *c, tgl_wbuf *req)
{
    return finish(c->schema, method_with_peer(c, "phone.receivedCall"), req);
}

/* Same as our announcement but with a single version: the one selected (the official clients confirm with exactly one). */
static tgl_value *build_protocol_selected(const tgl_call *c)
{
    tgl_call tmp_view = *c;
    tmp_view.nvers = 1;
    memcpy(tmp_view.versions[0], c->sel_version, sizeof tmp_view.versions[0]);
    return build_protocol(&tmp_view);
}

static int build_confirm(tgl_call *c, tgl_wbuf *req)
{
    tgl_value *o = method_with_peer(c, "phone.confirmCall"), *pr;
    if (!o) return TGL_ERR_MEM;
    pr = build_protocol_selected(c);
    if (!pr || setv(o, "g_a", tgl_v_bytes(c->g_a, 256)) || setv(o, "key_fingerprint", tgl_v_int((int64_t)c->key_fingerprint)) ||
        setv(o, "protocol", pr)) {
        tgl_value_free(o);
        return TGL_ERR_MEM;
    }
    return finish(c->schema, o, req);
}

static int set_state(tgl_call *c, tgl_call_state st, int64_t now)
{
    if (c->state == st) return 0;
    c->state = st;
    c->t_state_ms = now;
    return TGL_CALL_ACT_STATE;
}

static int is_ended(tgl_call_state s)
{
    return s == TGL_CALL_DISCARDED || s == TGL_CALL_BUSY || s == TGL_CALL_MISSED || s == TGL_CALL_FAILED;
}

static int build_discard(tgl_call *c, int reason, int64_t now, tgl_wbuf *req)
{
    tgl_value *o = method_with_peer(c, "phone.discardCall"), *r;
    static const char *const rn[4] = { "phoneCallDiscardReasonMissed", "phoneCallDiscardReasonDisconnect",
                                       "phoneCallDiscardReasonHangup", "phoneCallDiscardReasonBusy" };
    int dur = 0;
    if (!o) return TGL_ERR_MEM;
    if (c->t_confirm_ms && c->connected && now > c->t_connected_ms) dur = (int)((now - c->t_connected_ms) / 1000);
    r = tgl_v_object(c->schema, rn[reason]);
    if (!r || setv(o, "duration", tgl_v_int(dur)) || setv(o, "reason", r) || setv(o, "connection_id", tgl_v_int(0)) ||
        (c->video && setv(o, "video", tgl_v_bool(1)))) {
        tgl_value_free(o);
        return TGL_ERR_MEM;
    }
    return finish(c->schema, o, req);
}

static int end_state(tgl_call *c, tgl_call_state st, int64_t now)
{
    int a = set_state(c, st, now) | TGL_CALL_ACT_END;
    tgl_call_wipe(c);
    return a;
}

/* ---------- outgoing / incoming entry points ---------- */
int tgl_call_request(tgl_call *c, int64_t user_id, int64_t access_hash, int video, int64_t now_ms, tgl_wbuf *req)
{
    tgl_value *o, *iu, *pr;
    tgl_slice sl;
    int32_t rid;
    int rc;
    if (!c || !req || c->state != TGL_CALL_IDLE || !c->schema) return TGL_ERR_ARG;
    rc = dh_make(c, c->g_a);
    if (rc != TGL_OK) return rc;
    sl.p = c->g_a; sl.n = 256;
    rc = tgl_sha256(&sl, 1, c->g_a_hash);
    if (rc == TGL_OK) rc = tgl_random(&rid, sizeof rid);
    if (rc != TGL_OK) { tgl_call_wipe(c); return rc; }
    c->random_id = rid;
    o = tgl_v_object(c->schema, "phone.requestCall");
    iu = tgl_v_object(c->schema, "inputUser");
    pr = build_protocol(c);
    if (!o || !iu || !pr) {
        tgl_value_free(o); tgl_value_free(iu); tgl_value_free(pr);
        tgl_call_wipe(c);
        return TGL_ERR_MEM;
    }
    if (setv(iu, "user_id", tgl_v_int(user_id)) || setv(iu, "access_hash", tgl_v_int(access_hash)) ||
        setv(o, "user_id", iu) || setv(o, "random_id", tgl_v_int(rid)) ||
        setv(o, "g_a_hash", tgl_v_bytes(c->g_a_hash, 32)) || setv(o, "protocol", pr) ||
        (video && setv(o, "video", tgl_v_bool(1)))) {
        tgl_value_free(o);   /* owns iu and pr once attached; tgl_v_set frees a value it rejects */
        tgl_call_wipe(c);
        return TGL_ERR_MEM;
    }
    c->outgoing = 1;
    c->video = video ? 1 : 0;
    c->peer_id = user_id;
    c->t_start_ms = now_ms;
    rc = finish(c->schema, o, req);
    if (rc != TGL_OK) { tgl_call_wipe(c); return rc; }
    set_state(c, TGL_CALL_OUTGOING, now_ms);
    return TGL_OK;
}

int tgl_call_accept(tgl_call *c, int64_t now_ms, tgl_wbuf *req)
{
    tgl_value *o, *pr;
    int rc;
    if (!c || !req || c->state != TGL_CALL_INCOMING) return TGL_ERR_ARG;
    rc = dh_make(c, c->g_b);
    if (rc != TGL_OK) return rc;
    o = method_with_peer(c, "phone.acceptCall");
    pr = build_protocol(c);
    if (!o || !pr || setv(o, "g_b", tgl_v_bytes(c->g_b, 256)) || setv(o, "protocol", pr)) {
        tgl_value_free(o);
        tgl_call_wipe(c);
        return TGL_ERR_MEM;
    }
    rc = finish(c->schema, o, req);
    if (rc != TGL_OK) { tgl_call_wipe(c); return rc; }
    set_state(c, TGL_CALL_ACCEPTING, now_ms);
    return TGL_OK;
}

int tgl_call_discard(tgl_call *c, tgl_call_reason reason, int64_t now_ms, tgl_wbuf *req)
{
    int rc;
    tgl_call_state st;
    if (!c || !req || reason < 0 || reason > TGL_CALL_REASON_BUSY || is_ended(c->state) || c->state == TGL_CALL_IDLE || !c->bound)
        return TGL_ERR_ARG;
    rc = build_discard(c, (int)reason, now_ms, req);
    if (rc != TGL_OK) return rc;
    c->discard_reason = (int)reason;
    st = reason == TGL_CALL_REASON_MISSED ? TGL_CALL_MISSED : reason == TGL_CALL_REASON_BUSY ? TGL_CALL_BUSY : TGL_CALL_DISCARDED;
    end_state(c, st, now_ms);
    return TGL_OK;
}

/* ---------- parsing the PhoneCall objects ---------- */
static void parse_protocol(tgl_call *c, const tgl_value *pc)
{
    const tgl_value *pr = tgl_get(pc, "protocol"), *vv;
    size_t i;
    c->peer_nvers = 0;
    if (!pr) return;
    c->peer_min_layer = vi(pr, "min_layer", 0);
    c->peer_max_layer = vi(pr, "max_layer", 0);
    vv = tgl_get(pr, "library_versions");
    if (!vv || vv->kind != TGL_V_VECTOR || !vv->items) return;
    for (i = 0; i < vv->count && c->peer_nvers < TGL_CALL_MAX_VERS; i++)
        if (vv->items[i] && vv->items[i]->kind == TGL_V_BYTES && vv->items[i]->nbytes < sizeof c->peer_versions[0]) {
            copy_str(c->peer_versions[c->peer_nvers], sizeof c->peer_versions[0], vv->items[i]);
            c->peer_nvers++;
        }
}

static void parse_connections(tgl_call *c, const tgl_value *pc)
{
    const tgl_value *cv = tgl_get(pc, "connections");
    size_t i;
    c->nconn = 0;
    if (!cv || cv->kind != TGL_V_VECTOR || !cv->items) return;
    for (i = 0; i < cv->count && c->nconn < TGL_CALL_MAX_CONN; i++) {
        const tgl_value *e = cv->items[i];
        tgl_call_conn *d = &c->conn[c->nconn];
        const tgl_value *tag;
        if (!e || e->kind != TGL_V_OBJECT) continue;
        memset(d, 0, sizeof *d);
        d->webrtc = is(e, "phoneConnectionWebrtc");
        if (!d->webrtc && !is(e, "phoneConnection")) continue;
        d->tcp = vflag(e, "tcp");
        d->turn = vflag(e, "turn");
        d->stun = vflag(e, "stun");
        d->id = vl(e, "id", 0);
        d->port = vi(e, "port", 0);
        if (d->port <= 0 || d->port > 65535) continue;
        copy_str(d->ip, sizeof d->ip, tgl_get(e, "ip"));
        copy_str(d->ipv6, sizeof d->ipv6, tgl_get(e, "ipv6"));
        copy_str(d->username, sizeof d->username, tgl_get(e, "username"));
        copy_str(d->password, sizeof d->password, tgl_get(e, "password"));
        tag = vb(e, "peer_tag");
        if (tag && tag->nbytes <= sizeof d->peer_tag) { memcpy(d->peer_tag, tag->bytes, tag->nbytes); d->peer_tag_len = (int)tag->nbytes; }
        c->nconn++;
    }
}

static int has_own_version(const tgl_call *c, const char *v)
{
    int i;
    for (i = 0; i < c->nvers; i++) if (strcmp(c->versions[i], v) == 0) return 1;
    return 0;
}

/* The first of OUR versions that the peer also announces. 0 = none in common (an empty peer list counts as none, as in the official iOS client). */
static int select_version(tgl_call *c)
{
    int i;
    for (i = 0; i < c->nvers; i++)
        if (tgl_call_peer_supports(c, c->versions[i])) { memcpy(c->sel_version, c->versions[i], sizeof c->sel_version); return 1; }
    return 0;
}

/* phoneCall.custom_parameters (DataJSON): kept as text for the media layer; an oversized one is dropped (it only tunes optional behaviour). */
static void parse_custom(tgl_call *c, const tgl_value *pc)
{
    const tgl_value *d = tgl_get(pc, "custom_parameters.data");
    c->custom[0] = 0;
    if (d && d->kind == TGL_V_BYTES && d->nbytes < sizeof c->custom) copy_str(c->custom, sizeof c->custom, d);
}

static int fail_with_discard(tgl_call *c, int64_t now, tgl_wbuf *req, int *act, int rc)
{
    if (c->bound && req && build_discard(c, TGL_CALL_REASON_DISCONNECT, now, req) == TGL_OK) *act |= TGL_CALL_ACT_SEND;
    c->discard_reason = TGL_CALL_REASON_DISCONNECT;
    *act |= end_state(c, TGL_CALL_FAILED, now);
    return rc;
}

static int bind_ids(tgl_call *c, const tgl_value *pc)
{
    if (c->bound) return vl(pc, "id", 0) == c->id;
    if (c->outgoing && vl(pc, "participant_id", 0) != c->peer_id) return 0;   /* not the reply to our request */
    c->id = vl(pc, "id", 0);
    c->access_hash = vl(pc, "access_hash", 0);
    c->bound = 1;
    return 1;
}

int tgl_call_handle(tgl_call *c, const tgl_value *v, int64_t now, tgl_wbuf *req, int *actp)
{
    const tgl_value *pc = v, *inner;
    int act = 0, rc;
    if (!c || !v || !req || !actp) return TGL_ERR_ARG;
    *actp = 0;
    if (is(v, "updatePhoneCall") || is(v, "phone.phoneCall")) {
        inner = tgl_get(v, "phone_call");
        if (!inner) return TGL_ERR_PROTO;
        pc = inner;
    }
    if (pc->kind != TGL_V_OBJECT || !pc->name) return TGL_ERR_PROTO;
    if (is_ended(c->state)) return TGL_OK;

    if (is(pc, "phoneCallEmpty")) {
        if (c->bound && vl(pc, "id", 0) != c->id) return TGL_OK;
        if (c->state == TGL_CALL_IDLE) return TGL_OK;
        *actp = end_state(c, TGL_CALL_FAILED, now);
        return TGL_OK;
    }

    if (is(pc, "phoneCallDiscarded")) {
        tgl_call_state st = TGL_CALL_DISCARDED;
        const tgl_value *r = tgl_get(pc, "reason");
        if (c->state == TGL_CALL_IDLE || !c->bound || vl(pc, "id", 0) != c->id) return TGL_OK;
        if (r && r->name) {
            if (strcmp(r->name, "phoneCallDiscardReasonMissed") == 0) st = TGL_CALL_MISSED;
            else if (strcmp(r->name, "phoneCallDiscardReasonBusy") == 0) st = TGL_CALL_BUSY;
        }
        c->need_rating = vflag(pc, "need_rating");
        c->need_debug = vflag(pc, "need_debug");
        c->duration = vi(pc, "duration", 0);
        c->discard_reason = st == TGL_CALL_MISSED ? TGL_CALL_REASON_MISSED : st == TGL_CALL_BUSY ? TGL_CALL_REASON_BUSY
                                                                                              : TGL_CALL_REASON_HANGUP;
        *actp = end_state(c, st, now);
        return TGL_OK;
    }

    if (is(pc, "phoneCallRequested")) {
        const tgl_value *h;
        if (c->state != TGL_CALL_IDLE) return TGL_OK;           /* duplicate or not ours */
        if (c->outgoing) return TGL_OK;
        h = vb(pc, "g_a_hash");
        if (!h || h->nbytes != 32 || !c->dh.valid) { return TGL_ERR_PROTO; }
        c->id = vl(pc, "id", 0);
        c->access_hash = vl(pc, "access_hash", 0);
        c->peer_id = vl(pc, "admin_id", 0);
        c->bound = 1;
        c->video = vflag(pc, "video");
        c->start_date = vi(pc, "date", 0);
        memcpy(c->g_a_hash, h->bytes, 32);
        parse_protocol(c, pc);
        c->t_start_ms = now;
        act |= set_state(c, TGL_CALL_INCOMING, now);
        rc = build_received(c, req);
        if (rc != TGL_OK) { c->state = TGL_CALL_IDLE; c->bound = 0; return rc; }
        *actp = act | TGL_CALL_ACT_SEND;
        return TGL_OK;
    }

    if (is(pc, "phoneCallWaiting")) {
        if (!c->outgoing || (c->state != TGL_CALL_OUTGOING && c->state != TGL_CALL_RINGING)) return TGL_OK;
        if (!bind_ids(c, pc)) return TGL_OK;
        parse_protocol(c, pc);
        if (tgl_get(pc, "receive_date") && c->state == TGL_CALL_OUTGOING) act |= set_state(c, TGL_CALL_RINGING, now);
        *actp = act;
        return TGL_OK;
    }

    if (is(pc, "phoneCallAccepted")) {
        const tgl_value *gb;
        if (!c->outgoing || (c->state != TGL_CALL_OUTGOING && c->state != TGL_CALL_RINGING)) return TGL_OK;
        if (!bind_ids(c, pc)) return TGL_OK;
        gb = vb(pc, "g_b");
        if (!gb || gb->nbytes != 256) return fail_with_discard(c, now, req, actp, TGL_ERR_PROTO);
        parse_protocol(c, pc);
        if (!select_version(c)) { c->version_mismatch = 1; return fail_with_discard(c, now, req, actp, TGL_ERR_UNSUPPORTED_VERSION); }
        memcpy(c->g_b, gb->bytes, 256);
        rc = dh_key(c, c->g_b, 256);
        if (rc != TGL_OK) return fail_with_discard(c, now, req, actp, rc);
        rc = build_confirm(c, req);
        if (rc != TGL_OK) return fail_with_discard(c, now, req, actp, rc);
        *actp = set_state(c, TGL_CALL_ACCEPTED, now) | TGL_CALL_ACT_SEND;
        return TGL_OK;
    }

    if (is(pc, "phoneCall")) {
        const tgl_value *ga, *fp;
        if (!c->bound || vl(pc, "id", 0) != c->id) return TGL_OK;
        ga = vb(pc, "g_a_or_b");
        fp = tgl_get(pc, "key_fingerprint");
        if (c->state == TGL_CALL_ACCEPTING) {                      /* callee: this carries g_a */
            tgl_slice sl;
            uint8_t h[32];
            if (!ga || ga->nbytes != 256 || !fp) return fail_with_discard(c, now, req, actp, TGL_ERR_PROTO);
            sl.p = ga->bytes; sl.n = 256;
            rc = tgl_sha256(&sl, 1, h);
            if (rc != TGL_OK) return fail_with_discard(c, now, req, actp, rc);
            if (!tgl_ct_equal(h, c->g_a_hash, 32)) return fail_with_discard(c, now, req, actp, TGL_ERR_SECURITY);
            memcpy(c->g_a, ga->bytes, 256);
            rc = dh_key(c, c->g_a, 256);
            if (rc != TGL_OK) return fail_with_discard(c, now, req, actp, rc);
        } else if (c->state == TGL_CALL_ACCEPTED) {               /* caller: g_a_or_b is g_b again */
            if (!ga || ga->nbytes != 256 || !fp || !tgl_ct_equal(ga->bytes, c->g_b, 256))
                return fail_with_discard(c, now, req, actp, TGL_ERR_SECURITY);
        } else {
            return TGL_OK;                                          /* duplicate / out of order */
        }
        if ((uint64_t)fp->i != c->key_fingerprint) return fail_with_discard(c, now, req, actp, TGL_ERR_SECURITY);
        parse_protocol(c, pc);
        if (c->peer_nvers > 0) {
            /* the final protocol names the version to run: its first entry (as the official clients do); it must be one of ours */
            if (!has_own_version(c, c->peer_versions[0])) { c->version_mismatch = 1; return fail_with_discard(c, now, req, actp, TGL_ERR_UNSUPPORTED_VERSION); }
            memcpy(c->sel_version, c->peer_versions[0], sizeof c->sel_version);
        }
        if (!c->sel_version[0] && c->nvers > 0) memcpy(c->sel_version, c->versions[0], sizeof c->sel_version);
        parse_connections(c, pc);
        parse_custom(c, pc);
        c->p2p_allowed = vflag(pc, "p2p_allowed");
        c->start_date = vi(pc, "start_date", 0);
        c->t_confirm_ms = now;
        *actp = set_state(c, TGL_CALL_CONFIRMED, now) | TGL_CALL_ACT_KEY;
        return TGL_OK;
    }
    return TGL_OK;   /* phoneCallEmpty handled above; unknown constructors ignored */
}

int tgl_call_tick(tgl_call *c, int64_t now, tgl_wbuf *req, int *actp)
{
    int64_t el;
    int reason = -1;
    tgl_call_state st = TGL_CALL_DISCARDED;
    if (!c || !req || !actp) return TGL_ERR_ARG;
    *actp = 0;
    el = now - c->t_state_ms;
    switch (c->state) {
    case TGL_CALL_OUTGOING:  if (el >= c->cfg.receive_timeout_ms) { reason = TGL_CALL_REASON_MISSED; st = TGL_CALL_MISSED; } break;
    case TGL_CALL_RINGING:   if (now - c->t_start_ms >= c->cfg.ring_timeout_ms) { reason = TGL_CALL_REASON_MISSED; st = TGL_CALL_MISSED; } break;
    case TGL_CALL_INCOMING:  if (now - c->t_start_ms >= c->cfg.ring_timeout_ms) { reason = TGL_CALL_REASON_MISSED; st = TGL_CALL_MISSED; } break;
    case TGL_CALL_ACCEPTING:
    case TGL_CALL_ACCEPTED:  if (el >= c->cfg.connect_timeout_ms) { reason = TGL_CALL_REASON_DISCONNECT; st = TGL_CALL_DISCARDED; } break;
    case TGL_CALL_CONFIRMED: if (!c->connected && now - c->t_confirm_ms >= c->cfg.connect_timeout_ms) { reason = TGL_CALL_REASON_DISCONNECT; st = TGL_CALL_DISCARDED; } break;
    default: break;
    }
    if (reason < 0) return TGL_OK;
    if (!c->bound) {              /* no id yet: nothing to tell the server, just end */
        c->discard_reason = reason;
        *actp = end_state(c, st, now);
        return TGL_OK;
    }
    if (build_discard(c, reason, now, req) == TGL_OK) *actp |= TGL_CALL_ACT_SEND;
    c->discard_reason = reason;
    *actp |= end_state(c, st, now);
    return TGL_OK;
}

void tgl_call_set_connected(tgl_call *c, int64_t now_ms)
{
    if (c->state == TGL_CALL_CONFIRMED && !c->connected) { c->connected = 1; c->t_connected_ms = now_ms; }
}

/* ---------- signalling data ---------- */
int tgl_call_build_signal(tgl_call *c, const void *data, size_t n, tgl_wbuf *req)
{
    tgl_value *o;
    if (!c || !req || (!data && n) || n > SIG_MAX_PKT || c->state != TGL_CALL_CONFIRMED) return TGL_ERR_ARG;
    o = method_with_peer(c, "phone.sendSignalingData");
    if (!o || setv(o, "data", tgl_v_bytes(data, n))) { tgl_value_free(o); return TGL_ERR_MEM; }
    return finish(c->schema, o, req);
}

int tgl_call_handle_signal(tgl_call *c, const tgl_value *u, int *actp)
{
    const tgl_value *d;
    int slot;
    uint8_t *copy;
    if (!c || !u || !actp) return TGL_ERR_ARG;
    *actp = 0;
    if (!is(u, "updatePhoneCallSignalingData")) return TGL_ERR_PROTO;
    if (!c->bound || vl(u, "phone_call_id", 0) != c->id) return TGL_OK;
    if (c->state != TGL_CALL_ACCEPTING && c->state != TGL_CALL_ACCEPTED && c->state != TGL_CALL_CONFIRMED) return TGL_OK;
    d = vb(u, "data");
    if (!d || d->nbytes == 0 || d->nbytes > SIG_MAX_PKT) return TGL_ERR_PROTO;
    if (c->sig_count >= SIG_QUEUE) { c->sig_dropped++; return TGL_OK; }      /* full: drop */
    copy = (uint8_t *)malloc(d->nbytes);
    if (!copy) return TGL_ERR_MEM;
    memcpy(copy, d->bytes, d->nbytes);
    slot = (c->sig_head + c->sig_count) % SIG_QUEUE;
    c->sig[slot] = copy;
    c->sig_n[slot] = d->nbytes;
    c->sig_count++;
    *actp = TGL_CALL_ACT_SIGNAL;
    return TGL_OK;
}

int tgl_call_signal_pop(tgl_call *c, uint8_t **data, size_t *n)
{
    if (!c || !data || !n || c->sig_count == 0) return 0;
    *data = c->sig[c->sig_head];
    *n = c->sig_n[c->sig_head];
    c->sig[c->sig_head] = NULL;
    c->sig_n[c->sig_head] = 0;
    c->sig_head = (c->sig_head + 1) % SIG_QUEUE;
    c->sig_count--;
    return 1;
}
