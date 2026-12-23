/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Our call engine against a model of how a 7.0.0 peer negotiates, written from the behaviour of the public sources: it never sends a
 * message twice; it sends voice only once ITS offer has been answered; while its own offer is open the caller ignores the other one
 * and the callee drops its own for good; whatever arrives with no offer of its own open is an offer, and replaces the list of what it
 * receives. The transport is the real one on both sides (ICE, DTLS, SRTP) over loopback through a fake reflector, where single
 * datagrams are lost; single signalling messages are lost, delayed or overtaken. The model's clock is simulated (DTLS timers run in
 * real time). The question of every scenario: do the two hear each other? */
#include "fakenet.h"
#include "tgl_callaudio.h"
#include "tgl_crypto.h"
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

static void check_fail(const char *f, int l, const char *e) { fprintf(stderr, "FAIL %s:%d: %s\n", f, l, e); exit(1); }
#define CHECK(c) do { if (!(c)) check_fail(__FILE__, __LINE__, #c); } while (0)

enum { US = 0, PEER = 1 };
#define PEER_SSRC 0x0BADF00Du

static frefl refl; static int refl_fd;
static int64_t now;
static tgl_callaudio *A; static tgl_callmedia AM;
static tgl_callnet *B; static tgl_callmedia BM;

/* ---- what goes wrong: the k-th (from 0) NegotiateChannels or DTLS datagram of a side is lost; its messages are late ---- */
static struct { int neg_drop[2], dtls_drop[2], delay_ms[2]; int offer_first, direct_dies; } F;
static int neg_seen[2], dtls_seen[2];

typedef struct { tgl_sig_msg m; int to; int64_t due; int used; } qmsg;
static qmsg q[512];
static int q_n;
static unsigned seq_of[2];

static int post(int from, const tgl_sig_msg *m)
{
    qmsg *e;
    if (m->type == TGL_SIG_NEGOTIATE && neg_seen[from]++ == F.neg_drop[from]) { seq_of[from]++; return TGL_OK; }
    CHECK(q_n < 512);
    e = &q[q_n++];
    e->m = *m; e->m.contents = NULL; e->to = 1 - from; e->used = 0;
    e->m.seq = ++seq_of[from];
    if (m->contents) { e->m.contents = strdup(m->contents); e->m.contents_n = m->contents_n; }
    e->due = now + F.delay_ms[from];
    /* the peer's offer overtakes the answer it sent just before */
    if (from == PEER && F.offer_first && m->type == TGL_SIG_NEGOTIATE && neg_seen[PEER] == 1) e->due += 300;
    return TGL_OK;
}
static int a_signal(void *ctx, const tgl_sig_msg *m) { (void)ctx; return post(US, m); }
static int b_signal(void *ctx, const tgl_sig_msg *m) { (void)ctx; return post(PEER, m); }

/* ---- the model of the peer ---- */
static struct {
    int outgoing, need, pending, out_ready, video;
    uint32_t id;
    uint32_t in[4]; int nin;                    /* what it receives: the streams of the last offer it answered */
    unsigned heard, rtcp, offers_seen;
    int64_t next_rtp, next_rtcp; uint16_t seq; uint32_t ts;
} P;

