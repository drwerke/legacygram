/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Host tests for the voice of a call (core/tgl_callaudio.c and the NegotiateChannels contents in core/tgl_callsig.c).
 *  - the exact bytes of our offer and of our answer to an offer shaped like the one libwebrtc makes (transport-cc, header extensions,
 *    video), parser limits, and a fuzz of the contents parser and of the negotiation under ASan;
 *  - an end-to-end loopback: two complete call stacks (ICE, DTLS, SRTP, Opus, jitter buffer) over REAL UDP sockets on 127.0.0.1 through a
 *    fake reflector, with a synthetic two-tone "voice" going in on each side and the decoded signal compared at the other end: SNR after
 *    aligning the delay, latency, with a clean network, with 10 % loss, with 0..40 ms of jitter (which also reorders), mute and unmute,
 *    the peer's MediaState, the CPU governor (driven by a fake clock) and random garbage inside valid SRTP packets. */
#include "fakenet.h"
#include "vhw_fake.h"
#include "tgl_callaudio.h"
#include "tgl_ice.h"
#include <arpa/inet.h>
#include <fcntl.h>
#include <math.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static void check_fail(const char *f, int l, const char *e) { fprintf(stderr, "FAIL %s:%d: %s\n", f, l, e); exit(1); }
#define CHECK(c) do { if (!(c)) check_fail(__FILE__, __LINE__, #c); } while (0)

static unsigned rng = 1;
static unsigned rnd(void) { rng = rng * 1664525u + 1013904223u; return rng >> 8; }

/* ------------------------------------------------------------------ the harness (as in test_callnet.c) */
typedef struct { tgl_sig_msg m; int to; } qmsg;
#define QMAX 256
typedef struct { tgl_callaudio *a; tgl_callmedia media; int idx; int64_t fake_us; int fake_step; } side;
static side S[2];
static qmsg *queue[QMAX]; static int qn;
static frefl refl; static int refl_fd;
static int64_t now;
static int g_thread;                                          /* 1: engines with their own media thread, and the test runs in real time */
static int64_t real_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000; }
static int g_video;                                           /* the call was placed as a video call */
static int g_engine, g_engine_threads;                        /* the engines can do video; its codecs on threads of their own */
static int p2p_allowed = 1;                                   /* 0: everything goes through the reflector, where loss and delay are applied */
static int loss_pct, delay_max, drop_media;                 /* the reflector's behaviour for RTP */
typedef struct { int64_t due; tgl_addr to; uint8_t d[1500]; size_t n; } delayed;
static delayed dq[512]; static int dqn;
static tgl_sig_msg first_offer[2]; static int have_offer[2];
static int link_kbps, blackout, extra_delay;                /* a slow link (each direction), a dead one, a longer path */
static int64_t link_free[2]; static uint16_t link_port;     /* when each direction is free again */

static int send_signal(void *ctx, const tgl_sig_msg *m)
{
    side *s = (side *)ctx;
    qmsg *q;
    if (qn >= QMAX) return TGL_ERR_MEM;
    q = (qmsg *)calloc(1, sizeof *q);
    q->m = *m; q->m.contents = NULL;
    if (m->contents) { q->m.contents = (char *)malloc(strlen(m->contents) + 1); strcpy(q->m.contents, m->contents); q->m.contents_n = m->contents_n; }
    q->to = 1 - s->idx;
    if (m->type == TGL_SIG_NEGOTIATE && !have_offer[s->idx] && m->contents && strstr(m->contents, "payloadTypes")) {
        first_offer[s->idx] = q->m;
        first_offer[s->idx].contents = (char *)malloc(strlen(m->contents) + 1); strcpy(first_offer[s->idx].contents, m->contents);
        have_offer[s->idx] = 1;
    }
    queue[qn++] = q;
    return TGL_OK;
}
static int64_t fake_clock(void *ctx) { side *s = (side *)ctx; s->fake_us += s->fake_step; return s->fake_us; }

static void sock_send(const tgl_addr *to, const uint8_t *p, size_t n)
{
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET; sa.sin_port = htons(to->port); memcpy(&sa.sin_addr, to->ip, 4);
    (void)sendto(refl_fd, p, n, 0, (struct sockaddr *)&sa, sizeof sa);
}
static void refl_send(void *ctx, const tgl_addr *from, const tgl_addr *to, const uint8_t *p, size_t n)
{
    (void)ctx; (void)from;
    if (n > 24 && p[24] >= 128 && p[24] <= 191 && p[24 - 0] != 0) {            /* a media packet of a pair that is already running */
        if (drop_media || blackout) return;
        if (link_kbps) {                                                         /* drop-tail queue of half a second */
            int d;
            int64_t start;
            if (!link_port) link_port = to->port;
            d = to->port != link_port;
            start = link_free[d] > now ? link_free[d] : now;
            if (start - now > 500) return;
            link_free[d] = start + (int64_t)n * 8 / link_kbps;
            if ((loss_pct && (int)(rnd() % 100) < loss_pct) || dqn >= 500 || n > sizeof dq[0].d) return;
            dq[dqn].due = link_free[d] + extra_delay; dq[dqn].to = *to; dq[dqn].n = n; memcpy(dq[dqn].d, p, n); dqn++;
            return;
        }
        if (extra_delay && dqn < 500 && n <= sizeof dq[0].d) {
            dq[dqn].due = now + extra_delay; dq[dqn].to = *to; dq[dqn].n = n; memcpy(dq[dqn].d, p, n); dqn++;
            return;
        }
        if (loss_pct && (int)(rnd() % 100) < loss_pct) return;
        if (delay_max && dqn < 500 && n <= sizeof dq[0].d) {
            dq[dqn].due = now + (int64_t)(rnd() % (unsigned)(delay_max + 1)); dq[dqn].to = *to; dq[dqn].n = n; memcpy(dq[dqn].d, p, n); dqn++;
            return;
        }
    }
    sock_send(to, p, n);
}
static void flush_delayed(void)
{
    int i;
    for (i = 0; i < dqn; i++) if (dq[i].due <= now) { sock_send(&dq[i].to, dq[i].d, dq[i].n); dq[i] = dq[--dqn]; i--; }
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
        frefl_in(&refl, &from, b, (size_t)r);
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
    dqn = 0;
}
static void deliver_signals(void)
{
    int guard = 0;
    while (qn > 0 && guard++ < 1000) {
        qmsg *q = queue[0];
        memmove(queue, queue + 1, (size_t)(--qn) * sizeof queue[0]);
        S[q->to].media.on_signal(S[q->to].media.ctx, NULL, &q->m, NULL, 0);
        tgl_sig_free(&q->m);
        free(q);
    }
}
static void params(tgl_callmedia_params *p, tgl_call_conn *conn, int outgoing)
{
    memset(p, 0, sizeof *p); memset(conn, 0, sizeof *conn);
    conn[0].webrtc = 0; conn[0].id = 777; strcpy(conn[0].ip, "127.0.0.1"); conn[0].port = refl.addr.port;
    memcpy(conn[0].peer_tag, "CALLTAG12345XXXX", 16); conn[0].peer_tag_len = 16;
    p->video = g_video; p->call_id = 1; p->outgoing = outgoing; p->p2p_allowed = p2p_allowed; p->version = "7.0.0"; p->custom_parameters = ""; p->conn = conn; p->nconn = 1;
}
static int direct_lose[2];                     /* percent of side i's datagrams lost when they go straight to the other phone, not to the reflector */
static int lose_direct(void *ctx, int port) { side *s = (side *)ctx; return port != refl.addr.port && direct_lose[s->idx] && (int)(rnd() % 100) < direct_lose[s->idx]; }
static int g_cores = 1, g_video_us = 150;
static fhw HWF[2]; static int g_hw[2];                        /* 1: that side has the (fake) hardware codec */
static side video_cpu[2];                                     /* the video engine's own simulated CPU timer */
static void make_sides(int fake_cpu_a)
{
    int i;
    for (i = 0; i < 2; i++) {
        tgl_callaudio_opts o;
        memset(&o, 0, sizeof o);
        memset(&S[i], 0, sizeof S[i]);
        S[i].idx = i;
        o.net.bind_ip = "127.0.0.1"; o.net.fail_ms = 60000; o.net.test_lose = lose_direct; o.net.test_ctx = &S[i];
        o.send_signal = send_signal; o.signal_ctx = &S[i]; o.media_thread = g_thread;
        /* the CPU timer is simulated: a sanitizer build is far too slow to be measured, and the result must not depend on the machine */
        o.clock_us = fake_clock; o.clock_ctx = &S[i]; S[i].fake_step = fake_cpu_a && i == 0 ? 9000 : 150;
        o.video = g_engine;
        if (g_hw[i]) { fhw_init(&HWF[i], 1); o.video_opts.hw = &HWF[i].ops; }
        o.video_opts.device_class = 1; o.video_opts.threads = g_engine_threads;
        o.video_opts.clock_us = fake_clock; o.video_opts.clock_ctx = &video_cpu[i]; video_cpu[i].fake_step = i ? 150 : g_video_us; o.video_opts.cores = g_cores;
        S[i].a = tgl_callaudio_new(&o);
        CHECK(S[i].a);
        tgl_callaudio_media(S[i].a, &S[i].media);
    }
    memset(first_offer, 0, sizeof first_offer); have_offer[0] = have_offer[1] = 0;
    qn = 0; now = g_thread ? real_ms() : 5000; loss_pct = delay_max = drop_media = 0;
    direct_lose[0] = direct_lose[1] = 0;
    link_kbps = blackout = extra_delay = 0; link_free[0] = link_free[1] = 0; link_port = 0;
}
static void free_sides(void)
{
    int i;
    for (i = 0; i < 2; i++) { S[i].media.stop(S[i].media.ctx); tgl_callaudio_free(S[i].a); S[i].a = NULL; tgl_sig_free(&first_offer[i]); }
    while (qn > 0) { tgl_sig_free(&queue[qn - 1]->m); free(queue[--qn]); }
    close(refl_fd);
}
static void start_both(void)
{
    tgl_callmedia_params pa, pb;
    tgl_call_conn ca[1], cb[1];
    params(&pa, ca, 1); params(&pb, cb, 0);
    CHECK(S[0].media.start(S[0].media.ctx, NULL, &pa, now) == TGL_OK);
    CHECK(S[1].media.start(S[1].media.ctx, NULL, &pb, now) == TGL_OK);
}
static int tick_both(void)
{
    int r0, r1;
    deliver_signals();
    flush_delayed();
    refl_poll();
    r0 = S[0].media.tick(S[0].media.ctx, NULL, now);
    r1 = S[1].media.tick(S[1].media.ctx, NULL, now);
    deliver_signals();
    if (g_thread) { usleep(10000); now = real_ms(); } else { now += 10; usleep(200); }
    return r0 == TGL_CALLMEDIA_FAILED || r1 == TGL_CALLMEDIA_FAILED;
}

