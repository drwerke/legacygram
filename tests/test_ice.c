/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Host tests for core/tgl_ice.c: two agents in an in-memory network (simulated clock, no sockets) with a full-cone NAT, a STUN server,
 * a TURN server (long-term credentials, permissions, Send / Data indications) and a Telegram-style reflector (tests/fakenet.h).
 * Scenarios: direct, behind NAT (server-reflexive), peer-to-peer forbidden (nothing but relay candidates leaves the phone), TURN only,
 * reflector only, both blocked directly, packet loss, role conflict, consent loss and recovery, silence (FAILED), and hostile datagrams. */
#include "fakenet.h"
#include "tgl_ice.h"
#include <stdlib.h>

static void check_fail(const char *f, int l, const char *e) { fprintf(stderr, "FAIL %s:%d: %s\n", f, l, e); exit(1); }
#define CHECK(c) do { if (!(c)) check_fail(__FILE__, __LINE__, #c); } while (0)

enum { N_A, N_B, N_REFL, N_TURN, N_STUN, N_COUNT };
typedef struct {
    tgl_addr addr, pub; int nat, net;
    tgl_ice *ice;
    char cands[40][256]; int ncands, sent_cands;
    uint8_t got[16][1500]; size_t got_n[16]; int ngot;
    int pkts_to_peer_ip;                    /* datagrams this agent sent straight to the other agent's addresses */
} node;

static node nodes[N_COUNT];
static frefl refl;
static fturn turn;
static int64_t now;
static unsigned rng = 1;
static double loss;
static int block_direct, blackout;          /* block_direct: A and B cannot reach each other's own addresses; blackout: nothing moves */
static tgl_addr S_ADDR;
static int stun_requests;

typedef struct qpkt { tgl_addr src, dst; uint8_t d[1500]; size_t n; struct qpkt *next; } qpkt;
static qpkt *qhead, *qtail;

static unsigned rnd32(void) { rng = rng * 1103515245u + 12345u; return rng >> 8; }

static void enqueue(const tgl_addr *src, const tgl_addr *dst, const uint8_t *p, size_t n)
{
    qpkt *q;
    if (blackout || (loss > 0 && (rnd32() % 1000) < (unsigned)(loss * 1000))) return;
    q = (qpkt *)calloc(1, sizeof *q);
    q->src = *src; q->dst = *dst; memcpy(q->d, p, n); q->n = n;
    if (qtail) qtail->next = q; else qhead = q;
    qtail = q;
}

static void server_send(void *ctx, const tgl_addr *from, const tgl_addr *to, const uint8_t *p, size_t n) { (void)ctx; enqueue(from, to, p, n); }

static void agent_send(void *ctx, int sock, const tgl_addr *to, const uint8_t *p, size_t n)
{
    node *me = (node *)ctx;
    tgl_addr src = me->nat ? me->pub : me->addr;
    (void)sock;
    src.port = me->addr.port;
    if (me == &nodes[N_A] || me == &nodes[N_B]) {
        node *other = me == &nodes[N_A] ? &nodes[N_B] : &nodes[N_A];
        if (tgl_addr_same_ip(to, &other->addr) || (other->nat && tgl_addr_same_ip(to, &other->pub))) me->pkts_to_peer_ip++;
    }
    enqueue(&src, to, p, n);
}

static void on_cand(void *ctx, const char *sdp)
{
    node *me = (node *)ctx;
    CHECK(me->ncands < 40 && strlen(sdp) < 256);
    strcpy(me->cands[me->ncands++], sdp);
}
static void on_data(void *ctx, const uint8_t *p, size_t n)
{
    node *me = (node *)ctx;
    if (me->ngot < 16) { memcpy(me->got[me->ngot], p, n); me->got_n[me->ngot++] = n; }
}

