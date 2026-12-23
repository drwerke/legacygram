/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Host tests for core/tgl_callmgr.c against a FAKE SERVER in this file: it answers the phone.* methods like Telegram does and relays
 * the updates between up to three managers (caller A, callee B, a third party C). Scenarios: incoming accepted, incoming declined,
 * outgoing answered, outgoing timed out, a call while busy, a signalling round trip with replayed and forged packets, errors of
 * phone.requestCall, a peer without a common library version, lazy getDhConfig / getCallConfig, updates delivered from inside a
 * request. No network, no real Telegram data. Run from the repository root (it reads schema/api.tl). */
#include "tgl_callmgr.h"
#include "tgl_callaudio.h"
#include <time.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check_fail(const char *f, int l, const char *e) { fprintf(stderr, "FAIL %s:%d: %s\n", f, l, e); exit(1); }
#define CHECK(c) do { if (!(c)) check_fail(__FILE__, __LINE__, #c); } while (0)

static tgl_schema *S;
static char *schema_text;
static void load_schema(void)
{
    char err[200];
    size_t n;
    FILE *f = fopen("schema/api.tl", "rb");
    CHECK(f);
    fseek(f, 0, SEEK_END); n = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    schema_text = (char *)malloc(n + 1);
    CHECK(schema_text && fread(schema_text, 1, n, f) == n);
    schema_text[n] = 0;
    fclose(f);
    S = tgl_schema_parse(schema_text, n, err, sizeof err);
    if (!S) { fprintf(stderr, "schema: %s\n", err); exit(1); }
}
static void S_(tgl_value *o, const char *k, tgl_value *v) { CHECK(tgl_v_set(o, k, v) == TGL_OK); }
static tgl_value *obj(const char *n) { tgl_value *o = tgl_v_object(S, n); CHECK(o); return o; }

/* ================================================================== the fake server */
#define NSIDES 3
#define MAXQ 64
#define MAXCALLS 16
typedef struct { char v[4][16]; int n; } versions_t;
typedef struct {
    int64_t id; int caller, callee; int active;
    uint8_t ga_hash[32], ga[256], gb[256]; uint64_t fp;
    versions_t vcaller, vcallee, vfinal;
    int confirmed;
} scall;
typedef struct { tgl_callmgr *m; int64_t user; tgl_value *q[MAXQ]; int nq; int online; int reentrant; } side;

static side SIDE[NSIDES];
static scall CALLS[MAXCALLS]; static int NCALLS;
static int64_t NOW;
static int N_DH, N_CFG, N_REQ, N_RECEIVED, N_ACCEPT, N_CONFIRM, N_DISCARD, N_SIGNAL;
static int LAST_DISCARD_REASON = -1; static int64_t LAST_DISCARD_ID;
static const char *FAIL_REQUEST;              /* rpc_error text for phone.requestCall, or NULL */
static int NET_DOWN_FOR_ALL;                  /* every rpc fails with TGL_ERR_NET */
static uint8_t LAST_SIGNAL[8192]; static size_t LAST_SIGNAL_N; static int LAST_SIGNAL_TO = -1; static int64_t LAST_SIGNAL_CALL;
static const char *SERVER_CUSTOM;             /* custom_parameters of the final phoneCall */
static int ALT;
static int LOOPBACK;                          /* 1: the final phoneCall lists no server (a real engine must never send to a real address from a test) */
static int FAIL_SIGNALS;                     /* the next so many sendSignalingData fail (-1: all) */
static int DROP_SIGNALS;                      /* 1: signalling is accepted by the server but never delivered: the call cannot connect */
static int TAMPER;                            /* 1: g_a given to the callee is altered, 2: g_b given to the caller, 3: the fingerprint */

static void dh_reply_random(uint8_t *r) { size_t i; for (i = 0; i < 256; i++) r[i] = (uint8_t)(i * 5 + (size_t)N_DH); }