/* ------------------------------------------------------------------ signals */
#define RATE 16000
static double phase_a, phase_b;
static int16_t voice(int who, int n)       /* two tones per side, different pitch; a slow amplitude wobble like syllables */
{
    double t = (double)n / RATE, env = 0.6 + 0.4 * sin(2 * M_PI * 3.0 * t);
    return who == 0 ? (int16_t)(env * (7000 * sin(2 * M_PI * 310 * t) + 3000 * sin(2 * M_PI * 1150 * t + 1.0)))
                    : (int16_t)(env * (7000 * sin(2 * M_PI * 440 * t) + 3000 * sin(2 * M_PI * 1730 * t + 2.0)));
}

#define MAXS (RATE * 40)
static int16_t *xin[2], *yout[2];      /* what went into side i's microphone, and what side i's speaker played */
static int nsamples;

static void run_audio(int ms, int mute_a)
{
    int step;
    int16_t blk[160];
    (void)phase_a; (void)phase_b;
    for (step = 0; step < ms / 10; step++) {
        int i, w;
        for (w = 0; w < 2; w++) {
            for (i = 0; i < 160; i++) blk[i] = (mute_a && w == 0) ? 0 : voice(w, nsamples + i);
            if (nsamples + 160 <= MAXS) memcpy(xin[w] + nsamples, blk, sizeof blk);
            tgl_callaudio_capture(S[w].a, blk, 160);
        }
        tick_both();
        for (w = 0; w < 2; w++) {
            tgl_callaudio_render(S[w].a, blk, 160);
            if (nsamples + 160 <= MAXS) memcpy(yout[w] + nsamples, blk, sizeof blk);
        }
        nsamples += 160;
    }
}

/* delay (in samples) and gain that best map x (what was spoken) onto y (what was heard) over [from, from + len); SNR in dB after that */
static double snr_db(const int16_t *x, const int16_t *y, int from, int len, int maxlag, int *lag_out)
{
    int lag, best_lag = 0;
    double best = -1e30;
    for (lag = 0; lag <= maxlag; lag++) {
        double c = 0;
        int i;
        for (i = 0; i < len; i += 5) c += (double)x[from + i] * y[from + i + lag];
        if (c > best) { best = c; best_lag = lag; }
    }
    {
        int l2, lo = best_lag - 4 < 0 ? 0 : best_lag - 4;
        double bestc = -1e30;
        for (l2 = lo; l2 <= best_lag + 4; l2++) {
            double c = 0;
            int i;
            for (i = 0; i < len; i++) c += (double)x[from + i] * y[from + i + l2];
            if (c > bestc) { bestc = c; best_lag = l2; }
        }
    }
    {
        double xy = 0, yy = 0, xx = 0, e = 0, g;
        int i;
        for (i = 0; i < len; i++) { double a = x[from + i], b = y[from + best_lag + i]; xy += a * b; yy += b * b; xx += a * a; }
        g = yy > 0 ? xy / yy : 0;
        for (i = 0; i < len; i++) { double d = x[from + i] - g * y[from + best_lag + i]; e += d * d; }
        *lag_out = best_lag;
        return e > 0 ? 10 * log10(xx / e) : 99;
    }
}

static void setup_run(int fake_cpu)
{
    int i;
    refl_open();
    make_sides(fake_cpu);
    for (i = 0; i < 2; i++) { xin[i] = (int16_t *)calloc(MAXS, 2); yout[i] = (int16_t *)calloc(MAXS, 2); CHECK(xin[i] && yout[i]); }
    nsamples = 0;
    start_both();
}
static void teardown_run(void)
{
    int i;
    free_sides();
    for (i = 0; i < 2; i++) { free(xin[i]); free(yout[i]); }
}
static int connected_and_negotiated(void)
{
    tgl_callaudio_stats a, b;
    tgl_callaudio_stats_get(S[0].a, &a); tgl_callaudio_stats_get(S[1].a, &b);
    return tgl_callnet_state(tgl_callaudio_net(S[0].a)) == TGL_NET_CONNECTED && tgl_callnet_state(tgl_callaudio_net(S[1].a)) == TGL_NET_CONNECTED && a.negotiated && b.negotiated;
}
static void connect_both(void)
{
    int t;
    for (t = 0; t < 8000 && !connected_and_negotiated(); t += 10) run_audio(10, 0);
    CHECK(connected_and_negotiated());
}