static void peer_contents(tgl_sig_content *c, uint32_t ssrc)
{
    memset(c, 0, sizeof *c);
    c->ssrc = ssrc; c->npt = 1;
    c->pt[0].id = 111; strcpy(c->pt[0].name, "opus"); c->pt[0].clockrate = 48000; c->pt[0].channels = 2;
}
static void peer_negotiate(uint32_t id, const tgl_sig_content *c, int n)
{
    tgl_sig_msg m;
    tgl_sig_init(&m, TGL_SIG_NEGOTIATE);
    m.exchange_id = id;
    CHECK(tgl_sig_contents_build(c, n, &m.contents) == TGL_OK);
    (void)post(PEER, &m);
    tgl_sig_free(&m);
}
static void peer_offer_if_needed(void)
{
    tgl_sig_content c;
    if (!P.need || P.pending) return;
    P.need = 0; P.pending = 1; P.id += 1000;
    peer_contents(&c, PEER_SSRC);
    peer_negotiate(P.id, &c, 1);
}
static void peer_answer(uint32_t id, const tgl_sig_content *c, int n)
{
    int i;
    P.nin = 0;
    for (i = 0; i < n && i < 4; i++) P.in[P.nin++] = c[i].ssrc;          /* replaced, not merged */
    peer_negotiate(id, c, n);
}
static void peer_message(const tgl_sig_msg *m)
{
    static tgl_sig_content c[TGL_SIG_MAX_CONTENTS];
    int n = 0, i;
    if (m->type != TGL_SIG_NEGOTIATE) return;
    if (!m->contents || tgl_sig_contents_parse(m->contents, c, TGL_SIG_MAX_CONTENTS, &n) != TGL_OK) n = 0;
    if (P.pending && m->exchange_id == P.id) {
        P.pending = 0;
        for (i = 0; i < n; i++) if (c[i].ssrc == PEER_SSRC) P.out_ready = 1;
    } else if (P.pending && !P.outgoing) { P.pending = 0; peer_answer(m->exchange_id, c, n); }
    else if (!P.pending) peer_answer(m->exchange_id, c, n);
    peer_offer_if_needed();
}
static void b_message(void *ctx, const tgl_sig_msg *m) { (void)ctx; peer_message(m); }
static void b_rtp(void *ctx, const tgl_rtp_packet *p)
{
    int i;
    (void)ctx;
    for (i = 0; i < P.nin; i++) if (P.in[i] == p->ssrc && p->pt == 111) P.heard++;
}
static void b_rtcp(void *ctx, const uint8_t *p, size_t n) { (void)ctx; (void)p; (void)n; P.rtcp++; }
static void peer_work(void)
{
    static const uint8_t opus[3] = { 0xF8, 0xFF, 0xFE };                 /* 20 ms of silence */
    if (tgl_callnet_state(B) != TGL_NET_CONNECTED) return;
    if (P.out_ready && now >= P.next_rtp) {
        P.next_rtp = now + 20;
        (void)tgl_callnet_send_rtp_as(B, PEER_SSRC, P.seq++, opus, sizeof opus, 111, P.ts, 0, NULL, 0, now);
        P.ts += 960;
    }
    if ((P.out_ready || P.nin) && now >= P.next_rtcp) {                  /* a receiver report, empty */
        uint8_t rr[8] = { 0x80, 201, 0, 1, 0x0B, 0xAD, 0xF0, 0x0D };
        P.next_rtcp = now + 1000;
        (void)tgl_callnet_send_rtcp(B, rr, sizeof rr, now);
    }
}

/* ---- the wire ---- */
static void refl_send(void *ctx, const tgl_addr *from, const tgl_addr *to, const uint8_t *p, size_t n)
{
    struct sockaddr_in sa;
    static uint16_t port_a;                                              /* the first to say hello after a reset is US */
    (void)ctx; (void)from;
    (void)port_a;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET; sa.sin_port = htons(to->port); memcpy(&sa.sin_addr, to->ip, 4);
    (void)sendto(refl_fd, p, n, 0, (struct sockaddr *)&sa, sizeof sa);
}
static int port_of[2];
static void refl_poll(void)
{
    uint8_t buf[2048];
    for (;;) {
        struct sockaddr_in sa;
        socklen_t len = sizeof sa;
        ssize_t r = recvfrom(refl_fd, buf, sizeof buf, 0, (struct sockaddr *)&sa, &len);
        tgl_addr from;
        if (r <= 0) return;
        memset(&from, 0, sizeof from);
        from.fam = TGL_ADDR_V4; from.port = ntohs(sa.sin_port); memcpy(from.ip, &sa.sin_addr, 4);
        if (r > 24 && buf[24] >= 20 && buf[24] <= 63) {                  /* DTLS inside the reflector's framing */
            int fds[2], who = 1;
            struct sockaddr_in me;
            socklen_t ml = sizeof me;
            if (tgl_callnet_fds(B, fds, 2) > 0 && !getsockname(fds[0], (struct sockaddr *)&me, &ml) && ntohs(me.sin_port) == from.port) who = PEER;
            else who = US;
            if (dtls_seen[who]++ == F.dtls_drop[who]) continue;
        }
        frefl_in(&refl, &from, buf, (size_t)r);
    }
}
static void deliver(void)
{
    int i, again = 1;
    while (again) {
        again = 0;
        for (i = 0; i < q_n; i++) {
            qmsg *e = &q[i];
            if (e->used || e->due > now) continue;
            e->used = 1; again = 1;
            if (e->to == US) AM.on_signal(AM.ctx, NULL, &e->m, NULL, 0);
            else BM.on_signal(BM.ctx, NULL, &e->m, NULL, 0);
        }
    }
}

static int direct_dead;                      /* from then on nothing of ours arrives unless it goes through the reflector */
static int lose_direct(void *ctx, int port) { (void)ctx; return direct_dead && port != refl.addr.port; }

typedef struct { int we_hear, they_hear; tgl_callaudio_diag d; unsigned peer_heard; int64_t we_ms, they_ms; } result;