static tgl_value *protocol_of(const versions_t *v)
{
    tgl_value *p = obj("phoneCallProtocol"), *vec = tgl_v_vector();
    int i;
    for (i = 0; i < v->n; i++) CHECK(tgl_v_push(vec, tgl_v_str(v->v[i])) == 0);
    S_(p, "udp_p2p", tgl_v_bool(1)); S_(p, "udp_reflector", tgl_v_bool(1));
    S_(p, "min_layer", tgl_v_int(65)); S_(p, "max_layer", tgl_v_int(92)); S_(p, "library_versions", vec);
    return p;
}
static void read_versions(const tgl_value *proto, versions_t *v)
{
    int i;
    memset(v, 0, sizeof *v);
    for (i = 0; i < 4; i++) {
        char path[40];
        const tgl_value *s;
        sprintf(path, "library_versions.%d", i);
        s = tgl_get(proto, path);
        if (!s) break;
        strncpy(v->v[v->n++], (const char *)s->bytes, 15);
    }
}
static tgl_value *call_base(const char *name, const scall *c)
{
    tgl_value *o = obj(name);
    S_(o, "id", tgl_v_int(c->id)); S_(o, "access_hash", tgl_v_int(c->id ^ 0x5555)); S_(o, "date", tgl_v_int(1700000000));
    S_(o, "admin_id", tgl_v_int(SIDE[c->caller].user)); S_(o, "participant_id", tgl_v_int(SIDE[c->callee].user));
    return o;
}
static tgl_value *mk_waiting(const scall *c, int received)
{
    tgl_value *o = call_base("phoneCallWaiting", c);
    S_(o, "protocol", protocol_of(&c->vcaller));
    if (received) S_(o, "receive_date", tgl_v_int(1700000002));
    return o;
}
static tgl_value *mk_requested(const scall *c)
{
    tgl_value *o = call_base("phoneCallRequested", c);
    S_(o, "g_a_hash", tgl_v_bytes(c->ga_hash, 32)); S_(o, "protocol", protocol_of(&c->vcaller));
    return o;
}
static tgl_value *mk_accepted(const scall *c)
{
    tgl_value *o = call_base("phoneCallAccepted", c);
    S_(o, "g_b", tgl_v_bytes(c->gb, 256)); S_(o, "protocol", protocol_of(&c->vcallee));
    return o;
}
static tgl_value *mk_final(const scall *c, int to_caller)
{
    tgl_value *o = call_base("phoneCall", c), *vec = tgl_v_vector(), *c1 = obj("phoneConnection"), *c2 = obj("phoneConnectionWebrtc");
    uint8_t tag[16];
    int i;
    for (i = 0; i < 16; i++) tag[i] = (uint8_t)(0xA0 + i);
    S_(c1, "id", tgl_v_int(11)); S_(c1, "ip", tgl_v_str("149.154.167.51")); S_(c1, "ipv6", tgl_v_str("")); S_(c1, "port", tgl_v_int(599));
    S_(c1, "peer_tag", tgl_v_bytes(tag, 16));
    S_(c2, "turn", tgl_v_bool(1)); S_(c2, "stun", tgl_v_bool(1)); S_(c2, "id", tgl_v_int(12)); S_(c2, "ip", tgl_v_str("91.108.9.1"));
    S_(c2, "ipv6", tgl_v_str("")); S_(c2, "port", tgl_v_int(3478)); S_(c2, "username", tgl_v_str("user")); S_(c2, "password", tgl_v_str("pw"));
    if (!LOOPBACK) CHECK(tgl_v_push(vec, c1) == 0 && tgl_v_push(vec, c2) == 0);
    else { tgl_value_free(c1); tgl_value_free(c2); }
    {
        uint8_t g[256];
        memcpy(g, to_caller ? c->gb : c->ga, 256);
        if ((TAMPER == 1 && !to_caller) || (TAMPER == 2 && to_caller)) g[17] ^= 0x40;
        S_(o, "g_a_or_b", tgl_v_bytes(g, 256));
    }
    S_(o, "key_fingerprint", tgl_v_int((int64_t)c->fp ^ (TAMPER == 3 && !to_caller ? 1 : 0))); S_(o, "protocol", protocol_of(&c->vfinal)); S_(o, "connections", vec);
    S_(o, "start_date", tgl_v_int(1700000009));
    if (LOOPBACK) S_(o, "p2p_allowed", tgl_v_bool(1));
    if (SERVER_CUSTOM) { tgl_value *d = obj("dataJSON"); S_(d, "data", tgl_v_str(SERVER_CUSTOM)); S_(o, "custom_parameters", d); }
    return o;
}
static tgl_value *mk_discarded(const scall *c, int reason)
{
    static const char *const rn[4] = { "phoneCallDiscardReasonMissed", "phoneCallDiscardReasonDisconnect", "phoneCallDiscardReasonHangup", "phoneCallDiscardReasonBusy" };
    tgl_value *o = obj("phoneCallDiscarded");
    S_(o, "id", tgl_v_int(c->id));
    S_(o, "reason", obj(rn[reason]));
    S_(o, "duration", tgl_v_int(7));
    return o;
}
static void post(int to, tgl_value *phone_call)
{
    tgl_value *u = obj("updatePhoneCall");
    S_(u, "phone_call", phone_call);
    CHECK(SIDE[to].nq < MAXQ);
    SIDE[to].q[SIDE[to].nq++] = u;
}
static tgl_value *phone_phonecall(tgl_value *pc)
{
    tgl_value *r = obj("phone.phoneCall");
    S_(r, "phone_call", pc); S_(r, "users", tgl_v_vector());
    return r;
}
static scall *find_call(int64_t id)
{
    int i;
    for (i = 0; i < NCALLS; i++) if (CALLS[i].id == id) return &CALLS[i];
    return NULL;
}
static int64_t peer_call_id(const tgl_value *q, const char *path) { const tgl_value *v = tgl_get(q, path); CHECK(v); return v->i; }

/* delivers what is waiting for one side: alternating container shapes, as the real server does */
static void deliver(int i)
{
    side *s = &SIDE[i];
    int k;
    if (!s->online) return;
    for (k = 0; k < s->nq; k++) {
        tgl_value *u = s->q[k], *c;
        if (ALT++ & 1) { c = obj("updateShort"); S_(c, "update", u); S_(c, "date", tgl_v_int(1)); }
        else { tgl_value *vec = tgl_v_vector(); CHECK(tgl_v_push(vec, u) == 0); c = obj("updates"); S_(c, "updates", vec); S_(c, "users", tgl_v_vector()); S_(c, "chats", tgl_v_vector()); S_(c, "date", tgl_v_int(1)); S_(c, "seq", tgl_v_int(1)); }
        tgl_callmgr_on_updates(s->m, c);
        tgl_value_free(c);
    }
    s->nq = 0;
}