/* ------------------------------------------------------------------ tests */
static void test_wire_bytes(void)
{
    /* our offer, byte for byte */
    tgl_sig_msg m;
    uint8_t out[1024];
    size_t n;
    char expect[1024], id[16], ssrc[16];
    tgl_sig_content c;
    tgl_sig_init(&m, TGL_SIG_NEGOTIATE);
    m.exchange_id = 4242;
    memset(&c, 0, sizeof c);
    c.ssrc = 1234567; c.npt = 1;
    c.pt[0].id = 111; strcpy(c.pt[0].name, "opus"); c.pt[0].clockrate = 48000; c.pt[0].channels = 2; c.pt[0].nparam = 2;
    strcpy(c.pt[0].param[1].key, "useinbandfec"); strcpy(c.pt[0].param[1].value, "1");        /* given out of order on purpose: the writer sorts */
    strcpy(c.pt[0].param[0].key, "minptime"); strcpy(c.pt[0].param[0].value, "10");
    CHECK(tgl_sig_contents_build(&c, 1, &m.contents) == TGL_OK);
    CHECK(tgl_sig_build(&m, out, sizeof out, &n) == TGL_OK);
    snprintf(id, sizeof id, "4242"); snprintf(ssrc, sizeof ssrc, "1234567");
    snprintf(expect, sizeof expect, "{\"@type\": \"NegotiateChannels\", \"contents\": [{\"payloadTypes\": [{\"channels\": 2, \"clockrate\": 48000, "
             "\"feedbackTypes\": [], \"id\": 111, \"name\": \"opus\", \"parameters\": {\"minptime\": \"10\", \"useinbandfec\": \"1\"}}], "
             "\"rtpExtensions\": [], \"ssrc\": \"%s\", \"type\": \"audio\"}], \"exchangeId\": \"%s\"}", ssrc, id);
    CHECK(n == strlen(expect) && memcmp(out, expect, n) == 0);
    tgl_sig_free(&m);
}

static const char *WEBRTC_OFFER =
    "[{\"payloadTypes\": [{\"channels\": 2, \"clockrate\": 48000, \"feedbackTypes\": [{\"subtype\": \"\", \"type\": \"transport-cc\"}], \"id\": 109, "
    "\"name\": \"opus\", \"parameters\": {\"minptime\": \"10\", \"useinbandfec\": \"1\", \"stereo\": \"0\"}}, "
    "{\"channels\": 1, \"clockrate\": 8000, \"feedbackTypes\": [], \"id\": 0, \"name\": \"PCMU\", \"parameters\": {}}], "
    "\"rtpExtensions\": [{\"id\": 2, \"uri\": \"http://www.webrtc.org/experiments/rtp-hdrext/abs-send-time\"}, "
    "{\"id\": 3, \"uri\": \"http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01\"}], \"ssrc\": \"3000000000\", \"type\": \"audio\"}, "
    "{\"payloadTypes\": [{\"clockrate\": 90000, \"id\": 100, \"name\": \"VP8\"}], \"rtpExtensions\": [], \"ssrc\": 77, \"ssrcGroups\": [{\"semantics\": \"FID\", \"ssrcs\": [\"77\", \"78\"]}], \"type\": \"video\"}]";

static void test_parse_and_answer(void)
{
    tgl_sig_content c[4];
    int n = 0, i;
    CHECK(tgl_sig_contents_parse(WEBRTC_OFFER, c, 4, &n) == TGL_OK && n == 2);
    CHECK(!c[0].video && c[0].ssrc == 3000000000u && c[0].npt == 2 && c[0].pt[0].id == 109 && strcmp(c[0].pt[0].name, "opus") == 0 && c[0].pt[0].channels == 2);
    CHECK(c[0].pt[0].nfb == 1 && strcmp(c[0].pt[0].fb[0].type, "transport-cc") == 0 && c[0].pt[0].nparam == 3 && c[0].next == 2 && c[0].ext[1].id == 3);
    CHECK(c[1].video && c[1].ssrc == 77 && c[1].npt == 1);
    CHECK(tgl_sig_contents_parse("[]", c, 4, &n) == TGL_OK && n == 0);
    CHECK(tgl_sig_contents_parse("[{\"type\": \"audio\"}]", c, 4, &n) != TGL_OK);                            /* no ssrc */
    CHECK(tgl_sig_contents_parse("[{\"type\": \"text\", \"ssrc\": 1}]", c, 4, &n) != TGL_OK);
    CHECK(tgl_sig_contents_parse("{\"a\": 1}", c, 4, &n) != TGL_OK && tgl_sig_contents_parse("[{", c, 4, &n) != TGL_OK);
    CHECK(tgl_sig_contents_parse("[{\"type\": \"audio\", \"ssrc\": \"-5\"}]", c, 4, &n) != TGL_OK);
    CHECK(tgl_sig_contents_parse("[{\"type\": \"audio\", \"ssrc\": 5, \"payloadTypes\": [{\"id\": 1, \"name\": \"averyveryverylongcodecnamethatdoesnotfit\", \"clockrate\": 1}]}]", c, 4, &n) == TGL_OK && n == 1 && c[0].npt == 0);

    /* an offer like libwebrtc's reaches a started callee: the answer is ONE audio content, the offered ssrc and payload type, no feedback,
     * no extension, only the parameters we honour; then our own offer follows */
    refl_open();
    make_sides(0);
    start_both();
    {
        tgl_sig_msg o;
        char *a, *expect_a;
        const char *p;
        size_t need;
        tgl_sig_init(&o, TGL_SIG_NEGOTIATE);
        o.exchange_id = 99;
        o.contents = (char *)malloc(strlen(WEBRTC_OFFER) + 1); strcpy(o.contents, WEBRTC_OFFER);
        while (qn > 0) { tgl_sig_free(&queue[qn - 1]->m); free(queue[--qn]); }
        have_offer[1] = 0;
        S[1].media.on_signal(S[1].media.ctx, NULL, &o, NULL, 0);
        tgl_sig_free(&o);
        /* the queue now holds what B sent: its InitialSetup / candidates first, then the answer, then its own offer */
        a = NULL;
        for (i = 0; i < qn; i++) if (queue[i]->m.type == TGL_SIG_NEGOTIATE && queue[i]->m.exchange_id == 99) a = queue[i]->m.contents;
        CHECK(a != NULL);
        need = 1024;
        expect_a = (char *)malloc(need);
        snprintf(expect_a, need, "[{\"payloadTypes\": [{\"channels\": 2, \"clockrate\": 48000, \"feedbackTypes\": [], \"id\": 109, \"name\": \"opus\", "
                 "\"parameters\": {\"minptime\": \"10\", \"useinbandfec\": \"1\"}}], \"rtpExtensions\": [], \"ssrc\": \"3000000000\", \"type\": \"audio\"}]");
        CHECK(strcmp(a, expect_a) == 0);
        free(expect_a);
        p = NULL;
        for (i = 0; i < qn; i++) if (queue[i]->m.type == TGL_SIG_NEGOTIATE && queue[i]->m.exchange_id != 99) p = queue[i]->m.contents;
        CHECK(p && strstr(p, "\"id\": 111") && strstr(p, "\"type\": \"audio\"") && !strstr(p, "transport-cc"));
        CHECK(have_offer[1]);
    }
    free_sides();
}

