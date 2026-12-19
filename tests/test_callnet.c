/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Host tests for core/tgl_callnet.c: two call network layers (the caller and the callee) talking over REAL UDP sockets on loopback,
 * wired through their InitialSetup / Candidates messages, with a Telegram-style reflector (tests/fakenet.h) on a third socket.
 * ICE, then DTLS, then SRTP, then RTP and RTCP both ways; the relay-only case (peer-to-peer forbidden); a man in the middle (wrong
 * DTLS fingerprint); silence; loss of the path and recovery (Reconnecting, then Failed); and hostile datagrams on the sockets. */
#include "fakenet.h"
#include "tgl_callnet.h"
#include "tgl_ice.h"
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

static void check_fail(const char *f, int l, const char *e) { fprintf(stderr, "FAIL %s:%d: %s\n", f, l, e); exit(1); }
#define CHECK(c) do { if (!(c)) check_fail(__FILE__, __LINE__, #c); } while (0)

typedef struct { tgl_sig_msg m; int to; } qmsg;                     /* to: 0 = for A, 1 = for B */
#define QMAX 256

typedef struct {
    tgl_callnet *n; tgl_callmedia media;
    int idx;
    tgl_rtp_packet last; uint8_t last_payload[1500]; uint8_t last_ext[64]; int nrtp;
    uint8_t rtcp[1500]; size_t rtcp_n; int nrtcp;
    int nstate, last_state, nmsg; tgl_sig_type last_msg;
} side;

static side S[2];
static qmsg *queue[QMAX]; static int qn;
static int tamper_fp, drop_setup_b, swap_setup_role;
static frefl refl; static int refl_fd, refl_mute;
static int64_t now;

static int send_signal(void *ctx, const tgl_sig_msg *m)
{
    side *s = (side *)ctx;
    qmsg *q;
    if (qn >= QMAX) return TGL_ERR_MEM;
    q = (qmsg *)calloc(1, sizeof *q);
    q->m = *m; q->m.contents = NULL;
    q->to = 1 - s->idx;
    if (m->type == TGL_SIG_INITIAL_SETUP && tamper_fp && s->idx == 0) q->m.fp[0].fingerprint[3] = q->m.fp[0].fingerprint[3] == 'A' ? 'B' : 'A';
    if (m->type == TGL_SIG_INITIAL_SETUP && swap_setup_role) strcpy(q->m.fp[0].setup, s->idx == 0 ? "passive" : "active");
    if (m->type == TGL_SIG_INITIAL_SETUP && drop_setup_b && s->idx == 1) { free(q); return TGL_OK; }
    queue[qn++] = q;
    return TGL_OK;
}
static void on_rtp(void *ctx, const tgl_rtp_packet *p)
{
    side *s = (side *)ctx;
    s->last = *p;
    memcpy(s->last_payload, p->payload, p->payload_n); s->last.payload = s->last_payload;
    if (p->ext) { memcpy(s->last_ext, p->ext, p->ext_n); s->last.ext = s->last_ext; }
    s->nrtp++;
}
static void on_rtcp(void *ctx, const uint8_t *p, size_t n) { side *s = (side *)ctx; memcpy(s->rtcp, p, n); s->rtcp_n = n; s->nrtcp++; }
static void on_state(void *ctx, int st) { side *s = (side *)ctx; s->nstate++; s->last_state = st; }
static void on_message(void *ctx, const tgl_sig_msg *m) { side *s = (side *)ctx; s->nmsg++; s->last_msg = m->type; }

static void refl_send(void *ctx, const tgl_addr *from, const tgl_addr *to, const uint8_t *p, size_t n)
{
    struct sockaddr_in sa;
    (void)ctx; (void)from;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET; sa.sin_port = htons(to->port); memcpy(&sa.sin_addr, to->ip, 4);
    (void)sendto(refl_fd, p, n, 0, (struct sockaddr *)&sa, sizeof sa);
}