static result run(int outgoing, int video, int ms)
{
    result res;
    tgl_callaudio_opts o;
    tgl_callnet_cb cb;
    tgl_callnet_opts no;
    tgl_callmedia_params pa, pb;
    tgl_call_conn conn;
    struct sockaddr_in sa;
    socklen_t len = sizeof sa;
    int64_t t0;
    unsigned in0 = 0, heard0 = 0;
    int i, buf = 1 << 20;

    refl_fd = socket(AF_INET, SOCK_DGRAM, 0);
    CHECK(refl_fd >= 0);
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET; sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(bind(refl_fd, (struct sockaddr *)&sa, sizeof sa) == 0 && getsockname(refl_fd, (struct sockaddr *)&sa, &len) == 0);
    CHECK(fcntl(refl_fd, F_SETFL, O_NONBLOCK) == 0);
    (void)setsockopt(refl_fd, SOL_SOCKET, SO_RCVBUF, &buf, sizeof buf);
    memset(&refl, 0, sizeof refl);
    CHECK(tgl_addr_parse("127.0.0.1", ntohs(sa.sin_port), &refl.addr) == TGL_OK);
    memcpy(refl.tag12, "CALLTAG12345", 12); refl.send = refl_send;

    memset(&P, 0, sizeof P);
    P.outgoing = !outgoing; P.need = 1; P.id = 5; P.video = video;
    memset(neg_seen, 0, sizeof neg_seen); memset(dtls_seen, 0, sizeof dtls_seen); memset(seq_of, 0, sizeof seq_of);
    q_n = 0; now = 5000;

    memset(&o, 0, sizeof o);
    o.net.bind_ip = "127.0.0.1"; o.net.fail_ms = 60000; o.net.test_lose = lose_direct; direct_dead = 0; o.send_signal = a_signal; o.video = video; o.video_opts.device_class = 1;
    A = tgl_callaudio_new(&o);
    CHECK(A);
    tgl_callaudio_media(A, &AM);
    memset(&cb, 0, sizeof cb);
    cb.send_signal = b_signal; cb.on_message = b_message; cb.on_rtp = b_rtp; cb.on_rtcp = b_rtcp;
    memset(&no, 0, sizeof no);
    no.bind_ip = "127.0.0.1"; no.fail_ms = 60000;
    B = tgl_callnet_new(&cb, &no);
    CHECK(B);
    tgl_callnet_media(B, &BM);
    tgl_callnet_set_ssrc(B, PEER_SSRC);

    memset(&pa, 0, sizeof pa); memset(&conn, 0, sizeof conn);
    conn.id = 777; strcpy(conn.ip, "127.0.0.1"); conn.port = refl.addr.port;
    memcpy(conn.peer_tag, "CALLTAG12345XXXX", 16); conn.peer_tag_len = 16;
    pa.call_id = 1; pa.outgoing = outgoing; pa.video = video; pa.version = "7.0.0"; pa.custom_parameters = ""; pa.conn = &conn; pa.nconn = 1;
    pa.p2p_allowed = F.direct_dies;
    pb = pa; pb.outgoing = !outgoing;
    if (video && AM.set_video) AM.set_video(AM.ctx, 1);
    if (outgoing) {                                      /* the callee's side exists before the caller's first message is here */
        CHECK(BM.start(BM.ctx, NULL, &pb, now) == TGL_OK);
        CHECK(AM.start(AM.ctx, NULL, &pa, now) == TGL_OK);
    } else {
        CHECK(AM.start(AM.ctx, NULL, &pa, now) == TGL_OK);
        CHECK(BM.start(BM.ctx, NULL, &pb, now) == TGL_OK);
        peer_offer_if_needed();                          /* the caller offers at once */
    }
    (void)port_of;
    memset(&res, 0, sizeof res);
    for (t0 = now; now - t0 < ms; now += 10) {
        tgl_callaudio_stats st;
        int16_t pcm[160] = { 0 };
        if (F.direct_dies && now - t0 == 8000) direct_dead = 1;
        deliver();
        refl_poll();
        CHECK(AM.tick(AM.ctx, NULL, now) != TGL_CALLMEDIA_FAILED);
        CHECK(BM.tick(BM.ctx, NULL, now) != TGL_CALLMEDIA_FAILED);
        peer_work();
        tgl_callaudio_capture(A, pcm, 160);
        tgl_callaudio_render(A, pcm, 160);
        tgl_callaudio_stats_get(A, &st);
        if (now - t0 == ms - 3000) { in0 = st.packets_in; heard0 = P.heard; }
        if (st.packets_in && !res.we_ms) res.we_ms = now - t0;
        if (P.heard && !res.they_ms) res.they_ms = now - t0;
        usleep(1500);
    }
    {
        tgl_callaudio_stats st;
        tgl_callaudio_stats_get(A, &st);
        res.we_hear = st.packets_in > in0 + 20;          /* still coming at the end */
        res.they_hear = P.heard > heard0 + 20;
        res.peer_heard = P.heard;
        tgl_callaudio_diag_get(A, &res.d);
    }
    AM.stop(AM.ctx); tgl_callaudio_free(A);
    BM.stop(BM.ctx); tgl_callnet_free(B);
    for (i = 0; i < q_n; i++) tgl_sig_free(&q[i].m);
    close(refl_fd);
    return res;
}