/* A negotiation message as if from the peer, with its packet number. */
static void inject(uint32_t exchange, uint32_t seq, const char *contents)
{
    tgl_sig_msg m;
    tgl_sig_init(&m, TGL_SIG_NEGOTIATE);
    m.exchange_id = exchange; m.seq = seq;
    m.contents = (char *)malloc(strlen(contents) + 1); strcpy(m.contents, contents);
    S[0].media.on_signal(S[0].media.ctx, NULL, &m, NULL, 0);
    tgl_sig_free(&m);
}
static int answers_to(uint32_t exchange)
{
    int i, n = 0;
    for (i = 0; i < qn; i++) if (queue[i]->to == 1 && queue[i]->m.type == TGL_SIG_NEGOTIATE && queue[i]->m.exchange_id == exchange) n++;
    return n;
}
static void drop_queue(void) { while (qn > 0) { tgl_sig_free(&queue[qn - 1]->m); free(queue[--qn]); } }

/* The caller and an offer of the peer that arrives while ours is unanswered. tgcalls repeats nothing: ignoring it for good left
 * the peer without a voice channel until the next renegotiation (turning video on). */
static void test_offer_overtaking(void)
{
    static const char *PEER = "[{\"payloadTypes\": [{\"clockrate\": 48000, \"id\": 111, \"name\": \"opus\"}], \"ssrc\": \"4000000001\", \"type\": \"audio\"}]";
    int run;
    for (run = 0; run < 2; run++) {
        uint32_t mine;
        char echo[4096];
        tgl_callaudio_stats st;
        tgl_callaudio_diag dg;
        refl_open();
        make_sides(0);
        have_offer[0] = 0;
        start_both();
        CHECK(have_offer[0]);
        mine = first_offer[0].exchange_id;
        snprintf(echo, sizeof echo, "%s", first_offer[0].contents);
        drop_queue();
        inject(99, 7, PEER);                                  /* the peer's offer, its 7th packet */
        CHECK(answers_to(99) == 0);
        inject(mine, run ? 9 : 5, echo);                      /* the answer to ours: written before (5) or after (9) that offer */
        /* written before: the offer is still open on the peer's side. Written after: our offer made the peer give it up. */
        CHECK(answers_to(99) == (run ? 0 : 1));
        tgl_callaudio_stats_get(S[0].a, &st);
        CHECK(st.negotiated == (run ? 0 : 1));
        if (!run) {
            drop_queue();
            inject(mine, 11, echo);                           /* a second copy of the answer: nothing to say, nothing to change */
            CHECK(qn == 0);
            tgl_callaudio_stats_get(S[0].a, &st);
            CHECK(st.negotiated == 1);
        }
        tgl_callaudio_diag_get(S[0].a, &dg);
        (void)dg;
        drop_queue();
        free_sides();
    }
}

/* A video offer of libwebrtc names five feedback types per codec; the parser once had room for four. */
static void test_five_feedback_types(void)
{
    static const char *V = "[{\"payloadTypes\": [{\"clockrate\": 90000, \"id\": 102, \"name\": \"H264\", \"feedbackTypes\": ["
        "{\"subtype\": \"\", \"type\": \"goog-remb\"}, {\"subtype\": \"\", \"type\": \"transport-cc\"}, {\"subtype\": \"fir\", \"type\": \"ccm\"}, "
        "{\"subtype\": \"\", \"type\": \"nack\"}, {\"subtype\": \"pli\", \"type\": \"nack\"}], "
        "\"parameters\": {\"level-asymmetry-allowed\": \"1\", \"packetization-mode\": \"1\", \"profile-level-id\": \"42e01f\"}}], "
        "\"ssrc\": \"5\", \"type\": \"video\"}]";
    tgl_sig_content c[2];
    int n = 0;
    CHECK(tgl_sig_contents_parse(V, c, 2, &n) == TGL_OK && n == 1 && c[0].npt == 1);
    CHECK(c[0].pt[0].nfb == 5 && strcmp(c[0].pt[0].fb[4].subtype, "pli") == 0);
    CHECK(c[0].pt[0].nparam == 3 && strcmp(c[0].pt[0].param[2].value, "42e01f") == 0);
}

static void test_fuzz_negotiation(void)
{
    tgl_sig_content c[4];
    int it, n;
    size_t len = strlen(WEBRTC_OFFER);
    char buf[2048];
    rng = 5;
    for (it = 0; it < 150000; it++) {
        int k, muts = 1 + (int)(rnd() % 6);
        memcpy(buf, WEBRTC_OFFER, len + 1);
        for (k = 0; k < muts; k++) {
            size_t pos = rnd() % len;
            switch (rnd() % 4) {
            case 0: buf[pos] = (char)(rnd() & 255); if (!buf[pos]) buf[pos] = ' '; break;
            case 1: buf[pos] = "{}[]\",:0123456789-\\"[rnd() % 20]; break;
            case 2: memmove(buf + pos, buf + pos + 1, len - pos); break;
            default: if (len + 2 < sizeof buf) { memmove(buf + pos + 1, buf + pos, len - pos + 1); buf[pos] = (char)(32 + rnd() % 90); } break;
            }
            len = strlen(buf);
            if (len < 2) { memcpy(buf, "[]", 3); len = 2; }
        }
        (void)tgl_sig_contents_parse(buf, c, 4, &n);
        len = strlen(WEBRTC_OFFER);
    }
    /* through the engine: mutated offers and answers must never crash it or make it send more than one answer per offer */
    refl_open();
    make_sides(0);
    start_both();
    for (it = 0; it < 4000; it++) {
        tgl_sig_msg m;
        size_t l = strlen(WEBRTC_OFFER);
        int k;
        memcpy(buf, WEBRTC_OFFER, l + 1);
        for (k = 0; k < 3; k++) buf[rnd() % l] = "{}[]\",:0123456789 abcz"[rnd() % 22];
        tgl_sig_init(&m, TGL_SIG_NEGOTIATE);
        m.exchange_id = rnd() % 5 ? rnd() : 0;
        m.contents = (char *)malloc(strlen(buf) + 1); strcpy(m.contents, buf);
        S[1].media.on_signal(S[1].media.ctx, NULL, &m, NULL, 0);
        tgl_sig_free(&m);
        while (qn > 0) { tgl_sig_free(&queue[qn - 1]->m); free(queue[--qn]); }
    }
    free_sides();
}

static void test_loopback_clean(void)
{
    tgl_callaudio_stats a, b;
    int lag, from;
    double snr0, snr1;
    setup_run(0);
    connect_both();
    run_audio(6000, 0);
    tgl_callaudio_stats_get(S[0].a, &a); tgl_callaudio_stats_get(S[1].a, &b);
    from = nsamples - RATE * 2 - 4000;
    snr0 = snr_db(xin[0], yout[1], from, RATE, 4800, &lag);           /* A spoke, B heard */
    printf("  clean:  A->B SNR %.1f dB, delay %d ms", snr0, lag * 1000 / RATE);
    CHECK(lag * 1000 / RATE < 250);
    snr1 = snr_db(xin[1], yout[0], from, RATE, 4800, &lag);
    printf("; B->A SNR %.1f dB, delay %d ms; B jitter target %d ms, A bitrate %d, complexity %d, packets %u/%u\n", snr1, lag * 1000 / RATE, b.jb.target_ms, a.bitrate, a.complexity, a.packets_out, b.packets_in);
    CHECK(snr0 > 12.0 && snr1 > 12.0);
    CHECK(lag * 1000 / RATE < 250);
    CHECK(a.packets_out > 250 && b.packets_in > 250 && b.jb.lost == 0 && b.jb.underruns <= 1);
    CHECK(a.level == 0 && a.complexity == 2 && a.bitrate == 20000);
    CHECK(a.rtt_ms >= 0 || a.packets_out > 0);                          /* the first report may not have come yet: only checks nothing broke */
    teardown_run();
}