static void refl_poll(void)
{
    uint8_t b[2048];
    for (;;) {
        struct sockaddr_in sa;
        socklen_t l = sizeof sa;
        tgl_addr from;
        ssize_t r = recvfrom(refl_fd, b, sizeof b, 0, (struct sockaddr *)&sa, &l);
        if (r <= 0) break;
        memset(&from, 0, sizeof from);
        from.fam = TGL_ADDR_V4; from.port = ntohs(sa.sin_port); memcpy(from.ip, &sa.sin_addr, 4);
        if (!refl_mute) frefl_in(&refl, &from, b, (size_t)r);
    }
}

static void refl_open(void)
{
    struct sockaddr_in sa;
    socklen_t l = sizeof sa;
    refl_fd = socket(AF_INET, SOCK_DGRAM, 0);
    CHECK(refl_fd >= 0);
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET; inet_pton(AF_INET, "127.0.0.1", &sa.sin_addr);
    CHECK(bind(refl_fd, (struct sockaddr *)&sa, sizeof sa) == 0 && getsockname(refl_fd, (struct sockaddr *)&sa, &l) == 0);
    fcntl(refl_fd, F_SETFL, fcntl(refl_fd, F_GETFL, 0) | O_NONBLOCK);
    memset(&refl, 0, sizeof refl);
    refl.addr.fam = TGL_ADDR_V4; refl.addr.port = ntohs(sa.sin_port); inet_pton(AF_INET, "127.0.0.1", refl.addr.ip);
    memcpy(refl.tag12, "CALLTAG12345", 12);
    refl.send = refl_send;
    refl_mute = 0;
}

static void deliver_signals(void)
{
    int i, guard = 0;
    while (qn > 0 && guard++ < 1000) {
        qmsg *q = queue[0];
        memmove(queue, queue + 1, (size_t)(--qn) * sizeof queue[0]);
        S[q->to].media.on_signal(S[q->to].media.ctx, NULL, &q->m, NULL, 0);
        free(q);
    }
    (void)i;
}

static void params(tgl_callmedia_params *p, tgl_call_conn *conn, int outgoing, int p2p, int use_refl, int use_turn_stun)
{
    int n = 0;
    memset(p, 0, sizeof *p);
    memset(conn, 0, 3 * sizeof *conn);
    if (use_refl) {
        conn[n].webrtc = 0; conn[n].id = 777; strcpy(conn[n].ip, "127.0.0.1"); conn[n].port = refl.addr.port;
        memcpy(conn[n].peer_tag, "CALLTAG12345XXXX", 16); conn[n].peer_tag_len = 16;
        n++;
    }
    if (use_turn_stun) {        /* servers that do not exist: the call must not depend on them nor crash */
        conn[n].webrtc = 1; conn[n].turn = 1; conn[n].stun = 1; strcpy(conn[n].ip, "127.0.0.1"); conn[n].port = 9; strcpy(conn[n].username, "u"); strcpy(conn[n].password, "p");
        n++;
    }
    p->call_id = 1; p->outgoing = outgoing; p->p2p_allowed = p2p; p->version = "7.0.0"; p->custom_parameters = ""; p->conn = conn; p->nconn = n;
}

static void make_sides(int fail_ms)
{
    int i;
    tgl_callnet_cb cb;
    tgl_callnet_opts o;
    for (i = 0; i < 2; i++) {
        memset(&S[i], 0, sizeof S[i]);
        S[i].idx = i;
        memset(&cb, 0, sizeof cb);
        cb.ctx = &S[i]; cb.on_rtp = on_rtp; cb.on_rtcp = on_rtcp; cb.on_state = on_state; cb.on_message = on_message; cb.send_signal = send_signal;
        memset(&o, 0, sizeof o);
        o.bind_ip = "127.0.0.1"; o.fail_ms = fail_ms;
        S[i].n = tgl_callnet_new(&cb, &o);
        CHECK(S[i].n);
        tgl_callnet_media(S[i].n, &S[i].media);
        tgl_callnet_set_ssrc(S[i].n, 0x1000u + (uint32_t)i);
        S[i].last_state = -1;
    }
    tamper_fp = drop_setup_b = swap_setup_role = 0;
    qn = 0; now = 5000;
}