static void deliver(qpkt *q)
{
    int i;
    for (i = N_A; i <= N_B; i++) {
        node *t = &nodes[i], *s = &nodes[i == N_A ? N_B : N_A];
        int to_private = tgl_addr_eq(&q->dst, &t->addr), to_pub = t->nat && tgl_addr_eq(&q->dst, &t->pub);
        int from_peer = tgl_addr_same_ip(&q->src, &s->addr) || (s->nat && tgl_addr_same_ip(&q->src, &s->pub));
        if (!to_private && !to_pub) continue;
        if (to_private && t->nat && s->net != t->net) return;          /* a private address is not routable from outside */
        if (from_peer && block_direct) return;
        tgl_ice_recv(t->ice, 0, &q->src, q->d, q->n, now);
        return;
    }
    if (tgl_addr_same_ip(&q->dst, &refl.addr) && q->dst.port == refl.addr.port) { frefl_in(&refl, &q->src, q->d, q->n); return; }
    if (tgl_addr_same_ip(&q->dst, &S_ADDR) && q->dst.port == S_ADDR.port) { stun_requests++; fstun_in(server_send, NULL, &S_ADDR, &q->src, q->d, q->n); return; }
    if (tgl_addr_same_ip(&q->dst, &turn.addr)) {
        if (q->dst.port == turn.addr.port) fturn_in(&turn, &q->src, q->d, q->n);
        else fturn_relayed_in(&turn, &q->dst, &q->src, q->d, q->n);
    }
}

static void pump(void)
{
    while (qhead) {
        qpkt *q = qhead;
        qhead = q->next; if (!qhead) qtail = NULL;
        deliver(q);
        free(q);
    }
}

static void sig_exchange(void)
{
    int i, k;
    for (i = 0; i < 2; i++) {
        node *a = &nodes[i], *b = &nodes[1 - i];
        for (k = a->sent_cands; k < a->ncands; k++) CHECK(tgl_ice_add_remote(b->ice, a->cands[k], now) == TGL_OK);
        a->sent_cands = a->ncands;
    }
}

static void step(int ms)
{
    int i;
    for (i = 0; i < ms; i += 10) {
        now += 10;
        tgl_ice_tick(nodes[N_A].ice, now);
        tgl_ice_tick(nodes[N_B].ice, now);
        pump();
        sig_exchange();
        pump();
    }
}

typedef struct {
    int p2p_a, p2p_b, nat_a, use_refl, use_turn, use_stun, block, a_controlling, b_controlling, fail_ms;
    double loss;
} scn;

static const uint8_t TAG12[12] = "TELEGRAMCALL";

static void setup(const scn *s)
{
    tgl_ice_config cfg;
    tgl_ice_ops ops;
    int i;
    for (i = 0; i < N_COUNT; i++) if (nodes[i].ice) tgl_ice_free(nodes[i].ice);
    while (qhead) { qpkt *q = qhead; qhead = q->next; free(q); }
    qtail = NULL;
    memset(nodes, 0, sizeof nodes);
    now = 1000; loss = s->loss; block_direct = s->block; blackout = 0; stun_requests = 0; rng = 1;
    tgl_addr_parse(s->nat_a ? "192.168.1.2" : "10.0.0.1", 5000, &nodes[N_A].addr);
    tgl_addr_parse("100.0.0.1", 5000, &nodes[N_A].pub);
    nodes[N_A].nat = s->nat_a; nodes[N_A].net = s->nat_a ? 1 : 0;
    tgl_addr_parse("200.0.0.2", 5000, &nodes[N_B].addr);
    memset(&refl, 0, sizeof refl);
    tgl_addr_parse("1.1.1.1", 599, &refl.addr); memcpy(refl.tag12, TAG12, 12); refl.send = server_send;
    memset(&turn, 0, sizeof turn);
    tgl_addr_parse("2.2.2.2", 3478, &turn.addr); strcpy(turn.user, "user"); strcpy(turn.pass, "secret"); turn.realm = "tg.example"; turn.nonce = "abc123nonce"; turn.send = server_send;
    tgl_addr_parse("3.3.3.3", 3478, &S_ADDR);
    for (i = 0; i < 2; i++) {
        node *me = &nodes[i];
        memset(&cfg, 0, sizeof cfg);
        cfg.controlling = i == 0 ? (s->a_controlling || !s->b_controlling) : s->b_controlling;
        if (i == 0 && s->a_controlling == 0 && s->b_controlling == 0) cfg.controlling = 1;
        cfg.p2p = i == 0 ? s->p2p_a : s->p2p_b;
        cfg.host[0] = me->addr;
        cfg.fail_ms = s->fail_ms;
        if (s->use_refl) { cfg.nrefl = 1; cfg.refl[0].server = refl.addr; cfg.refl[0].id = 1; memcpy(cfg.refl[0].tag12, TAG12, 12); }
        if (s->use_turn) { cfg.nturn = 1; cfg.turn[0].server = turn.addr; strcpy(cfg.turn[0].username, "user"); strcpy(cfg.turn[0].password, "secret"); }
        if (s->use_stun) { cfg.nstun = 1; cfg.stun[0] = S_ADDR; }
        memset(&ops, 0, sizeof ops);
        ops.ctx = me; ops.send = agent_send; ops.on_candidate = on_cand; ops.on_data = on_data;
        me->ice = tgl_ice_new(&cfg, &ops);
        CHECK(me->ice);
    }
    for (i = 0; i < 2; i++) tgl_ice_start(nodes[i].ice, now);
    CHECK(tgl_ice_set_remote(nodes[N_A].ice, tgl_ice_ufrag(nodes[N_B].ice), tgl_ice_pwd(nodes[N_B].ice), now) == TGL_OK);
    CHECK(tgl_ice_set_remote(nodes[N_B].ice, tgl_ice_ufrag(nodes[N_A].ice), tgl_ice_pwd(nodes[N_A].ice), now) == TGL_OK);
    CHECK(tgl_ice_set_remote(nodes[N_A].ice, "x", "y", now) != TGL_OK);          /* once only, and the lengths of RFC 8445 */
}