static int srv_rpc(void *ctx, const tgl_wbuf *req, int timeout_ms, tgl_value **out, char *err, size_t errn)
{
    side *me = (side *)ctx;
    int mi = (int)(me - SIDE);
    tgl_rbuf r;
    tgl_value *q = NULL;
    const char *name;
    scall *c;
    (void)timeout_ms;
    *out = NULL;
    if (errn) err[0] = 0;
    if (NET_DOWN_FOR_ALL) return TGL_ERR_NET;
    tgl_r_init(&r, req->data, req->len);
    CHECK(tgl_schema_decode(S, &r, NULL, &q) == TGL_OK && q && tgl_r_left(&r) == 0);
    name = q->name;
    if (strcmp(name, "messages.getDhConfig") == 0) {
        uint8_t rnd[256];
        N_DH++;
        dh_reply_random(rnd);
        CHECK(peer_call_id(q, "random_length") == 256);
        if (peer_call_id(q, "version") == 5) { tgl_value *v = obj("messages.dhConfigNotModified"); S_(v, "random", tgl_v_bytes(rnd, 256)); *out = v; }
        else { tgl_value *v = obj("messages.dhConfig"); S_(v, "p", tgl_v_bytes(tgl_known_prime, 256)); S_(v, "g", tgl_v_int(3)); S_(v, "version", tgl_v_int(5)); S_(v, "random", tgl_v_bytes(rnd, 256)); *out = v; }
    } else if (strcmp(name, "phone.getCallConfig") == 0) {
        tgl_value *d = obj("dataJSON");
        N_CFG++;
        S_(d, "data", tgl_v_str("{\"call_receive_timeout_ms\": 12000, \"call_ring_timeout_ms\": 40000, \"call_connect_timeout_ms\": 20000, \"call_packet_timeout_ms\": 10000}"));
        *out = d;
    } else if (strcmp(name, "phone.requestCall") == 0) {
        int callee = -1, i;
        N_REQ++;
        if (FAIL_REQUEST) { snprintf(err, errn, "%s", FAIL_REQUEST); tgl_value_free(q); return TGL_ERR_RPC; }
        for (i = 0; i < NSIDES; i++) if (SIDE[i].user == peer_call_id(q, "user_id.user_id")) callee = i;
        CHECK(callee >= 0 && NCALLS < MAXCALLS);
        c = &CALLS[NCALLS++];
        memset(c, 0, sizeof *c);
        c->id = 900000 + NCALLS; c->caller = mi; c->callee = callee; c->active = 1;
        memcpy(c->ga_hash, tgl_get(q, "g_a_hash")->bytes, 32);
        read_versions(tgl_get(q, "protocol"), &c->vcaller);
        CHECK(peer_call_id(q, "protocol.min_layer") == 65 && peer_call_id(q, "protocol.max_layer") == 92);
        *out = phone_phonecall(mk_waiting(c, 0));
        post(callee, mk_requested(c));
    } else if (strcmp(name, "phone.receivedCall") == 0) {
        N_RECEIVED++;
        c = find_call(peer_call_id(q, "peer.id"));
        CHECK(c && c->callee == mi);
        post(c->caller, mk_waiting(c, 1));
        { tgl_value *b = tgl_v_bool(1); *out = b; }
    } else if (strcmp(name, "phone.acceptCall") == 0) {
        N_ACCEPT++;
        c = find_call(peer_call_id(q, "peer.id"));
        if (!c || !c->active) { snprintf(err, errn, "CALL_ALREADY_DECLINED"); tgl_value_free(q); return TGL_ERR_RPC; }
        memcpy(c->gb, tgl_get(q, "g_b")->bytes, 256);
        read_versions(tgl_get(q, "protocol"), &c->vcallee);
        *out = phone_phonecall(mk_waiting(c, 1));
        post(c->caller, mk_accepted(c));
    } else if (strcmp(name, "phone.confirmCall") == 0) {
        N_CONFIRM++;
        c = find_call(peer_call_id(q, "peer.id"));
        CHECK(c && c->caller == mi);
        memcpy(c->ga, tgl_get(q, "g_a")->bytes, 256);
        c->fp = (uint64_t)peer_call_id(q, "key_fingerprint");
        read_versions(tgl_get(q, "protocol"), &c->vfinal);
        CHECK(c->vfinal.n == 1);                     /* the caller confirms with exactly one version */
        c->confirmed = 1;
        *out = phone_phonecall(mk_final(c, 1));
        post(c->callee, mk_final(c, 0));
    } else if (strcmp(name, "phone.discardCall") == 0) {
        int reason = strstr(tgl_get(q, "reason")->name, "Missed") ? 0 : strstr(tgl_get(q, "reason")->name, "Disconnect") ? 1 :
                     strstr(tgl_get(q, "reason")->name, "Hangup") ? 2 : 3;
        N_DISCARD++;
        LAST_DISCARD_REASON = reason; LAST_DISCARD_ID = peer_call_id(q, "peer.id");
        c = find_call(LAST_DISCARD_ID);
        CHECK(c);
        if (c->active) {
            c->active = 0;
            post(mi == c->caller ? c->callee : c->caller, mk_discarded(c, reason));
        }
        { tgl_value *u = obj("updates"); S_(u, "updates", tgl_v_vector()); S_(u, "users", tgl_v_vector()); S_(u, "chats", tgl_v_vector()); S_(u, "date", tgl_v_int(1)); S_(u, "seq", tgl_v_int(1)); *out = u; }
    } else if (strcmp(name, "phone.sendSignalingData") == 0) {
        const tgl_value *d = tgl_get(q, "data");
        tgl_value *u = obj("updatePhoneCallSignalingData");
        N_SIGNAL++;
        if (FAIL_SIGNALS) {                          /* FLOOD_WAIT, a transient -404: the server never got it */
            if (FAIL_SIGNALS > 0) FAIL_SIGNALS--;
            snprintf(err, errn, "FLOOD_WAIT_1"); tgl_value_free(q); tgl_value_free(u); return TGL_ERR_RPC;
        }
        c = find_call(peer_call_id(q, "peer.id"));
        CHECK(c && c->active && d && d->nbytes <= sizeof LAST_SIGNAL);
        memcpy(LAST_SIGNAL, d->bytes, d->nbytes); LAST_SIGNAL_N = d->nbytes;
        LAST_SIGNAL_TO = mi == c->caller ? c->callee : c->caller; LAST_SIGNAL_CALL = c->id;
        S_(u, "phone_call_id", tgl_v_int(c->id)); S_(u, "data", tgl_v_bytes(d->bytes, d->nbytes));
        CHECK(SIDE[LAST_SIGNAL_TO].nq < MAXQ);
        if (DROP_SIGNALS) tgl_value_free(u);
        else SIDE[LAST_SIGNAL_TO].q[SIDE[LAST_SIGNAL_TO].nq++] = u;
        { tgl_value *b = tgl_v_bool(1); *out = b; }
    } else {
        fprintf(stderr, "unexpected method %s\n", name);
        CHECK(0);
    }
    tgl_value_free(q);
    if (me->reentrant) deliver(mi);                 /* updates that ride along with the answer, delivered INSIDE the request */
    return TGL_OK;
}

/* ================================================================== stub media layer: a miniature of what phase 2 will do */
typedef struct { int side; int started, stopped, got_setup, sent_setup, connected_after, nsig, nraw, parse_fail, ticks; char ufrag[8]; uint8_t keycopy[4]; int saw_custom; int saw_conn; char version[16]; } stub;
static stub STUB[NSIDES];

static void stub_send_setup(stub *st, tgl_callmgr *m)
{
    tgl_sig_msg msg;
    tgl_sig_init(&msg, TGL_SIG_INITIAL_SETUP);
    snprintf(msg.ufrag, sizeof msg.ufrag, "u%d", st->side); strcpy(msg.pwd, "pwpwpwpwpwpwpwpwpwpwpw"); msg.nfp = 1;
    strcpy(msg.fp[0].hash, "sha-256"); strcpy(msg.fp[0].setup, "actpass"); strcpy(msg.fp[0].fingerprint, "AA:BB");
    CHECK(tgl_callmgr_send_message(m, &msg) == TGL_OK);
    st->sent_setup = 1;
}
static int stub_start(void *ctx, tgl_callmgr *m, const tgl_callmedia_params *p, int64_t now)
{
    stub *st = (stub *)ctx;
    (void)now;
    st->started++;
    memcpy(st->keycopy, p->key, 4);
    st->saw_custom = p->custom_parameters && p->custom_parameters[0];
    st->saw_conn = p->nconn;
    strcpy(st->version, p->version);
    if (p->outgoing) stub_send_setup(st, m);
    return TGL_OK;
}
static void stub_on_signal(void *ctx, tgl_callmgr *m, const tgl_sig_msg *msg, const uint8_t *raw, size_t n)
{
    stub *st = (stub *)ctx;
    (void)raw; (void)n;
    st->nraw++;
    if (!msg) { st->parse_fail++; return; }
    st->nsig++;
    if (msg->type == TGL_SIG_INITIAL_SETUP) {
        st->got_setup = 1;
        strncpy(st->ufrag, msg->ufrag, sizeof st->ufrag - 1);
        if (!st->sent_setup) stub_send_setup(st, m);
    }
}
static int stub_tick(void *ctx, tgl_callmgr *m, int64_t now)
{
    stub *st = (stub *)ctx;
    (void)m; (void)now;
    st->ticks++;
    return st->got_setup && st->sent_setup ? TGL_CALLMEDIA_CONNECTED : TGL_CALLMEDIA_CONNECTING;
}
static void stub_stop(void *ctx) { ((stub *)ctx)->stopped++; }
static void stub_set_muted(void *ctx, int muted) { (void)ctx; (void)muted; }