static void free_sides(void)
{
    int i;
    for (i = 0; i < 2; i++) { S[i].media.stop(S[i].media.ctx); tgl_callnet_free(S[i].n); S[i].n = NULL; }
    while (qn > 0) free(queue[--qn]);
    close(refl_fd);
}

static int tick_both(void)
{
    int r0, r1;
    deliver_signals();
    refl_poll();
    r0 = S[0].media.tick(S[0].media.ctx, NULL, now);
    r1 = S[1].media.tick(S[1].media.ctx, NULL, now);
    deliver_signals();
    now += 10;
    usleep(300);
    return r0 == TGL_CALLMEDIA_FAILED || r1 == TGL_CALLMEDIA_FAILED;
}

static int run_until_connected(int max_ms)
{
    int t;
    for (t = 0; t < max_ms; t += 10) {
        tick_both();
        if (tgl_callnet_state(S[0].n) == TGL_NET_CONNECTED && tgl_callnet_state(S[1].n) == TGL_NET_CONNECTED) return 1;
        if (tgl_callnet_state(S[0].n) == TGL_NET_FAILED || tgl_callnet_state(S[1].n) == TGL_NET_FAILED) return 0;
    }
    return 0;
}

static void run_ms(int ms) { int t; for (t = 0; t < ms; t += 10) tick_both(); }

static void start_both(int p2p, int use_refl, int turn_stun)
{
    tgl_callmedia_params pa, pb;
    tgl_call_conn ca[3], cb[3];
    params(&pa, ca, 1, p2p, use_refl, turn_stun);
    params(&pb, cb, 0, p2p, use_refl, turn_stun);
    CHECK(S[0].media.start(S[0].media.ctx, NULL, &pa, now) == TGL_OK);
    CHECK(S[1].media.start(S[1].media.ctx, NULL, &pb, now) == TGL_OK);
}

static void media_both_ways(void)
{
    uint8_t pay[160], ext[8] = { 0x10, 0x05, 0, 0, 0, 0, 0, 0 };
    int i, b0 = S[0].nrtp, b1 = S[1].nrtp, c1 = S[1].nrtcp;
    for (i = 0; i < 160; i++) pay[i] = (uint8_t)(i * 3);
    CHECK(tgl_callnet_send_rtp(S[0].n, pay, 160, 111, 48000, 1, NULL, 0, now) == TGL_OK);
    CHECK(tgl_callnet_send_rtp(S[0].n, pay, 100, 111, 48960, 0, ext, 8, now) == TGL_OK);
    CHECK(tgl_callnet_send_rtp(S[1].n, pay + 10, 50, 96, 777, 0, NULL, 0, now) == TGL_OK);
    run_ms(100);
    CHECK(S[1].nrtp == b1 + 2 && S[0].nrtp == b0 + 1);
    CHECK(S[1].last.ssrc == 0x1000 && S[1].last.pt == 111 && S[1].last.ts == 48960 && !S[1].last.marker && S[1].last.payload_n == 100 && memcmp(S[1].last.payload, pay, 100) == 0);
    CHECK(S[1].last.ext && S[1].last.ext_n == 8 && S[1].last.ext_profile == 0xBEDE && memcmp(S[1].last.ext, ext, 8) == 0);
    CHECK(S[0].last.ssrc == 0x1001 && S[0].last.pt == 96 && S[0].last.payload_n == 50 && memcmp(S[0].last.payload, pay + 10, 50) == 0);
    {   /* sequence numbers count up per sender */
        uint16_t first = S[1].last.seq;
        CHECK(tgl_callnet_send_rtp(S[0].n, pay, 20, 111, 49920, 0, NULL, 0, now) == TGL_OK);
        run_ms(50);
        CHECK(S[1].last.seq == (uint16_t)(first + 1));
    }
    {   /* RTCP: a receiver report shape, protected with its own index */
        uint8_t rr[32] = { 0x81, 201, 0, 7, 0, 0, 0x10, 0x00 };
        memset(rr + 8, 0x33, 24);
        CHECK(tgl_callnet_send_rtcp(S[0].n, rr, sizeof rr, now) == TGL_OK);
        run_ms(50);
        CHECK(S[1].nrtcp == c1 + 1 && S[1].rtcp_n == sizeof rr && memcmp(S[1].rtcp, rr, sizeof rr) == 0);
    }
}