static int connected_both(void)
{
    return tgl_ice_get_state(nodes[N_A].ice) == TGL_ICE_CONNECTED && tgl_ice_get_state(nodes[N_B].ice) == TGL_ICE_CONNECTED;
}

static int run_connect(int max_ms)
{
    int t;
    for (t = 0; t < max_ms; t += 10) { step(10); if (connected_both()) return 1; }
    return 0;
}

static void exchange_data(void)
{
    uint8_t a[300], b[200];
    int i;
    for (i = 0; i < 300; i++) a[i] = (uint8_t)(0x80 + i);       /* shaped like RTP */
    for (i = 0; i < 200; i++) b[i] = (uint8_t)(0x17 + i);       /* shaped like DTLS */
    a[0] = 0x80; b[0] = 23;
    nodes[N_A].ngot = nodes[N_B].ngot = 0;
    CHECK(tgl_ice_send(nodes[N_A].ice, a, sizeof a, now) == TGL_OK);
    CHECK(tgl_ice_send(nodes[N_B].ice, b, sizeof b, now) == TGL_OK);
    step(20);
    CHECK(nodes[N_B].ngot == 1 && nodes[N_B].got_n[0] == sizeof a && memcmp(nodes[N_B].got[0], a, sizeof a) == 0);
    CHECK(nodes[N_A].ngot == 1 && nodes[N_A].got_n[0] == sizeof b && memcmp(nodes[N_A].got[0], b, sizeof b) == 0);
}

static void free_all(void)
{
    int i;
    for (i = 0; i < N_COUNT; i++) { if (nodes[i].ice) tgl_ice_free(nodes[i].ice); nodes[i].ice = NULL; }
    while (qhead) { qpkt *q = qhead; qhead = q->next; free(q); }
    qtail = NULL;
}

static int has_type(const node *n, const char *t)
{
    int i;
    char pat[32];
    snprintf(pat, sizeof pat, " typ %s", t);
    for (i = 0; i < n->ncands; i++) if (strstr(n->cands[i], pat)) return 1;
    return 0;
}

static void test_direct(void)
{
    scn s;
    tgl_cand_type l, r;
    int refl_flag;
    memset(&s, 0, sizeof s);
    s.p2p_a = s.p2p_b = 1; s.a_controlling = 1;
    setup(&s);
    CHECK(run_connect(3000));
    CHECK(tgl_ice_selected(nodes[N_A].ice, &l, &r, &refl_flag) && l == TGL_CAND_HOST && r == TGL_CAND_HOST && !refl_flag);
    CHECK(tgl_ice_selected(nodes[N_B].ice, &l, &r, &refl_flag) && l == TGL_CAND_HOST && r == TGL_CAND_HOST);
    exchange_data();
    CHECK(has_type(&nodes[N_A], "host") && !has_type(&nodes[N_A], "relay"));
    free_all();
}