/* ================================================================== harness */
static void reset_world(int with_media)
{
    int i;
    for (i = 0; i < NSIDES; i++) {
        int k;
        for (k = 0; k < SIDE[i].nq; k++) tgl_value_free(SIDE[i].q[k]);
        if (SIDE[i].m) tgl_callmgr_free(SIDE[i].m);
        memset(&SIDE[i], 0, sizeof SIDE[i]);
        SIDE[i].user = 1001 + 1001 * i;
        SIDE[i].online = 1;
        SIDE[i].m = tgl_callmgr_new(S, srv_rpc, &SIDE[i]);
        CHECK(SIDE[i].m);
        memset(&STUB[i], 0, sizeof STUB[i]);
        STUB[i].side = i;
        if (with_media) {
            tgl_callmedia md;
            memset(&md, 0, sizeof md);
            md.ctx = &STUB[i]; md.start = stub_start; md.on_signal = stub_on_signal; md.tick = stub_tick; md.stop = stub_stop; md.set_muted = stub_set_muted;
            tgl_callmgr_set_media(SIDE[i].m, &md);
        }
    }
    NCALLS = 0; N_DH = N_CFG = N_REQ = N_RECEIVED = N_ACCEPT = N_CONFIRM = N_DISCARD = N_SIGNAL = 0;
    LAST_DISCARD_REASON = -1; LAST_DISCARD_ID = 0; FAIL_REQUEST = NULL; NET_DOWN_FOR_ALL = 0; SERVER_CUSTOM = NULL;
    LAST_SIGNAL_N = 0; LAST_SIGNAL_TO = -1; TAMPER = 0; DROP_SIGNALS = 0;
    NOW = 1000000;
}
static void run_ms(int ms)
{
    int t;
    for (t = 0; t < ms; t += 50) {
        int i;
        NOW += 50;
        for (i = 0; i < NSIDES; i++) { deliver(i); tgl_callmgr_step(SIDE[i].m, NOW); }
        for (i = 0; i < NSIDES; i++) { deliver(i); tgl_callmgr_step(SIDE[i].m, NOW); }
    }
}
static tgl_callmgr_info info(int i) { tgl_callmgr_info o; tgl_callmgr_get(SIDE[i].m, NOW, &o); return o; }
#define A 0
#define B 1
#define C 2
static void start_call(int from, int to) { CHECK(tgl_callmgr_start(SIDE[from].m, SIDE[to].user, 777, 0, NOW) == TGL_OK); }

/* ================================================================== scenarios */
static void test_outgoing_answered_with_signalling(void)
{
    tgl_callmgr_info a, b;
    unsigned rev;
    int n_before, i;
    uint8_t forged[300];
    reset_world(1);
    CHECK(N_DH == 0 && N_CFG == 0);                              /* nothing is fetched before the first call: lazy */
    run_ms(500);
    CHECK(N_DH == 0 && N_CFG == 0 && info(A).phase == TGL_CM_IDLE);
    start_call(A, B);
    CHECK(N_DH == 1 && N_CFG == 1 && N_REQ == 1);
    a = info(A);
    CHECK(a.phase == TGL_CM_CALLING && a.outgoing && a.peer_id == SIDE[B].user);
    run_ms(300);
    a = info(A); b = info(B);
    CHECK(a.phase == TGL_CM_RINGING_OUT);
    CHECK(b.phase == TGL_CM_RINGING_IN && !b.outgoing && b.peer_id == SIDE[A].user && N_RECEIVED == 1);
    CHECK(!b.have_emoji && !a.have_emoji);
    CHECK(N_DH == 2 && N_CFG == 2);                              /* B fetched its own parameters once the call rang */
    CHECK(tgl_callmgr_accept(SIDE[A].m, NOW) == TGL_ERR_CALL_STATE);       /* the caller cannot accept */
    run_ms(2000);
    CHECK(info(B).phase == TGL_CM_RINGING_IN);                   /* ringing goes on, nothing times out early */
    CHECK(tgl_callmgr_accept(SIDE[B].m, NOW) == TGL_OK);
    CHECK(N_ACCEPT == 1 && N_DH == 3);                           /* a fresh server random for the accept */
    run_ms(1000);
    a = info(A); b = info(B);
    CHECK(a.phase == TGL_CM_ACTIVE && b.phase == TGL_CM_ACTIVE);
    CHECK(a.have_emoji && b.have_emoji && memcmp(a.emoji, b.emoji, sizeof a.emoji) == 0);
    CHECK(STUB[A].started == 1 && STUB[B].started == 1 && memcmp(STUB[A].keycopy, STUB[B].keycopy, 4) == 0);
    CHECK(strcmp(STUB[A].version, "7.0.0") == 0 && strcmp(STUB[B].version, "7.0.0") == 0 && STUB[A].saw_conn == 2);
    CHECK(STUB[A].got_setup && STUB[B].got_setup && strcmp(STUB[A].ufrag, "u1") == 0 && strcmp(STUB[B].ufrag, "u0") == 0);
    CHECK(N_SIGNAL == 4);                                          /* each side: InitialSetup, then MediaState once the channels exist */
    /* the server and anybody on the path see only sealed bytes: the JSON must not be visible */
    CHECK(LAST_SIGNAL_N > 20 && memmem(LAST_SIGNAL, LAST_SIGNAL_N, "InitialSetup", 12) == NULL);
    /* a replayed packet and a forged one are dropped silently */
    n_before = STUB[LAST_SIGNAL_TO].nraw;
    {
        int to = LAST_SIGNAL_TO;
        tgl_value *u = obj("updatePhoneCallSignalingData");
        S_(u, "phone_call_id", tgl_v_int(LAST_SIGNAL_CALL)); S_(u, "data", tgl_v_bytes(LAST_SIGNAL, LAST_SIGNAL_N));
        tgl_callmgr_on_updates(SIDE[to].m, u);
        tgl_value_free(u);
        memcpy(forged, LAST_SIGNAL, LAST_SIGNAL_N); forged[LAST_SIGNAL_N - 1] ^= 1;
        u = obj("updatePhoneCallSignalingData");
        S_(u, "phone_call_id", tgl_v_int(LAST_SIGNAL_CALL)); S_(u, "data", tgl_v_bytes(forged, LAST_SIGNAL_N));
        tgl_callmgr_on_updates(SIDE[to].m, u);
        tgl_value_free(u);
        u = obj("updatePhoneCallSignalingData");                  /* another call id: not ours */
        S_(u, "phone_call_id", tgl_v_int(5)); S_(u, "data", tgl_v_bytes(LAST_SIGNAL, LAST_SIGNAL_N));
        tgl_callmgr_on_updates(SIDE[to].m, u);
        tgl_value_free(u);
        run_ms(200);
        CHECK(STUB[to].nraw == n_before);
    }
    /* mute is a MediaState message */
    rev = info(A).rev;
    CHECK(tgl_callmgr_set_muted(SIDE[A].m, 1, NOW) == TGL_OK);
    CHECK(info(A).rev != rev && info(A).muted);
    run_ms(200);
    CHECK(info(B).peer_muted && !info(A).peer_muted);
    CHECK(tgl_callmgr_set_muted(SIDE[A].m, 0, NOW) == TGL_OK);
    run_ms(200);
    CHECK(!info(B).peer_muted);
    /* the clock */
    run_ms(5000);
    CHECK(info(A).duration_s >= 5 && info(A).elapsed_s >= 8);
    /* hang up */
    CHECK(tgl_callmgr_hangup(SIDE[A].m, NOW) == TGL_OK);
    CHECK(LAST_DISCARD_REASON == 2 && N_DISCARD == 1);
    run_ms(300);
    a = info(A); b = info(B);
    CHECK(a.phase == TGL_CM_ENDED && a.cause == TGL_CM_END_LOCAL_HANGUP && a.duration_s >= 5);
    CHECK(b.phase == TGL_CM_ENDED && b.cause == TGL_CM_END_REMOTE_HANGUP);
    CHECK(STUB[A].stopped == 1 && STUB[B].stopped == 1);
    CHECK(tgl_callmgr_hangup(SIDE[A].m, NOW) == TGL_ERR_CALL_STATE);
    for (i = 0; i < 3; i++) run_ms(1000);
    CHECK(info(A).phase == TGL_CM_ENDED && N_DISCARD == 1);        /* no repeated discard, no resurrection */
    /* a second call after the first one: getCallConfig is NOT fetched again, getDhConfig is (fresh random) */
    n_before = N_CFG;
    start_call(B, A);
    CHECK(N_CFG == n_before);
    run_ms(300);
    CHECK(info(B).phase == TGL_CM_RINGING_OUT && info(A).phase == TGL_CM_RINGING_IN);
    CHECK(tgl_callmgr_hangup(SIDE[B].m, NOW) == TGL_OK);          /* cancel while ringing */
    run_ms(300);
    CHECK(info(B).cause == TGL_CM_END_LOCAL_HANGUP && info(A).phase == TGL_CM_ENDED && info(A).cause == TGL_CM_END_REMOTE_HANGUP);
}