static void test_loopback_loss_jitter(void)
{
    tgl_callaudio_stats b;
    int lag, from;
    double snr;
    p2p_allowed = 0;
    setup_run(0);
    connect_both();
    loss_pct = 10;
    run_audio(10000, 0);
    tgl_callaudio_stats_get(S[1].a, &b);
    from = nsamples - RATE * 2 - 4000;
    snr = snr_db(xin[0], yout[1], from, RATE, 4800, &lag);
    printf("  10%% loss: SNR %.1f dB, delay %d ms, lost %u, repaired from FEC %u, concealed %u\n", snr, lag * 1000 / RATE, b.jb.lost, b.jb.fec, b.jb.plc);
    CHECK(b.jb.lost > 20 && b.jb.fec > 10);
    CHECK(snr > 6.0);
    teardown_run();

    setup_run(0);
    connect_both();
    delay_max = 40;
    run_audio(10000, 0);
    tgl_callaudio_stats_get(S[1].a, &b);
    from = nsamples - RATE * 2 - 4000;
    snr = snr_db(xin[0], yout[1], from, RATE, 8000, &lag);
    printf("  0..40 ms jitter + reordering: SNR %.1f dB, delay %d ms, target %d ms, late %u, duplicates %u, underruns %u\n", snr, lag * 1000 / RATE, b.jb.target_ms, b.jb.late, b.jb.duplicate, b.jb.underruns);
    CHECK(snr > 6.0 && lag * 1000 / RATE < 400);
    teardown_run();
    p2p_allowed = 1;
}

/* A video call reaches an engine without video: it must go on as a voice call, not end. */
static void test_video_call_as_voice(void)
{
    tgl_callaudio_stats b;
    g_video = 1;
    setup_run(0);
    connect_both();
    run_audio(2000, 0);
    tgl_callaudio_stats_get(S[1].a, &b);
    CHECK(b.packets_in > 60);
    teardown_run();
    g_video = 0;
}

/* ---- video ---- */
#define CW 320
#define CH 240
static unsigned video_serial[2];
static int video_got[2], video_fed;

/* A synthetic camera: dark left half, bright right half, a bar that moves so that there is something to encode. */
static void video_step(void)
{
    static uint8_t y[CW * CH], uv[CW * CH / 2];
    static int64_t next;                                       /* 12.5 a second, on the simulated or the real clock */
    int i, x, r;
    if (next > now + 80) next = now;                           /* a new run started its clock again */
    if (now >= next) {
        next = now + 80;
        for (r = 0; r < CH; r++) for (x = 0; x < CW; x++) y[r * CW + x] = (uint8_t)((x < CW / 2 ? 50 : 190) + (r / 8 == video_fed % (CH / 8) ? 40 : 0));
        memset(uv, 128, sizeof uv);
        for (i = 0; i < 2; i++) if (tgl_callaudio_video(S[i].a)) tgl_video_capture(tgl_callaudio_video(S[i].a), y, CW, uv, CW, CW, CH, 0, now);
        video_fed++;
    }
    for (i = 0; i < 2; i++) {
        tgl_video_frame f;
        if (!tgl_callaudio_video(S[i].a) || !tgl_video_frame_get(tgl_callaudio_video(S[i].a), &video_serial[i], &f)) continue;
        if (f.picture) {
            uint8_t *py, *puv;
            int sy, suv, w, h;
            CHECK(fhw_pic_map(f.picture, 0, &py, &sy, &puv, &suv, &w, &h) && w == f.w && h == f.h);
            CHECK(py[sy * (h - 3) + w / 4] < 130 && py[sy * (h - 3) + w * 3 / 4] > 110);
            tgl_video_frame_release(tgl_callaudio_video(S[i].a), &f);
            video_got[i]++;
            continue;
        }
        CHECK(f.w >= 64 && f.h >= 64 && f.y[f.stride_y * (f.h - 3) + f.w / 4] < 130 && f.y[f.stride_y * (f.h - 3) + f.w * 3 / 4] > 110);
        video_got[i]++;
    }
}
static void run_video(int ms)
{
    int t;
    for (t = 0; t < ms; t += 10) { run_audio(10, 0); video_step(); }
}
static void camera(int i, int on) { S[i].media.set_video(S[i].media.ctx, on); }
static tgl_video_stats vstats(int i)
{
    tgl_video_stats st;
    tgl_video_stats_get(tgl_callaudio_video(S[i].a), &st);
    return st;
}

/* The same call, the same network and the same random numbers, with and without the pictures: the voice must not be worse. */
static void audio_figures(int with_video, int loss, double *snr, int *delay_ms)
{
    int lag, from;
    p2p_allowed = 0; rng = 12345;
    g_engine = 1; g_video = with_video;
    setup_run(0);
    if (with_video) { camera(0, 1); camera(1, 1); }
    connect_both();
    loss_pct = loss;
    video_got[0] = video_got[1] = 0;
    run_video(12000);
    from = nsamples - RATE * 2 - 4000;
    *snr = snr_db(xin[0], yout[1], from, RATE, 4800, &lag);      /* the test voice is periodic: a longer search finds false delays */
    *delay_ms = lag * 1000 / RATE;
    if (with_video) {
        tgl_video_stats a = vstats(0), b = vstats(1);
        printf("  video at %d%% loss: %u/%u frames sent, %u/%u shown, nack %u, pli %u, retransmitted %u, level %d\n", loss,
               a.frames_out, b.frames_out, b.frames_in, a.frames_in, b.nack_out, b.pli_out, a.retransmits, a.level);
        CHECK(video_got[0] > (loss ? 40 : 90) && video_got[1] > (loss ? 40 : 90));
        CHECK(!a.off && !b.off);
    }
    teardown_run();
    g_engine = g_video = 0; p2p_allowed = 1;
}
static void test_video_loopback(void)
{
    int loss;
    for (loss = 0; loss <= 10; loss += 10) {
        double s0, s1;
        int d0, d1;
        audio_figures(0, loss, &s0, &d0);
        audio_figures(1, loss, &s1, &d1);
        printf("  voice at %d%% loss: SNR %.1f dB without video, %.1f dB with; delay %d ms without, %d ms with\n", loss, s0, s1, d0, d1);
        CHECK(s1 > s0 - 2.5 && d1 <= d0 + 40);
    }
}

/* Camera turned on in the middle of a voice call, off and on again; then more calls on the same objects, voice and video. */
static void test_video_toggle_and_again(void)
{
    int call, i;
    g_engine = 1;
    setup_run(0);
    for (call = 0; call < 3; call++) {
        if (call) {
            for (i = 0; i < 2; i++) S[i].media.stop(S[i].media.ctx);
            while (qn > 0) { tgl_sig_free(&queue[qn - 1]->m); free(queue[--qn]); }
            for (i = 0; i < 2; i++) { tgl_sig_free(&first_offer[i]); have_offer[i] = 0; }
            memset(first_offer, 0, sizeof first_offer);
            dqn = 0; nsamples = 0;
            start_both();
        }
        video_got[0] = video_got[1] = 0;
        connect_both();
        run_video(1000);
        CHECK(!video_got[0] && !video_got[1]);                     /* nothing left over from the call before, no camera by itself */
        camera(call % 2, 1);
        run_video(3000);
        CHECK(video_got[!(call % 2)] > 15 && !video_got[call % 2]);
        camera(!(call % 2), 1);
        run_video(3000);
        CHECK(video_got[0] > 15 && video_got[1] > 15);
        camera(0, 0);
        run_video(2000);
        video_got[0] = video_got[1] = 0;
        run_video(2000);
        CHECK(video_got[0] > 10 && !video_got[1]);
        camera(0, 1);
        run_video(3000);
        CHECK(video_got[1] > 10);
    }
    teardown_run();
    g_engine = 0;
}