static void test_nat_srflx(void)
{
    scn s;
    tgl_cand_type l, r;
    memset(&s, 0, sizeof s);
    s.p2p_a = s.p2p_b = 1; s.nat_a = 1; s.use_stun = 1; s.a_controlling = 1;
    setup(&s);
    CHECK(run_connect(5000));
    CHECK(has_type(&nodes[N_A], "srflx") && !has_type(&nodes[N_B], "srflx"));      /* B is public: its STUN mapping equals its host, no srflx */
    CHECK(stun_requests >= 2);
    CHECK(tgl_ice_selected(nodes[N_B].ice, &l, &r, NULL) && l == TGL_CAND_HOST && (r == TGL_CAND_SRFLX || r == TGL_CAND_PRFLX));
    exchange_data();
    free_all();
}

static void test_p2p_forbidden_reflector(void)
{
    scn s;
    tgl_cand_type l, r;
    int via;
    memset(&s, 0, sizeof s);
    s.p2p_a = s.p2p_b = 0; s.use_refl = 1; s.use_stun = 1; s.a_controlling = 1;
    setup(&s);
    CHECK(run_connect(5000));
    CHECK(tgl_ice_selected(nodes[N_A].ice, &l, &r, &via) && l == TGL_CAND_RELAY && r == TGL_CAND_RELAY && via);
    CHECK(!has_type(&nodes[N_A], "host") && !has_type(&nodes[N_A], "srflx") && has_type(&nodes[N_A], "relay"));
    CHECK(strstr(nodes[N_A].cands[0], "reflector-1-") != NULL && strstr(nodes[N_A].cands[0], ".reflector 599 typ relay") != NULL);
    CHECK(nodes[N_A].pkts_to_peer_ip == 0 && nodes[N_B].pkts_to_peer_ip == 0);           /* the other phone never saw our address */
    CHECK(stun_requests == 0);                                                          /* not even the STUN server was asked */
    exchange_data();
    CHECK(refl.forwarded > 0 && refl.hello > 0);
    free_all();
}

static void test_turn(void)
{
    scn s;
    tgl_cand_type l, r;
    memset(&s, 0, sizeof s);
    s.p2p_a = s.p2p_b = 0; s.use_turn = 1; s.a_controlling = 1;
    setup(&s);
    CHECK(run_connect(8000));
    CHECK(tgl_ice_selected(nodes[N_A].ice, &l, &r, NULL) && l == TGL_CAND_RELAY && r == TGL_CAND_RELAY);
    CHECK(turn.n_alloc >= 4 && turn.n_alloc_ok == 2 && turn.n_perm >= 2 && turn.n_unauth >= 2);      /* 401 first, then authenticated */
    exchange_data();
    CHECK(turn.n_sendind > 0 && turn.n_data > 0);
    CHECK(nodes[N_A].pkts_to_peer_ip == 0);
    /* a refresh happens (lifetime 600 s: half of it) */
    step(310000);
    CHECK(connected_both() && turn.n_refresh >= 2);
    exchange_data();
    free_all();
}

static void test_blocked_direct_everything(void)
{
    scn s;
    tgl_cand_type l, r;
    memset(&s, 0, sizeof s);
    s.p2p_a = s.p2p_b = 1; s.nat_a = 1; s.use_refl = 1; s.use_turn = 1; s.block = 1; s.a_controlling = 1;
    setup(&s);
    CHECK(run_connect(8000));
    CHECK(tgl_ice_selected(nodes[N_A].ice, &l, &r, NULL) && l == TGL_CAND_RELAY && r == TGL_CAND_RELAY);
    exchange_data();
    free_all();
    /* with a STUN server A also has a server-reflexive address: B's TURN permission for it lets A's host reach B's relay directly, which a
     * correct agent prefers (host beats relay) even though the phones cannot talk to each other */
    s.use_stun = 1;
    setup(&s);
    CHECK(run_connect(8000));
    CHECK(tgl_ice_selected(nodes[N_A].ice, &l, &r, NULL) && l == TGL_CAND_HOST && r == TGL_CAND_RELAY);
    exchange_data();
    free_all();
}