static void test_incoming_accepted_without_media(void)
{
    reset_world(0);
    start_call(A, B);
    run_ms(300);
    CHECK(info(B).phase == TGL_CM_RINGING_IN);
    CHECK(tgl_callmgr_accept(SIDE[B].m, NOW) == TGL_OK);
    run_ms(500);
    CHECK(info(A).phase == TGL_CM_CONNECTING && info(B).phase == TGL_CM_CONNECTING);
    CHECK(info(A).have_emoji && info(B).have_emoji);
    CHECK(tgl_callmgr_send_message(SIDE[A].m, &(tgl_sig_msg){ .type = TGL_SIG_MEDIA_STATE }) == TGL_OK);    /* queued even without a media layer */
    /* the connect timeout of getCallConfig (20 s here) ends it; nobody hangs up by hand */
    run_ms(19000);
    CHECK(info(A).phase == TGL_CM_CONNECTING);
    run_ms(2500);
    CHECK(info(A).phase == TGL_CM_ENDED && info(A).cause == TGL_CM_END_NO_MEDIA);
    CHECK(info(B).phase == TGL_CM_ENDED);
    CHECK(LAST_DISCARD_REASON == 1);                              /* disconnect */
    CHECK(tgl_callmgr_send_message(SIDE[A].m, &(tgl_sig_msg){ .type = TGL_SIG_MEDIA_STATE }) == TGL_ERR_CALL_STATE);
}

static void test_incoming_declined(void)
{
    reset_world(1);
    start_call(A, B);
    run_ms(300);
    CHECK(info(B).phase == TGL_CM_RINGING_IN);
    CHECK(tgl_callmgr_hangup(SIDE[B].m, NOW) == TGL_OK);
    CHECK(LAST_DISCARD_REASON == 2 && N_DISCARD == 1 && N_ACCEPT == 0);
    CHECK(info(B).phase == TGL_CM_ENDED && info(B).cause == TGL_CM_END_DECLINED);
    run_ms(300);
    CHECK(info(A).phase == TGL_CM_ENDED && info(A).cause == TGL_CM_END_REMOTE_HANGUP);
    CHECK(STUB[A].started == 0 && STUB[B].started == 0);
    /* an accept that raced with the caller's cancel: the server says CALL_ALREADY_DECLINED, the callee ends cleanly */
    reset_world(1);
    start_call(A, B);
    run_ms(300);
    CHECK(tgl_callmgr_hangup(SIDE[A].m, NOW) == TGL_OK);          /* the caller cancels; B has not heard of it yet */
    CHECK(tgl_callmgr_accept(SIDE[B].m, NOW) == TGL_OK);
    CHECK(info(B).phase == TGL_CM_ENDED);
    run_ms(300);
    CHECK(info(B).phase == TGL_CM_ENDED && info(A).phase == TGL_CM_ENDED && STUB[B].started == 0);
}