/* A picture that costs 32 ms each way, 12.5 a second: 80 % of a single core, 40 % of each of two. With one core side 0 must give up its
 * own camera before the picture of the other side; with two it must not give up anything. */
static void test_video_governor(void)
{
    int cores, t, got, order_ok;
    for (cores = 1; cores <= 2; cores++) {
        tgl_video_stats st;
        /* one core: far too slow at any step, so that every step is walked through */
        got = order_ok = 0;
        g_engine = 1; g_cores = cores; g_video_us = cores == 1 ? 150000 : 32000;
        setup_run(0);
        camera(0, 1); camera(1, 1);
        connect_both();
        for (t = 0; t < 30000; t += 500) {
            run_video(500);
            st = vstats(0);
            if (st.tx_off && !st.off && !order_ok) {
                order_ok = 1;
                video_got[0] = 0; run_video(1500); got = video_got[0];          /* the other side is still on screen */
            }
            if (st.off) break;
        }
        st = vstats(0);
        printf("  video governor, %d core(s): level %d, camera stopped %d, all off %d, cause %d\n", cores, st.level, order_ok, st.off, st.cause);
        if (cores == 1) {
            CHECK(order_ok && got > 3 && st.off && st.cause == 1);
            tgl_video_retry(tgl_callaudio_video(S[0].a));
            st = vstats(0);
            CHECK(!st.off && !st.tx_off && st.sending);
        } else CHECK(st.level == 0 && !st.off && !order_ok && st.sending && st.receiving);
        teardown_run();
    }
    g_engine = 0; g_cores = 1; g_video_us = 150;
}

/* A bad network: the voice goes on, the pictures slow down or pause, and come back by themselves; never switched off for good,
 * and no storm of requests for what was lost. */
static void bad_link(const char *name, int loss, int kbps, int dead_ms, int delay_ms, int bad_ms)
{
    tgl_callaudio_stats a0, a1;
    tgl_video_stats st[2];
    unsigned paused = 0;
    int i, t;
    g_engine = 1; g_video = 1; p2p_allowed = 0; rng = 777;
    setup_run(0);
    camera(0, 1); camera(1, 1);
    connect_both();
    run_video(5000);
    loss_pct = loss; link_kbps = kbps; extra_delay = delay_ms;
    if (dead_ms) { blackout = 1; run_video(dead_ms); blackout = 0; }
    tgl_callaudio_stats_get(S[1].a, &a0);
    for (t = 0; t < bad_ms; t += 500) {
        run_video(500);
        paused |= (unsigned)(vstats(0).paused | vstats(1).paused);
    }
    tgl_callaudio_stats_get(S[1].a, &a1);
    for (i = 0; i < 2; i++) st[i] = vstats(i);
    loss_pct = link_kbps = extra_delay = 0;
    run_video(45000);                                          /* the longest pause is 30 s, plus the probe */
    video_got[0] = video_got[1] = 0;
    run_video(3000);
    printf("  %-28s nack %u/%u, pli %u/%u, pauses %u/%u%s, level %d/%d; after: %d and %d pictures\n", name, st[0].nack_out, st[1].nack_out,
           st[0].pli_out, st[1].pli_out, st[0].pauses, st[1].pauses, paused ? " (picture paused)" : "", vstats(0).level, vstats(1).level,
           video_got[0], video_got[1]);
    for (i = 0; i < 2; i++) {
        CHECK(!vstats(i).off && !vstats(i).tx_off && !vstats(i).paused && !vstats(i).tx_paused);
        CHECK(st[i].pli_out <= (unsigned)(bad_ms + dead_ms) / 2000 + 8);
        CHECK(st[i].nack_out <= (unsigned)(bad_ms + dead_ms) / 1000 * 60 + 60);
    }
    CHECK(video_got[0] > 15 && video_got[1] > 15);
    if (bad_ms && loss < 30) CHECK(a1.packets_in - a0.packets_in > (unsigned)bad_ms / 20 * (unsigned)(100 - loss) / 200);   /* the voice */
    teardown_run();
    g_engine = g_video = 0; p2p_allowed = 1;
}
static void test_bad_links(void)
{
    bad_link("loss 5 %", 5, 0, 0, 0, 20000);
    bad_link("loss 15 %", 15, 0, 0, 0, 20000);
    bad_link("loss 30 %", 30, 0, 0, 0, 20000);
    bad_link("300 kbit/s", 0, 300, 0, 0, 20000);
    bad_link("100 kbit/s, loss 5 %", 5, 100, 0, 0, 20000);
    bad_link("4 s blackout", 0, 0, 4000, 0, 4000);
    bad_link("a path 400 ms longer", 2, 0, 0, 400, 15000);
}

/* The codecs on their own threads, in real time. */
static void test_video_threads(void)
{
    g_engine = g_engine_threads = g_thread = 1;
    setup_run(0);
    camera(0, 1); camera(1, 1);
    video_got[0] = video_got[1] = 0;
    connect_both();
    run_video(4000);
    printf("  video on threads: %d and %d pictures shown\n", video_got[0], video_got[1]);
    CHECK(video_got[0] > 10 && video_got[1] > 10);
    teardown_run();
    g_engine = g_engine_threads = g_thread = 0;
}

/* ---- hardware H.264 ---- */
static void run_hw(int ms) { video_got[0] = video_got[1] = 0; run_video(ms); }
static void hw_call(int a, int b)
{
    g_engine = 1; g_video = 1; g_hw[0] = a; g_hw[1] = b; p2p_allowed = 0; rng = 4321;
    setup_run(0);
    camera(0, 1); camera(1, 1);
    connect_both();
    run_hw(4000);
}
static void hw_end(int a, int b)
{
    int i;
    for (i = 0; i < 2; i++) S[i].media.stop(S[i].media.ctx);
    for (i = 0; i < 2; i++) if (g_hw[i]) CHECK(!HWF[i].encoders && !HWF[i].decoders);     /* hang up frees every session */
    teardown_run();
    for (i = 0; i < 2; i++) if (g_hw[i]) CHECK(!HWF[i].pictures);
    (void)a; (void)b;
    g_engine = g_video = 0; g_hw[0] = g_hw[1] = 0; p2p_allowed = 1;
}

static void test_h264_call(void)
{
    int i;
    /* both sides have the hardware: H.264 each way, with loss */
    hw_call(1, 1);
    CHECK(video_got[0] > 20 && video_got[1] > 20);
    loss_pct = 8;
    run_hw(8000);
    loss_pct = 0;
    run_hw(3000);
    CHECK(video_got[0] > 20 && video_got[1] > 20);
    for (i = 0; i < 2; i++) {
        tgl_video_stats st = vstats(i);
        printf("  H.264 side %d: sent %u, shown %u, keys %u/%u, nack %u, pli %u, level %d\n", i, st.frames_out, st.frames_in,
               st.keys_tx, st.keys_rx, st.nack_out, st.pli_out, st.level);
        CHECK(st.codec_tx == TGL_VIDEO_H264 && st.codec_rx == TGL_VIDEO_H264 && st.hw && !st.hw_errors && !st.off && st.level == 0);
        CHECK(HWF[i].encoders == 1 && HWF[i].decoders == 1 && HWF[i].width_in == 480 && HWF[i].height_in == 360);
    }
    /* to the background and back: every session goes, and comes again with a key picture */
    tgl_video_set_background(tgl_callaudio_video(S[0].a), 1);
    run_hw(1500);
    CHECK(!HWF[0].encoders && !HWF[0].decoders && !video_got[0]);
    tgl_video_set_background(tgl_callaudio_video(S[0].a), 0);
    i = (int)HWF[0].keys;
    run_hw(3000);
    CHECK(HWF[0].encoders == 1 && HWF[0].decoders == 1 && (int)HWF[0].keys > i && video_got[0] > 10 && video_got[1] > 10);
    /* camera off: the encoder is released; on again */
    camera(0, 0);
    run_hw(2000);
    CHECK(!HWF[0].encoders && !HWF[1].decoders);
    camera(0, 1);
    run_hw(3000);
    CHECK(video_got[1] > 10 && HWF[0].encoders == 1 && HWF[1].decoders == 1);
    CHECK(!vstats(0).hw_errors && !vstats(1).hw_errors && !vstats(0).fallbacks);
    hw_end(1, 1);

    /* one side without it: VP8 both ways, as before */
    hw_call(1, 0);
    for (i = 0; i < 2; i++) CHECK(vstats(i).codec_tx == TGL_VIDEO_VP8 && vstats(i).codec_rx == TGL_VIDEO_VP8);
    CHECK(video_got[0] > 20 && video_got[1] > 20 && !HWF[0].made_enc && !HWF[0].made_dec);
    hw_end(1, 0);
}