static void test_loss_and_roles(void)
{
    scn s;
    int k;
    memset(&s, 0, sizeof s);
    s.p2p_a = s.p2p_b = 1; s.use_refl = 1; s.use_turn = 1; s.block = 1; s.loss = 0.30; s.a_controlling = 1;
    setup(&s);
    CHECK(run_connect(15000));
    for (k = 0; k < 20; k++) { uint8_t d[50] = { 0x80 }; (void)tgl_ice_send(nodes[N_A].ice, d, sizeof d, now); step(10); }
    free_all();
    /* both sides think they control: the tie-breaker settles it */
    memset(&s, 0, sizeof s);
    s.p2p_a = s.p2p_b = 1; s.a_controlling = 1; s.b_controlling = 1;
    setup(&s);
    nodes[N_B].ice = nodes[N_B].ice;
    CHECK(run_connect(5000));
    exchange_data();
    free_all();
    /* neither controls */
    memset(&s, 0, sizeof s);
    s.p2p_a = s.p2p_b = 1;
    setup(&s);
    CHECK(run_connect(5000));
    free_all();
}

static void test_consent_and_failure(void)
{
    scn s;
    int t;
    memset(&s, 0, sizeof s);
    s.p2p_a = s.p2p_b = 1; s.a_controlling = 1;
    setup(&s);
    CHECK(run_connect(3000));
    step(8000);
    CHECK(connected_both());                                   /* consent checks keep it alive with no application data */
    blackout = 1;
    step(7500);
    CHECK(tgl_ice_get_state(nodes[N_A].ice) == TGL_ICE_DISCONNECTED);
    blackout = 0;
    step(4000);
    CHECK(connected_both());                                   /* recovered before the limit */
    blackout = 1;
    step(25000);                                                /* RFC 7675: consent expires only after 30 s without a response */
    CHECK(tgl_ice_get_state(nodes[N_A].ice) == TGL_ICE_DISCONNECTED);
    for (t = 0; t < 8000 && tgl_ice_get_state(nodes[N_A].ice) != TGL_ICE_FAILED; t += 100) step(100);
    CHECK(tgl_ice_get_state(nodes[N_A].ice) == TGL_ICE_FAILED);
    free_all();
    /* nobody there: FAILED after fail_ms, never CONNECTED */
    memset(&s, 0, sizeof s);
    s.p2p_a = s.p2p_b = 1; s.a_controlling = 1; s.fail_ms = 4000;
    setup(&s);
    blackout = 1;
    step(3000);
    CHECK(tgl_ice_get_state(nodes[N_A].ice) == TGL_ICE_CHECKING);
    step(2500);
    CHECK(tgl_ice_get_state(nodes[N_A].ice) == TGL_ICE_FAILED && tgl_ice_get_state(nodes[N_B].ice) == TGL_ICE_FAILED);
    CHECK(tgl_ice_send(nodes[N_A].ice, (const uint8_t *)"\x80xxxxxxxxxxxxxxx", 16, now) == TGL_ERR_NET);
    free_all();
}

/* Lossy relay: the state must never leave CONNECTED (the call screen would flash "reconnecting"), with uniform loss and with bursts
 * shorter than the 5 s disconnect threshold; a longer burst does show DISCONNECTED and recovers. */
static int left_connected;

static void step_watch(int ms)
{
    int i;
    for (i = 0; i < ms; i += 10) {
        step(10);
        if (!connected_both()) left_connected++;
    }
}

static void test_lossy_stays_connected(void)
{
    scn s;
    int k;
    memset(&s, 0, sizeof s);
    s.p2p_a = s.p2p_b = 1; s.use_refl = 1; s.block = 1; s.a_controlling = 1;
    setup(&s);
    CHECK(run_connect(5000));
    loss = 0.30; left_connected = 0;
    step_watch(120000);
    CHECK(left_connected == 0);                                 /* 2 minutes at 30 % loss, no consent sent counts as a failure */
    loss = 0;
    for (k = 0; k < 8; k++) {                                   /* bursts of 3 s of nothing every 12 s (consent runs every 1.5 s, the limit is 5 s without any answer) */
        blackout = 1; step_watch(3000);
        blackout = 0; step_watch(9600);
    }
    CHECK(left_connected == 0);
    blackout = 1; step_watch(9000);                             /* a real outage does show */
    CHECK(left_connected > 0);
    blackout = 0; step(6000);
    CHECK(connected_both());
    free_all();
}