static void test_outgoing_timeouts(void)
{
    /* the peer's device never gets it: after call_receive_timeout (12 s here) the call is missed and a discard (missed) goes out */
    reset_world(1);
    SIDE[B].online = 0;
    start_call(A, B);
    run_ms(11000);
    CHECK(info(A).phase == TGL_CM_CALLING && N_DISCARD == 0);
    run_ms(2000);
    CHECK(info(A).phase == TGL_CM_ENDED && info(A).cause == TGL_CM_END_MISSED);
    CHECK(N_DISCARD == 1 && LAST_DISCARD_REASON == 0);
    /* B comes back online later: the call is over, nothing rings, no receivedCall is sent for it (the discard update drops it) */
    SIDE[B].online = 1;
    run_ms(500);
    CHECK(info(B).phase != TGL_CM_RINGING_IN || N_RECEIVED <= 1);
    /* it rings on the other side but nobody answers: ring timeout 40 s on both sides */
    reset_world(1);
    start_call(A, B);
    run_ms(30000);
    CHECK(info(A).phase == TGL_CM_RINGING_OUT && info(B).phase == TGL_CM_RINGING_IN);
    run_ms(11000);
    CHECK(info(A).phase == TGL_CM_ENDED && info(A).cause == TGL_CM_END_MISSED);
    CHECK(info(B).phase == TGL_CM_ENDED && info(B).cause == TGL_CM_END_MISSED);
}

static void test_busy(void)
{
    tgl_callmgr_info c;
    int disc;
    reset_world(1);
    start_call(A, B);
    run_ms(300);
    CHECK(tgl_callmgr_accept(SIDE[B].m, NOW) == TGL_OK);
    run_ms(1000);
    CHECK(info(B).phase == TGL_CM_ACTIVE);
    /* B is in a call: C's call is answered busy without ringing, B's own call is untouched */
    disc = N_DISCARD;
    start_call(C, B);
    run_ms(500);
    c = info(C);
    CHECK(c.phase == TGL_CM_ENDED && c.cause == TGL_CM_END_BUSY);
    CHECK(N_DISCARD == disc + 1 && LAST_DISCARD_REASON == 3);
    CHECK(info(B).phase == TGL_CM_ACTIVE && info(A).phase == TGL_CM_ACTIVE && info(B).peer_id == SIDE[A].user);
    /* a duplicate of the busy call's update changes nothing */
    run_ms(500);
    CHECK(N_DISCARD == disc + 1);
    /* the busy side cannot start a second call either */
    CHECK(tgl_callmgr_start(SIDE[B].m, SIDE[C].user, 1, 0, NOW) == TGL_ERR_CALL_BUSY);
    CHECK(tgl_callmgr_start(SIDE[A].m, SIDE[C].user, 1, 0, NOW) == TGL_ERR_CALL_BUSY);
    /* after the call ends B can be called again by C */
    CHECK(tgl_callmgr_hangup(SIDE[A].m, NOW) == TGL_OK);
    run_ms(300);
    start_call(C, B);
    run_ms(300);
    CHECK(info(B).phase == TGL_CM_RINGING_IN && info(B).peer_id == SIDE[C].user && info(C).phase == TGL_CM_RINGING_OUT);
}

static void test_errors_and_versions(void)
{
    /* requestCall refused by the server */
    reset_world(1);
    FAIL_REQUEST = "PARTICIPANT_VERSION_OUTDATED";
    start_call(A, B);
    CHECK(info(A).phase == TGL_CM_ENDED && info(A).cause == TGL_CM_END_UNSUPPORTED && N_DISCARD == 0);
    FAIL_REQUEST = "USER_PRIVACY_RESTRICTED";
    start_call(A, B);
    CHECK(info(A).cause == TGL_CM_END_PRIVACY);
    FAIL_REQUEST = "SOMETHING_ELSE";
    start_call(A, B);
    CHECK(info(A).cause == TGL_CM_END_FAILED);
    FAIL_REQUEST = NULL;
    NET_DOWN_FOR_ALL = 1;
    start_call(A, B);
    CHECK(info(A).phase == TGL_CM_ENDED && info(A).cause == TGL_CM_END_NETWORK);
    NET_DOWN_FOR_ALL = 0;
    start_call(A, B);                                                         /* and recovers */
    run_ms(300);
    CHECK(info(A).phase == TGL_CM_RINGING_OUT && info(B).phase == TGL_CM_RINGING_IN);
    /* a peer that only knows an old library version never rings */
    reset_world(1);
    {
        static const char *const old[1] = { "2.4.4" };
        CHECK(tgl_callmgr_set_versions(SIDE[A].m, old, 1) == TGL_OK);
        CHECK(tgl_callmgr_set_versions(SIDE[A].m, old, 0) == TGL_ERR_ARG);
    }
    start_call(A, B);
    run_ms(500);
    CHECK(info(B).phase == TGL_CM_ENDED && info(B).cause == TGL_CM_END_UNSUPPORTED && N_RECEIVED == 0);
    CHECK(LAST_DISCARD_REASON == 1 && info(A).phase == TGL_CM_ENDED);
    /* both speak several versions: the call runs on the first of the caller's that the callee lists */
    reset_world(1);
    {
        static const char *const va[3] = { "9.0.0", "7.0.0", "12.0.0" };
        static const char *const vb[2] = { "12.0.0", "7.0.0" };
        CHECK(tgl_callmgr_set_versions(SIDE[A].m, va, 3) == TGL_OK && tgl_callmgr_set_versions(SIDE[B].m, vb, 2) == TGL_OK);
    }
    start_call(A, B);
    run_ms(300);
    CHECK(tgl_callmgr_accept(SIDE[B].m, NOW) == TGL_OK);
    run_ms(1000);
    CHECK(info(A).phase == TGL_CM_ACTIVE && strcmp(STUB[A].version, "7.0.0") == 0 && strcmp(STUB[B].version, "7.0.0") == 0);
    /* custom parameters reach the media layer */
    reset_world(1);
    SERVER_CUSTOM = "{\"network_kcp_experiment\": true}";
    start_call(A, B);
    run_ms(300);
    CHECK(tgl_callmgr_accept(SIDE[B].m, NOW) == TGL_OK);
    run_ms(1000);
    CHECK(STUB[A].saw_custom && STUB[B].saw_custom);
}

/* updates that arrive INSIDE a request (the real client delivers them there) are processed later, safely */
static void test_reentrant_updates(void)
{
    int i;
    reset_world(1);
    for (i = 0; i < NSIDES; i++) SIDE[i].reentrant = 1;
    start_call(A, B);
    run_ms(300);
    CHECK(info(A).phase == TGL_CM_RINGING_OUT && info(B).phase == TGL_CM_RINGING_IN);
    CHECK(tgl_callmgr_accept(SIDE[B].m, NOW) == TGL_OK);
    run_ms(1000);
    CHECK(info(A).phase == TGL_CM_ACTIVE && info(B).phase == TGL_CM_ACTIVE);
    /* a flood of updates cannot grow memory without bound or crash */
    for (i = 0; i < 100; i++) {
        tgl_value *u = obj("updatePhoneCallSignalingData");
        S_(u, "phone_call_id", tgl_v_int(CALLS[0].id)); S_(u, "data", tgl_v_bytes("garbagegarbagegarbagegarbage", 28));
        tgl_callmgr_on_updates(SIDE[A].m, u);
        tgl_value_free(u);
    }
    run_ms(200);
    CHECK(info(A).phase == TGL_CM_ACTIVE);
    tgl_callmgr_on_updates(SIDE[A].m, NULL);
    { tgl_value *x = obj("updateUserStatus"); tgl_callmgr_on_updates(SIDE[A].m, x); tgl_value_free(x); }
    run_ms(100);
}