static void test_h264_failures(void)
{
    /* a hiccup of each: the session is made anew and the pictures go on in H.264 */
    hw_call(1, 1);
    HWF[0].fail_enc = 1; HWF[1].fail_dec = 2;
    run_hw(5000);
    CHECK(video_got[1] > 20 && vstats(0).codec_tx == TGL_VIDEO_H264 && vstats(0).hw_errors == 1 && vstats(1).hw_errors == 2);
    CHECK(HWF[0].made_enc == 2 && HWF[1].made_dec >= 2 && !vstats(0).fallbacks && !vstats(1).fallbacks);
    /* the encoder gives up for good: our picture goes on as VP8, without a new negotiation */
    HWF[0].fail_enc = -1;
    run_hw(5000);
    CHECK(vstats(0).codec_tx == TGL_VIDEO_VP8 && vstats(0).fallbacks == 1 && !HWF[0].encoders);
    run_hw(3000);
    CHECK(video_got[1] > 20 && vstats(1).codec_rx == TGL_VIDEO_VP8 && video_got[0] > 20);
    hw_end(1, 1);
    /* the decoder gives up for good: the call goes on, voice and our picture, and the phone stops asking for H.264 */
    hw_call(1, 1);
    HWF[1].fail_dec = -1;
    run_hw(2000);
    camera(0, 0); run_hw(1000); camera(0, 1);
    run_hw(9000);
    CHECK(vstats(1).fallbacks == 1 && !HWF[1].decoders && video_got[0] > 20);
    CHECK(tgl_video_hw_usable(tgl_callaudio_video(S[1].a), 1) == 0 && tgl_video_hw_usable(tgl_callaudio_video(S[1].a), 0) == 1);
    /* the peer's next offer is answered with VP8 alone */
    camera(0, 0); run_hw(2000); camera(0, 1); run_hw(5000);
    CHECK(vstats(1).codec_rx == TGL_VIDEO_VP8 && video_got[1] > 20 && connected_and_negotiated());
    hw_end(1, 1);
}

static void test_mute_and_state(void)
{
    tgl_callaudio_stats a0, a1, b0, b1;
    tgl_sig_msg m;
    setup_run(0);
    connect_both();
    run_audio(1500, 0);
    tgl_callaudio_stats_get(S[0].a, &a0); tgl_callaudio_stats_get(S[1].a, &b0);
    S[0].media.set_muted(S[0].media.ctx, 1);
    run_audio(1500, 1);
    tgl_callaudio_stats_get(S[0].a, &a1); tgl_callaudio_stats_get(S[1].a, &b1);
    CHECK(a1.packets_out <= a0.packets_out + 3 && b1.packets_in <= b0.packets_in + 3);          /* a muted microphone sends nothing */
    /* the peer's MediaState is remembered */
    tgl_sig_init(&m, TGL_SIG_MEDIA_STATE); m.muted = 1;
    S[1].media.on_signal(S[1].media.ctx, NULL, &m, NULL, 0);
    tgl_callaudio_stats_get(S[1].a, &b1);
    CHECK(b1.peer_muted == 1);
    m.muted = 0;
    S[1].media.on_signal(S[1].media.ctx, NULL, &m, NULL, 0);
    S[0].media.set_muted(S[0].media.ctx, 0);
    run_audio(2500, 0);
    tgl_callaudio_stats_get(S[0].a, &a1); tgl_callaudio_stats_get(S[1].a, &b1);
    CHECK(b1.peer_muted == 0 && a1.packets_out > a0.packets_out + 100 && b1.packets_in > b0.packets_in + 100);
    {   /* and the sound is back after the pause */
        int lag;
        double snr = snr_db(xin[0], yout[1], nsamples - RATE - 4000, RATE / 2, 4800, &lag);

        CHECK(snr > 10.0);
    }
    teardown_run();
}

static void test_governor(void)
{
    tgl_callaudio_stats a;
    uint32_t bytes_before, bytes_after;
    setup_run(1);                             /* A's CPU timer says every encode takes 9 ms: far too slow for a 20 ms frame */
    connect_both();
    run_audio(1000, 0);
    tgl_callaudio_stats_get(S[0].a, &a);
    bytes_before = a.bitrate;
    run_audio(12000, 0);
    tgl_callaudio_stats_get(S[0].a, &a);
    bytes_after = a.bitrate;
    printf("  governor: level %d, complexity %d, bitrate %u -> %u, load %d permille\n", a.level, a.complexity, bytes_before, bytes_after, a.load_permille);
    CHECK(a.level == 4 && a.complexity == 0 && bytes_after <= 12000 && bytes_before == 20000);
    {   /* the call still carries sound at the lowest level */
        int lag;
        double snr = snr_db(xin[0], yout[1], nsamples - RATE * 2, RATE, 4800, &lag);
        printf("  governor level 4 (12 kbit/s narrowband, complexity 0): SNR %.1f dB\n", snr);
        CHECK(snr > 5.0);
    }
    teardown_run();
}

/* The voice is slow for some seconds while the picture is on (one core): it must get its quality back, and the picture must stay. */
static void test_busy_moment(void)
{
    tgl_callaudio_stats a;
    tgl_video_stats st;
    int worst;
    g_engine = 1; g_cores = 1;
    setup_run(0);
    camera(0, 1); camera(1, 1);
    connect_both();
    run_video(3000);
    S[0].fake_step = 9000;
    run_video(4500);
    tgl_callaudio_stats_get(S[0].a, &a);
    worst = a.level;
    S[0].fake_step = 150;
    run_video(40000);
    tgl_callaudio_stats_get(S[0].a, &a);
    st = vstats(0);
    printf("  busy moment: voice level %d -> %d, video level %d, off %d\n", worst, a.level, st.level, st.off);
    CHECK(worst >= 1 && a.level < worst && !st.off && !st.tx_off && st.sending && st.receiving);
    teardown_run();
    g_engine = 0;
}