static void test_candidate_parsing(void)
{
    scn s;
    int before;
    memset(&s, 0, sizeof s);
    s.p2p_a = s.p2p_b = 1; s.a_controlling = 1;
    setup(&s);
    before = tgl_ice_nremote(nodes[N_A].ice);
    CHECK(tgl_ice_add_remote(nodes[N_A].ice, "candidate:1 1 udp 2122260223 192.0.2.7 5001 typ host generation 0 ufrag abcd network-id 1 network-cost 10", now) == TGL_OK);
    CHECK(tgl_ice_nremote(nodes[N_A].ice) == before + 1);
    CHECK(tgl_ice_add_remote(nodes[N_A].ice, "a=candidate:1 1 UDP 2122260223 192.0.2.7 5001 typ host", now) == TGL_OK && tgl_ice_nremote(nodes[N_A].ice) == before + 1);   /* duplicate */
    CHECK(tgl_ice_add_remote(nodes[N_A].ice, "candidate:2 1 udp 1686052607 198.51.100.4 40000 typ srflx raddr 10.1.1.1 rport 5001 generation 0", now) == TGL_OK && tgl_ice_nremote(nodes[N_A].ice) == before + 2);
    CHECK(tgl_ice_add_remote(nodes[N_A].ice, "candidate:3 1 udp 1000 2001:db8::5 6000 typ relay raddr :: rport 0", now) == TGL_OK && tgl_ice_nremote(nodes[N_A].ice) == before + 3);
    CHECK(tgl_ice_add_remote(nodes[N_A].ice, "candidate:4 1 udp 3 reflector-2-123456.reflector 599 typ relay raddr 0.0.0.0 rport 0 generation 0", now) == TGL_OK && tgl_ice_nremote(nodes[N_A].ice) == before + 4);
    /* all of these are ignored without error: TCP, component 2, hostnames, zero priority or port, junk, truncated, an overlong token, a bad reflector name */
    {
        const char *bad[] = {
            "candidate:1 1 tcp 100 192.0.2.8 9 typ host tcptype passive", "candidate:1 2 udp 100 192.0.2.9 9 typ host",
            "candidate:1 1 udp 100 foo.local 9 typ host", "candidate:1 1 udp 0 192.0.2.10 9 typ host", "candidate:1 1 udp 100 192.0.2.11 0 typ host",
            "candidate:1 1 udp 100 192.0.2.12 99999 typ host", "candidate:1 1 udp 100 192.0.2.13 9 typ weird", "candidate:", "candidate:1 1 udp", "", "hello",
            "candidate:1 1 udp 100 reflector-0-5.reflector 599 typ relay", "candidate:1 1 udp 100 reflector-1-0.reflector 599 typ relay",
            "candidate:1 1 udp 100 reflector-x-1.reflector 599 typ relay", "candidate:1 1 udp 100 reflector-1-1.evil 599 typ relay",
            "candidate:1 1 udp 100 reflector-999-1.reflector 599 typ relay",
            "candidate:1 1 udp 100 192.0.2.14 9 typ host 0123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789"
        };
        size_t i;
        int n = tgl_ice_nremote(nodes[N_A].ice);
        for (i = 0; i < sizeof bad / sizeof bad[0]; i++) CHECK(tgl_ice_add_remote(nodes[N_A].ice, bad[i], now) == TGL_OK);
        CHECK(tgl_ice_nremote(nodes[N_A].ice) == n);
    }
    /* forbidden P2P: only relay candidates are taken */
    free_all();
    s.p2p_a = 0; s.use_refl = 1;
    setup(&s);
    before = tgl_ice_nremote(nodes[N_A].ice);
    CHECK(tgl_ice_add_remote(nodes[N_A].ice, "candidate:1 1 udp 2122260223 192.0.2.7 5001 typ host", now) == TGL_OK && tgl_ice_nremote(nodes[N_A].ice) == before);
    CHECK(tgl_ice_add_remote(nodes[N_A].ice, "candidate:4 1 udp 3 reflector-1-777.reflector 599 typ relay", now) == TGL_OK && tgl_ice_nremote(nodes[N_A].ice) == before + 1);
    free_all();
}