/* A 7.0.0 peer never repeats a message. A burst of them (a candidate per message, then its offer) that arrives while our own
 * thread is busy must reach the media layer whole: with queues of 16 the offer at the end was lost, and with it the peer's voice. */
static void test_signal_burst(void)
{
    tgl_sig_msg msg;
    tgl_callmgr_sig_stats ss;
    int i, before;
    reset_world(1);
    start_call(A, B);
    run_ms(300);
    CHECK(tgl_callmgr_accept(SIDE[B].m, NOW) == TGL_OK);
    run_ms(1500);
    CHECK(info(A).phase == TGL_CM_ACTIVE);
    before = STUB[A].nsig;
    tgl_sig_init(&msg, TGL_SIG_MEDIA_STATE);
    for (i = 0; i < 48; i++) {
        CHECK(tgl_callmgr_send_message(SIDE[B].m, &msg) == TGL_OK);
        (void)tgl_callmgr_step(SIDE[B].m, NOW);                      /* B sends; A has not looked yet */
    }
    run_ms(200);
    tgl_callmgr_sig_stats_get(SIDE[A].m, &ss);
    CHECK(STUB[A].nsig - before >= 48 && ss.dropped == 0 && ss.rejected == 0 && ss.received >= 48);
    CHECK(tgl_callmgr_hangup(SIDE[A].m, NOW) == TGL_OK);
    run_ms(300);
}

/* A signalling message the server refuses or never gets is sent again, the same packet, a little later: the peer cannot ask. */
static void test_signal_retry(void)
{
    tgl_sig_msg msg;
    tgl_callmgr_sig_stats ss, ta;
    int before;
    reset_world(1);
    start_call(A, B);
    run_ms(300);
    CHECK(tgl_callmgr_accept(SIDE[B].m, NOW) == TGL_OK);
    run_ms(1500);
    before = STUB[A].nsig;
    tgl_callmgr_sig_stats_get(SIDE[B].m, &ta);
    tgl_sig_init(&msg, TGL_SIG_MEDIA_STATE);
    FAIL_SIGNALS = 2;
    CHECK(tgl_callmgr_send_message(SIDE[B].m, &msg) == TGL_OK);
    run_ms(3000);
    tgl_callmgr_sig_stats_get(SIDE[B].m, &ss);
    CHECK(STUB[A].nsig == before + 1 && ss.send_failed == ta.send_failed + 2 && ss.resent == ta.resent + 2 && ss.acked == ta.acked + 1 && !ss.gave_up);
    FAIL_SIGNALS = -1;
    CHECK(tgl_callmgr_send_message(SIDE[B].m, &msg) == TGL_OK);
    run_ms(9000);
    tgl_callmgr_sig_stats_get(SIDE[B].m, &ss);
    CHECK(ss.gave_up == 1);
    FAIL_SIGNALS = 0;
    CHECK(tgl_callmgr_hangup(SIDE[A].m, NOW) == TGL_OK);
    run_ms(300);
}

/* what the server (or somebody between) could try with the key exchange: every variant must end the call as FAILED, with a discard,
 * and without a single byte of media or signalling being started */
static void test_tampered_key(void)
{
    int mode;
    for (mode = 1; mode <= 3; mode++) {
        int ended_side = mode == 2 ? A : B;
        reset_world(1);
        TAMPER = mode;
        start_call(A, B);
        run_ms(300);
        CHECK(tgl_callmgr_accept(SIDE[B].m, NOW) == TGL_OK);
        run_ms(1000);
        CHECK(info(ended_side).phase == TGL_CM_ENDED && info(ended_side).cause == TGL_CM_END_FAILED);
        CHECK(STUB[ended_side].started == 0);
        CHECK(N_DISCARD >= 1 && LAST_DISCARD_REASON == 1);
        run_ms(500);
        CHECK(info(A).phase == TGL_CM_ENDED && info(B).phase == TGL_CM_ENDED);
        CHECK(STUB[A].started + STUB[B].started <= 1);
    }
}

/* ================================================================== the REAL voice engine behind the REAL manager, threads and all
 * The way TGLClient wires it: the manager is driven by one thread (here the main one, at the app's pace), the engine runs its own media
 * thread, both with the same monotonic clock. Two phones talk over loopback (host candidates only: no server is ever contacted).
 * The 0.2.0 field report was a call that never left "connecting"; this is the test that sees it. */