static void test_direct(void)
{
    tgl_callnet_stats st;
    int l, r, refl_flag;
    refl_open();
    make_sides(0);
    start_both(1, 1, 1);
    CHECK(run_until_connected(8000));
    CHECK(S[0].last_state == TGL_NET_CONNECTED && S[1].last_state == TGL_NET_CONNECTED);
    CHECK(tgl_callnet_selected(S[0].n, &l, &r, &refl_flag) && l == TGL_CAND_HOST && r == TGL_CAND_HOST && !refl_flag);
    media_both_ways();
    tgl_callnet_stats_get(S[1].n, &st);
    CHECK(st.rtp_in == 3 && st.drop_auth == 0 && st.dtls_in > 0 && st.stun_in > 0);
    {   /* fds are exposed for a poller */
        int fds[4];
        CHECK(tgl_callnet_fds(S[0].n, fds, 4) == 1 && fds[0] >= 0);
    }
    /* the peer's media description reaches phase 3 */
    {
        tgl_sig_msg m;
        tgl_sig_init(&m, TGL_SIG_NEGOTIATE);
        m.exchange_id = 5;
        S[0].media.on_signal(S[0].media.ctx, NULL, &m, NULL, 0);
        CHECK(S[0].nmsg == 1 && S[0].last_msg == TGL_SIG_NEGOTIATE);
        tgl_sig_init(&m, TGL_SIG_MEDIA_STATE);
        S[0].media.on_signal(S[0].media.ctx, NULL, &m, NULL, 0);
        CHECK(S[0].nmsg == 2 && S[0].last_msg == TGL_SIG_MEDIA_STATE);
    }
    free_sides();
}

static void test_relay_only(void)
{
    tgl_callnet_stats st;
    int l, r, via;
    refl_open();
    make_sides(0);
    start_both(0, 1, 1);
    CHECK(run_until_connected(10000));
    CHECK(tgl_callnet_selected(S[0].n, &l, &r, &via) && l == TGL_CAND_RELAY && r == TGL_CAND_RELAY && via);
    CHECK(refl.forwarded > 10 && refl.hello > 0);
    media_both_ways();
    tgl_callnet_stats_get(S[0].n, &st);
    CHECK(st.drop_auth == 0);
    free_sides();
}

static void test_man_in_the_middle(void)
{
    int t, failed = 0;
    refl_open();
    make_sides(0);
    tamper_fp = 1;                                           /* B is told a fingerprint that is not A's certificate */
    start_both(1, 1, 0);
    for (t = 0; t < 8000 && !failed; t += 10) failed = tick_both();
    CHECK(failed);
    CHECK(tgl_callnet_state(S[1].n) == TGL_NET_FAILED);
    CHECK(S[1].media.net_state(S[1].media.ctx) == TGL_NET_FAILED);
    CHECK(tgl_callnet_send_rtp(S[1].n, (const uint8_t *)"x", 1, 96, 1, 0, NULL, 0, now) != TGL_OK);       /* no keys, no media */
    free_sides();
}