static int failures;
/* need: bit 1 we must hear, bit 2 the peer must hear us. 0: a case no message of ours can repair (printed, not judged). */
static void scenario(const char *name, int outgoing, int video, int need)
{
    result r = run(outgoing, video, 24000);
    int ok = (!(need & 1) || r.we_hear) && (!(need & 2) || r.they_hear);
    printf("  %-44s %s: we hear %s (%5lld ms), peer hears %s (%5lld ms), resends %u%s\n", name, outgoing ? "calling" : "called ",
           r.we_hear ? "yes" : "NO ", (long long)r.we_ms, r.they_hear ? "yes" : "NO ", (long long)r.they_ms, r.d.neg_resends,
           !need ? "   [beyond repair]" : ok ? "" : "   <-- FAILED");
    if (!ok) failures++;
    fflush(stdout);
}
static void clear(void) { memset(&F, 0, sizeof F); F.neg_drop[0] = F.neg_drop[1] = F.dtls_drop[0] = F.dtls_drop[1] = -1; }

int main(void)
{
    int out, k, video;
    char name[64];
    for (video = 0; video < 2; video++)
        for (out = 0; out < 2; out++) {
            clear();
            scenario(video ? "clean, video from the start" : "clean", out, video, 3);
        }
    for (out = 0; out < 2; out++) {
        /* one NegotiateChannels message lost. Ours: the offer and the answer (their order depends on the role). */
        for (k = 0; k < 2; k++) {
            clear(); F.neg_drop[US] = k;
            snprintf(name, sizeof name, "our %s lost", (k == 0) == (out == 1) ? "offer" : "answer");
            scenario(name, out, 0, 3);
        }
        for (k = 0; k < 2; k++) {
            int offer = (k == 0) == (out == 0);                          /* the peer calling offers first, called it answers first */
            clear(); F.neg_drop[PEER] = k;
            snprintf(name, sizeof name, "peer's %s lost", offer ? "offer" : "answer");
            /* its offer is never repeated by it and never seen by us: nothing can create its stream. Its answer can be asked again. */
            scenario(name, out, 0, offer ? 0 : 3);
        }
        for (k = 1; k <= 3; k += 2) {
            clear(); F.delay_ms[US] = k * 1000;
            snprintf(name, sizeof name, "our messages %d s late", k);
            scenario(name, out, 0, 3);
            clear(); F.delay_ms[PEER] = k * 1000;
            snprintf(name, sizeof name, "peer's messages %d s late", k);
            scenario(name, out, 0, 3);
        }
        for (k = 0; k < 4; k++) {
            clear(); F.dtls_drop[US] = k;
            snprintf(name, sizeof name, "our DTLS datagram %d lost", k);
            scenario(name, out, 0, 3);
            clear(); F.dtls_drop[PEER] = k;
            snprintf(name, sizeof name, "peer's DTLS datagram %d lost", k);
            scenario(name, out, 0, 3);
        }
    }
    clear(); F.offer_first = 1;
    scenario("peer's offer overtakes its answer", 1, 0, 3);
    {   /* the peer model is controlled here: it must follow our move to the reflector, and both must be heard again */
        result r;
        clear(); F.direct_dies = 1;
        r = run(1, 0, 24000);
        printf("  our direct packets stop arriving at 8 s       : moves %u (reason %u), we hear %s, peer hears %s\n",
               r.d.path_quality_switches, r.d.path_quality_reason, r.we_hear ? "yes" : "NO", r.they_hear ? "yes" : "NO");
        CHECK(r.we_hear && r.they_hear && r.d.path_quality_switches == 1 && r.d.path_reflector);
    }
    if (failures) { fprintf(stderr, "test_callpeer: %d scenario(s) failed\n", failures); return 1; }
    printf("test_callpeer: OK\n");
    return 0;
}