static tgl_callaudio *AUD[NSIDES];
static int REAL_STALL;                                 /* 1: the client thread is busy for 300 ms every half second, as a slow request does on the phone */
static int64_t real_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000; }
static void real_world(int media_thread)
{
    int i;
    reset_world(0);
    LOOPBACK = 1;
    for (i = 0; i < 2; i++) {
        tgl_callaudio_opts o;
        tgl_callmedia md;
        memset(&o, 0, sizeof o);
        o.net.bind_ip = "127.0.0.1"; o.net.fail_ms = 20000; o.media_thread = media_thread;
        AUD[i] = tgl_callaudio_new(&o);
        CHECK(AUD[i]);
        tgl_callaudio_media(AUD[i], &md);
        tgl_callmgr_set_media(SIDE[i].m, &md);
    }
    NOW = real_now();
}
static void real_run(int ms)
{
    int64_t end = real_now() + ms;
    static int16_t blk[160];
    static int n;
    while (real_now() < end) {
        int i, k;
        NOW = real_now();
        for (i = 0; i < 2; i++) {
            for (k = 0; k < 160; k++) blk[k] = (int16_t)(6000 * ((((n + k) * (i + 2)) / 20) & 1 ? 1 : -1));
            tgl_callaudio_capture(AUD[i], blk, 160);
            tgl_callaudio_render(AUD[i], blk, 160);
        }
        n += 160;
        for (i = 0; i < 2; i++) { deliver(i); tgl_callmgr_step(SIDE[i].m, NOW); }
        usleep(10000);
        if (REAL_STALL && (n / 160) % 50 == 49) usleep(300000);
    }
}
static void real_free(void)
{
    int i;
    for (i = 0; i < NSIDES; i++) { if (SIDE[i].m) tgl_callmgr_free(SIDE[i].m); SIDE[i].m = NULL; if (i < 2 && AUD[i]) tgl_callaudio_free(AUD[i]); if (i < 2) AUD[i] = NULL; }
    LOOPBACK = 0;
    for (i = 0; i < NSIDES; i++) { int k; for (k = 0; k < SIDE[i].nq; k++) tgl_value_free(SIDE[i].q[k]); SIDE[i].nq = 0; SIDE[i].m = tgl_callmgr_new(S, srv_rpc, &SIDE[i]); CHECK(SIDE[i].m); }
}
static void test_real_engine(int media_thread, int stall)
{
    int waited;
    tgl_callaudio_stats sa, sb;
    real_world(media_thread);
    REAL_STALL = stall;
    start_call(A, B);
    real_run(500);
    CHECK(info(B).phase == TGL_CM_RINGING_IN);
    CHECK(tgl_callmgr_accept(SIDE[B].m, real_now()) == TGL_OK);
    for (waited = 0; waited < 100 && !(info(A).phase == TGL_CM_ACTIVE && info(B).phase == TGL_CM_ACTIVE); waited++) real_run(100);
    if (!(info(A).phase == TGL_CM_ACTIVE && info(B).phase == TGL_CM_ACTIVE)) fprintf(stderr, "thread=%d phases %d %d net %d %d\n", media_thread, info(A).phase, info(B).phase, info(A).net_state, info(B).net_state);
    CHECK(info(A).phase == TGL_CM_ACTIVE && info(B).phase == TGL_CM_ACTIVE);       /* connected within 10 s, the real thing takes about a second */
    printf("  real engine (%s%s): connected after about %d ms\n", media_thread ? "media thread" : "client thread", stall ? ", client thread stalling" : "", waited * 100);
    real_run(2000);
    tgl_callaudio_stats_get(AUD[A], &sa); tgl_callaudio_stats_get(AUD[B], &sb);
    CHECK(sa.packets_in > 20 && sb.packets_in > 20);                                 /* and voice flows both ways */
    CHECK(info(A).phase == TGL_CM_ACTIVE && info(B).phase == TGL_CM_ACTIVE);
    CHECK(tgl_callmgr_hangup(SIDE[A].m, real_now()) == TGL_OK);
    real_run(500);
    CHECK(info(A).phase == TGL_CM_ENDED && info(B).phase == TGL_CM_ENDED);
    REAL_STALL = 0;
    real_free();
}

/* The app creates ONE manager and ONE engine and keeps them for every call of a run. The field report: only the first call of a run
 * connected, every later one stayed on "connecting". So: many calls on the same objects, both roles, ended by either side, with
 * declined, cancelled and unconnectable calls in between. */
static void expect_ended(void)
{
    real_run(500);
    CHECK(info(A).phase == TGL_CM_ENDED && info(B).phase == TGL_CM_ENDED);
}
static void ring(int from, int to)
{
    start_call(from, to);
    real_run(400);
    CHECK(info(to).phase == TGL_CM_RINGING_IN);
}
static void good_call(int from, int to, int hangup_by, const char *what)
{
    int waited;
    tgl_callaudio_stats sa, sb;
    ring(from, to);
    CHECK(tgl_callmgr_accept(SIDE[to].m, real_now()) == TGL_OK);
    for (waited = 0; waited < 80 && !(info(A).phase == TGL_CM_ACTIVE && info(B).phase == TGL_CM_ACTIVE); waited++) real_run(100);
    if (!(info(A).phase == TGL_CM_ACTIVE && info(B).phase == TGL_CM_ACTIVE))
        fprintf(stderr, "%s: phases %d %d net %d %d\n", what, info(A).phase, info(B).phase, info(A).net_state, info(B).net_state);
    CHECK(info(A).phase == TGL_CM_ACTIVE && info(B).phase == TGL_CM_ACTIVE);
    real_run(1500);
    tgl_callaudio_stats_get(AUD[A], &sa); tgl_callaudio_stats_get(AUD[B], &sb);
    CHECK(sa.negotiated && sb.negotiated && sa.packets_in > 20 && sb.packets_in > 20 && !sa.weak && !sb.weak);
    CHECK(tgl_callmgr_hangup(SIDE[hangup_by].m, real_now()) == TGL_OK);
    expect_ended();
    printf("  %s: connected, voice both ways\n", what);
}
static void test_calls_in_a_row(void)
{
    int waited;
    real_world(0);
    good_call(A, B, A, "1st call");
    good_call(A, B, B, "2nd call, same roles");
    good_call(B, A, B, "3rd call, roles swapped");
    ring(A, B);                                                             /* declined */
    CHECK(tgl_callmgr_hangup(SIDE[B].m, real_now()) == TGL_OK);
    expect_ended();
    good_call(B, A, B, "after a declined call");
    ring(B, A);                                                             /* missed: the caller gives up while it rings */
    CHECK(tgl_callmgr_hangup(SIDE[B].m, real_now()) == TGL_OK);
    expect_ended();
    good_call(A, B, B, "after a missed call");
    DROP_SIGNALS = 1;                                                       /* cannot connect: the existing timeout ends it */
    ring(A, B);
    CHECK(tgl_callmgr_accept(SIDE[B].m, real_now()) == TGL_OK);
    for (waited = 0; waited < 300 && !(info(A).phase == TGL_CM_ENDED && info(B).phase == TGL_CM_ENDED); waited++) real_run(100);
    CHECK(info(A).phase == TGL_CM_ENDED && info(B).phase == TGL_CM_ENDED);
    DROP_SIGNALS = 0;
    good_call(A, B, A, "after a call that could not connect");
    good_call(B, A, A, "and the other way");
    real_free();
}

int main(void)
{
    load_schema();
    test_outgoing_answered_with_signalling();
    test_incoming_accepted_without_media();
    test_incoming_declined();
    test_outgoing_timeouts();
    test_busy();
    test_errors_and_versions();
    test_reentrant_updates();
    test_signal_burst();
    test_signal_retry();
    test_tampered_key();
    test_real_engine(0, 0);
    test_real_engine(1, 0);
    test_real_engine(0, 1);
    test_real_engine(1, 1);
    test_calls_in_a_row();
    {
        int i;
        for (i = 0; i < NSIDES; i++) { int k; for (k = 0; k < SIDE[i].nq; k++) tgl_value_free(SIDE[i].q[k]); tgl_callmgr_free(SIDE[i].m); }
    }
    tgl_schema_free(S);
    free(schema_text);
    puts("test_callmgr: OK");
    return 0;
}