static void test_roles_and_duplicates(void)
{
    int t, failed = 0;
    tgl_sig_msg m;
    refl_open();
    make_sides(0);
    swap_setup_role = 1;                                     /* both claim the opposite DTLS roles: the call cannot be set up */
    start_both(1, 1, 0);
    for (t = 0; t < 2000 && !failed; t += 10) failed = tick_both();
    CHECK(failed);
    free_sides();
    /* a second InitialSetup must not replace the pinned fingerprint */
    refl_open();
    make_sides(0);
    start_both(1, 1, 0);
    CHECK(run_until_connected(8000));
    tgl_sig_init(&m, TGL_SIG_INITIAL_SETUP);
    strcpy(m.ufrag, "evilufrag"); strcpy(m.pwd, "evilpasswordevilpasswordevil"); m.nfp = 1;
    strcpy(m.fp[0].hash, "sha-256"); strcpy(m.fp[0].setup, "passive");
    memset(m.fp[0].fingerprint, 'A', 95); m.fp[0].fingerprint[95] = 0;
    { int i; for (i = 2; i < 95; i += 3) m.fp[0].fingerprint[i] = ':'; }
    S[0].media.on_signal(S[0].media.ctx, NULL, &m, NULL, 0);
    run_ms(100);
    CHECK(tgl_callnet_state(S[0].n) == TGL_NET_CONNECTED);
    free_sides();
}

static void test_silence_and_unsupported(void)
{
    tgl_callmedia_params pa;
    tgl_call_conn ca[3];
    int t, failed = 0;
    refl_open();
    make_sides(2000);
    params(&pa, ca, 1, 1, 1, 0);
    CHECK(S[0].media.start(S[0].media.ctx, NULL, &pa, now) == TGL_OK);              /* the other side never starts */
    for (t = 0; t < 4000 && !failed; t += 10) { failed = S[0].media.tick(S[0].media.ctx, NULL, now) == TGL_CALLMEDIA_FAILED; refl_poll(); now += 10; }
    CHECK(failed && tgl_callnet_state(S[0].n) == TGL_NET_FAILED && t >= 2000 && t < 3000);
    S[0].media.stop(S[0].media.ctx);
    /* transports of later versions are refused up front, so the call ends cleanly instead of hanging */
    params(&pa, ca, 1, 1, 1, 0);
    pa.custom_parameters = "{\"network_use_mtproto\": true}";
    CHECK(S[0].media.start(S[0].media.ctx, NULL, &pa, now) != TGL_OK);
    S[0].media.stop(S[0].media.ctx);
    pa.custom_parameters = "{\"network_standalone_reflectors\":1}";
    CHECK(S[0].media.start(S[0].media.ctx, NULL, &pa, now) != TGL_OK);
    S[0].media.stop(S[0].media.ctx);
    pa.custom_parameters = "{\"network_use_mtproto\": false, \"other\": true}";
    CHECK(S[0].media.start(S[0].media.ctx, NULL, &pa, now) == TGL_OK);
    S[0].media.stop(S[0].media.ctx);
    /* stop twice, free with a call still running */
    S[0].media.stop(S[0].media.ctx);
    tgl_callnet_free(S[0].n); S[0].n = NULL;
    tgl_callnet_free(S[1].n); S[1].n = NULL;
    while (qn > 0) free(queue[--qn]);
    close(refl_fd);
}