static void test_garbage_media(void)
{
    tgl_callaudio_stats b;
    int i;
    setup_run(0);
    connect_both();
    run_audio(500, 0);
    rng = 77;
    for (i = 0; i < 4000; i++) {
        uint8_t pay[700];
        size_t len = 1 + rnd() % 650, k;
        for (k = 0; k < len; k++) pay[k] = (uint8_t)rnd();
        (void)tgl_callnet_send_rtp(tgl_callaudio_net(S[0].a), pay, len, i % 7 ? 111 : (uint8_t)(rnd() % 128), rnd() % 3 ? 960u * (uint32_t)i : rnd(), (int)(rnd() & 1), NULL, 0, now);
        if (i % 4 == 0) run_audio(10, 0);
    }
    run_audio(3000, 0);
    tgl_callaudio_stats_get(S[1].a, &b);
    CHECK(b.active && b.packets_in + b.ignored_in > 1000);
    {   /* and the call recovers: clean audio gets through again */
        int lag;
        double snr;
        run_audio(4000, 0);
        snr = snr_db(xin[0], yout[1], nsamples - RATE * 2, RATE, 8000, &lag);
        tgl_callaudio_stats_get(S[1].a, &b);
        CHECK(snr > 8.0);
    }
    teardown_run();
}

/* A call of 10 minutes of simulated time with 10 % loss and a 3 s burst of lost media every 15 s: the checks keep answering, so the
 * state shown to the user must stay "connected" the whole time, and the diagnostics must see the bursts (and nothing longer). */
static void test_long_call_bursty(void)
{
    tgl_callaudio_diag d;
    int sec, w, bad_state = 0, k;
    p2p_allowed = 0;
    setup_run(0);
    connect_both();
    loss_pct = 10;
    for (sec = 0; sec < 600; sec++) {
        drop_media = (sec % 15) >= 12;                                   /* seconds 12, 13, 14 of every 15 */
        for (k = 0; k < 10; k++) {
            run_audio(100, 0);
            for (w = 0; w < 2; w++) {
                int ns = S[w].media.net_state(S[w].media.ctx);
                if (ns == TGL_NET_RECONNECTING || ns == TGL_NET_FAILED || ns == TGL_NET_CONNECTING) bad_state++;
            }
        }
    }
    drop_media = 0;
    CHECK(bad_state == 0);
    tgl_callaudio_diag_get(S[1].a, &d);
    printf("  10 min: gaps %u, longest %d ms, pair switches %u, consent failures %u, auth drops %u, replay drops %u, underruns %u\n",
           d.gaps, d.gap_max_ms, d.pair_switches, d.consent_fail, d.srtp_auth, d.srtp_replay, d.jb_underruns);
    CHECK(d.gaps >= 30 && d.gaps <= 45);                                 /* the 40 bursts, each seen once */
    CHECK(d.gap_max_ms < 4500);
    CHECK(d.pair_switches <= 1 && d.srtp_auth == 0);
    CHECK(d.last_gap_cause == 5);                                        /* the path lived (checks answered), the relay or peer sent nothing */
    teardown_run();

    /* and without the bursts, plain 15 % loss: no gap at all, however long */
    setup_run(0);
    connect_both();
    loss_pct = 15;
    for (sec = 0; sec < 300; sec++) run_audio(1000, 0);
    tgl_callaudio_diag_get(S[0].a, &d);
    CHECK(d.gaps == 0);
    printf("  15%% loss: peer reports %u, lost %u, worst %d%%, seconds with a voice %u\n", d.peer_reports, d.peer_lost, d.peer_loss_max_pct, d.mic_voice_s);
    CHECK(d.peer_reports > 200 && d.peer_lost > 1000 && d.peer_loss_max_pct >= 15);      /* what the other side did not hear is known here */
    CHECK(d.mic_voice_s > 250);
    for (w = 0; w < 2; w++) CHECK(S[w].media.net_state(S[w].media.ctx) == TGL_NET_CONNECTED || S[w].media.net_state(S[w].media.ctx) == TGL_NET_WEAK);
    teardown_run();
}

/* A direct path that goes bad during the call: side 0 (calling, controlling) must take the reflector, and the voice must be heard at
 * the other end again. The media's own evidence (the peer's loss reports, the incoming loss) reaches ICE through the whole stack. */
static unsigned got_in(int w) { tgl_callaudio_stats s; tgl_callaudio_stats_get(S[w].a, &s); return s.packets_in; }
static void leaves_bad_path(const char *name, int ab, int ba, int limit_ms)
{
    tgl_callaudio_diag d;
    unsigned in0, in1;
    int t, via = 0, lt, rt;
    rng = 99;
    setup_run(0);
    connect_both();
    run_audio(6000, 0);
    CHECK(tgl_callnet_selected(tgl_callaudio_net(S[0].a), &lt, &rt, &via) && !via);
    direct_lose[0] = ab; direct_lose[1] = ba;
    for (t = 0; t < 15000 && !via; t += 100) { run_audio(100, 0); CHECK(tgl_callnet_selected(tgl_callaudio_net(S[0].a), &lt, &rt, &via)); }
    run_audio(1000, 0);
    tgl_callaudio_diag_get(S[0].a, &d);
    printf("  %-34s reflector after %d ms (reason %u, loss before %u %%)\n", name, t, d.path_quality_reason, d.path_quality_loss_pct);
    CHECK(via && t <= limit_ms);
    CHECK(tgl_callnet_selected(tgl_callaudio_net(S[1].a), &lt, &rt, &via) && via);
    in0 = got_in(0); in1 = got_in(1);
    run_audio(6000, 0);
    CHECK(got_in(1) - in1 > 270 && got_in(0) - in0 > 270);                    /* of 300 packets each way */
    run_audio(8000, 0);
    tgl_callaudio_diag_get(S[0].a, &d);
    CHECK(d.path_quality_switches == 1);
    teardown_run();
}
static void test_bad_paths(void)
{
    tgl_callaudio_diag d;
    p2p_allowed = 1;                                                          /* the test before left it off */
    leaves_bad_path("our packets all lost", 100, 0, 4500);
    leaves_bad_path("the peer's packets all lost", 0, 100, 4500);
    leaves_bad_path("half of ours lost", 50, 0, 6000);
    leaves_bad_path("half of each way lost", 50, 50, 6000);
    /* a muted peer and a muted microphone are not a bad path */
    setup_run(0);
    connect_both();
    S[0].media.set_muted(S[0].media.ctx, 1); S[1].media.set_muted(S[1].media.ctx, 1);
    run_audio(20000, 0);
    tgl_callaudio_diag_get(S[0].a, &d);
    CHECK(d.path_quality_switches == 0);
    teardown_run();
}

/* The media thread: the same call with the engines pumping themselves, in real time. The client side (tick) only signals. */
static void test_media_thread(void)
{
    tgl_callaudio_stats a, b;
    tgl_callaudio_diag d;
    g_thread = 1;
    p2p_allowed = 0;
    setup_run(0);
    connect_both();
    run_audio(4000, 0);
    tgl_callaudio_stats_get(S[0].a, &a); tgl_callaudio_stats_get(S[1].a, &b);
    tgl_callaudio_diag_get(S[0].a, &d);
    printf("  media thread: packets %u/%u, gaps %u, pump stall max %d ms\n", a.packets_in, b.packets_in, d.gaps, d.pump_stall_max_ms);
    CHECK(a.packets_in > 100 && b.packets_in > 100);
    CHECK(d.gaps == 0 && d.pkts_in_s > 30);
    teardown_run();
    g_thread = 0;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    test_wire_bytes();
    test_parse_and_answer();
    test_five_feedback_types();
    test_offer_overtaking();
    test_fuzz_negotiation();
    test_loopback_clean();
    test_loopback_loss_jitter();
    test_video_call_as_voice();
    test_video_loopback();
    test_h264_call();
    test_h264_failures();
    test_video_toggle_and_again();
    test_video_governor();
    test_bad_links();
    test_video_threads();
    test_mute_and_state();
    test_governor();
    test_busy_moment();
    test_garbage_media();
    test_long_call_bursty();
    test_bad_paths();
    test_media_thread();
    printf("test_callaudio: ok\n");
    return 0;
}