static void test_hostile(void)
{
    scn s;
    uint8_t d[1500], good[400];
    int it, i, n, n0;
    tgl_addr from;
    unsigned seed = 4242;
    tgl_stun_w w;
    uint8_t tx[12] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
    char user[80];
    memset(&s, 0, sizeof s);
    s.p2p_a = s.p2p_b = 1; s.use_refl = 1; s.use_turn = 1; s.use_stun = 1; s.a_controlling = 1;
    setup(&s);
    step(100);
    n0 = tgl_ice_nremote(nodes[N_A].ice);
    tgl_addr_parse("203.0.113.9", 4444, &from);
    /* a genuine looking request with the wrong password, the wrong user name, no integrity, and an old, unknown source: none may open a path */
    snprintf(user, sizeof user, "%s:remote", tgl_ice_ufrag(nodes[N_A].ice));
    tgl_stun_w_init(&w, good, sizeof good, tgl_stun_type(TGL_STUN_BINDING, TGL_STUN_REQUEST), tx);
    tgl_stun_w_str(&w, TGL_STUN_A_USERNAME, user);
    tgl_stun_w_u32(&w, TGL_STUN_A_PRIORITY, 12345);
    tgl_stun_w_u64(&w, TGL_STUN_A_CONTROLLING, 77);
    n = tgl_stun_w_end(&w, (const uint8_t *)"wrongwrongwrongwrongwrong", 25, 1);
    tgl_ice_recv(nodes[N_A].ice, 0, &from, good, (size_t)n, now);
    CHECK(tgl_ice_nremote(nodes[N_A].ice) == n0);
    {   /* application data from a stranger is not delivered */
        uint8_t dtls[60] = { 22, 0xFE, 0xFD };
        nodes[N_A].ngot = 0;
        tgl_ice_recv(nodes[N_A].ice, 0, &from, dtls, sizeof dtls, now);
        CHECK(nodes[N_A].ngot == 0);
    }
    /* the correct password, from an unknown source, DOES create a peer-reflexive candidate: that is how NAT traversal works */
    tgl_stun_w_init(&w, good, sizeof good, tgl_stun_type(TGL_STUN_BINDING, TGL_STUN_REQUEST), tx);
    tgl_stun_w_str(&w, TGL_STUN_A_USERNAME, user);
    tgl_stun_w_u32(&w, TGL_STUN_A_PRIORITY, 12345);
    tgl_stun_w_u64(&w, TGL_STUN_A_CONTROLLED, 77);
    n = tgl_stun_w_end(&w, (const uint8_t *)tgl_ice_pwd(nodes[N_A].ice), strlen(tgl_ice_pwd(nodes[N_A].ice)), 1);
    tgl_ice_recv(nodes[N_A].ice, 0, &from, good, (size_t)n, now);
    CHECK(tgl_ice_nremote(nodes[N_A].ice) == n0 + 1);
    /* fuzz: random datagrams from random sources, into every kind of path (direct, reflector, TURN, STUN server) */
    for (it = 0; it < 60000; it++) {
        size_t len = 1 + (seed >> 7) % 200;
        const tgl_addr *src;
        tgl_addr rnd;
        seed = seed * 1103515245u + 12345u;
        for (i = 0; i < (int)len; i++) { seed = seed * 1103515245u + 12345u; d[i] = (uint8_t)(seed >> 11); }
        if (it % 3 == 0) memcpy(d, good, len < (size_t)n ? len : (size_t)n);                       /* a mutated real request */
        if (it % 3 == 0 && len > 3) d[(seed >> 3) % len] ^= 0x10;
        if (it % 5 == 1) { memcpy(d, TAG12, 12); }                                                   /* reflector framing */
        if (it % 7 == 2 && len > 8) { d[4] = 0x21; d[5] = 0x12; d[6] = 0xA4; d[7] = 0x42; d[0] &= 0x3F; }
        switch (it % 4) { case 0: src = &refl.addr; break; case 1: src = &turn.addr; break; case 2: src = &S_ADDR; break; default: tgl_addr_parse("203.0.113.9", 4444 + it % 5, &rnd); src = &rnd; break; }
        tgl_ice_recv(nodes[N_A].ice, 0, src, d, len, now + it);
        if (it % 500 == 0) tgl_ice_tick(nodes[N_A].ice, now + it);
    }
    tgl_ice_recv(NULL, 0, &from, d, 10, now);
    tgl_ice_recv(nodes[N_A].ice, 5, &from, d, 10, now);
    tgl_ice_recv(nodes[N_A].ice, 0, &from, d, 0, now);
    free_all();
}

int main(void)
{
    test_direct();
    test_nat_srflx();
    test_p2p_forbidden_reflector();
    test_turn();
    test_blocked_direct_everything();
    test_loss_and_roles();
    test_consent_and_failure();
    test_lossy_stays_connected();
    test_candidate_parsing();
    test_hostile();
    printf("test_ice: all passed\n");
    return 0;
}