static void test_path_loss_recovery(void)
{
    int t, seen_reconnecting = 0;
    refl_open();
    make_sides(0);
    start_both(0, 1, 0);                                     /* everything through the reflector: easy to cut */
    CHECK(run_until_connected(10000));
    refl_mute = 1;
    for (t = 0; t < 9000; t += 10) { tick_both(); if (tgl_callnet_state(S[0].n) == TGL_NET_RECONNECTING) seen_reconnecting = 1; }
    CHECK(seen_reconnecting);
    CHECK(S[0].media.tick(S[0].media.ctx, NULL, now) == TGL_CALLMEDIA_CONNECTED);       /* the manager keeps the talking clock running */
    CHECK(tgl_callnet_send_rtp(S[0].n, (const uint8_t *)"x", 1, 96, 1, 0, NULL, 0, now) == TGL_OK);   /* SRTP keys are still there */
    refl_mute = 0;
    run_ms(5000);
    CHECK(tgl_callnet_state(S[0].n) == TGL_NET_CONNECTED && tgl_callnet_state(S[1].n) == TGL_NET_CONNECTED);
    media_both_ways();
    refl_mute = 1;
    { int failed = 0; for (t = 0; t < 30000 && !failed; t += 10) failed = tick_both(); CHECK(failed); }
    CHECK(tgl_callnet_state(S[0].n) == TGL_NET_FAILED);
    free_sides();
}

static void test_hostile_datagrams(void)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0), t, i, nsock;
    int fds[4], afd[4];
    struct sockaddr_in me, dst;
    socklen_t l = sizeof dst;
    uint8_t d[1400];
    unsigned seed = 31337;
    tgl_callnet_stats st;
    CHECK(fd >= 0);
    refl_open();
    make_sides(0);
    start_both(1, 1, 0);
    CHECK(run_until_connected(8000));
    nsock = tgl_callnet_fds(S[1].n, fds, 4);
    CHECK(nsock == 1);
    CHECK(getsockname(fds[0], (struct sockaddr *)&dst, &l) == 0 && tgl_callnet_fds(S[0].n, afd, 4) == 1);
    memset(&me, 0, sizeof me); me.sin_family = AF_INET; inet_pton(AF_INET, "127.0.0.1", &me.sin_addr);
    CHECK(bind(fd, (struct sockaddr *)&me, sizeof me) == 0);
    dst.sin_addr = me.sin_addr;
    for (t = 0; t < 4000; t++) {
        size_t len = 1 + (seed >> 6) % 1300;
        seed = seed * 1103515245u + 12345u;
        for (i = 0; i < (int)len; i++) { seed = seed * 1103515245u + 12345u; d[i] = (uint8_t)(seed >> 12); }
        switch (t % 5) {
        case 0: d[0] = 0x80; if (len > 1) d[1] = 0x6f; break;                                  /* RTP lookalike */
        case 1: if (len > 1) { d[0] = 0x81; d[1] = 201; } break;                               /* RTCP lookalike */
        case 2: d[0] = 22; if (len > 2) { d[1] = 0xFE; d[2] = 0xFD; } break;                   /* DTLS lookalike */
        case 3: if (len > 8) { d[0] &= 0x3; d[4] = 0x21; d[5] = 0x12; d[6] = 0xA4; d[7] = 0x42; } break;   /* STUN lookalike */
        default: break;
        }
        (void)sendto(fd, d, len, 0, (struct sockaddr *)&dst, sizeof dst);                 /* a stranger */
        if (t % 2 == 0) (void)sendto(afd[0], d, len, 0, (struct sockaddr *)&dst, sizeof dst);   /* from the peer's own address: the path is proven, SRTP must still refuse */
        if (t % 40 == 0) tick_both();
    }
    run_ms(200);
    tgl_callnet_stats_get(S[1].n, &st);
    CHECK(S[1].nrtp == 0 && S[1].nrtcp == 0);                  /* nothing forged got through */
    CHECK(st.drop_auth > 0 || st.drop_other > 0);
    CHECK(tgl_callnet_state(S[1].n) == TGL_NET_CONNECTED);     /* and the call is still up */
    media_both_ways();
    close(fd);
    free_sides();
}

int main(void)
{
    test_direct();
    test_relay_only();
    test_man_in_the_middle();
    test_roles_and_duplicates();
    test_silence_and_unsupported();
    test_path_loss_recovery();
    test_hostile_datagrams();
    printf("test_callnet: all passed\n");
    return 0;
}
