/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_callaudio.h"
#include "tgl_crypto.h"
#include "tgl_ring.h"
#include "tgl_rtcp.h"
#include <opus/opus.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach/mach_time.h>
#else
#include <time.h>
#endif

#define CLOCK 48000                         /* RTP clock of Opus */
#define OPUS_PT 111                         /* the payload type we offer (what libwebrtc uses); the peer's answer is what counts */
#define MAX_FRAME 5760                      /* 120 ms at 48 kHz */
#define MAX_CATCHUP 12                      /* frames encoded per tick after a stall */
#define OFFER_RETRY_MS 4000
#define LEVELS 5

struct tgl_callaudio {
    tgl_callaudio_opts o;
    int rate, frame;                        /* PCM rate, samples per 20 ms */
    tgl_callnet *net; tgl_callmedia netm;
    tgl_callmgr *mgr;
    int started, outgoing;
    int64_t now;                            /* the time of the tick being processed (callbacks use it) */
    /* rings (audio thread <-> client thread) */
    tgl_ring cap, play;
    int flush_play; int active;             /* accessed with atomics */
    unsigned play_underruns;
    /* codec */
    OpusEncoder *enc; OpusDecoder *dec;
    int16_t pcm[MAX_FRAME];
    /* negotiation */
    uint32_t ssrc, offer_id; int offer_pending, offer_sent, offer_tries; int64_t offer_at;
    int tx_pt, neg_failed;
    int have_rx, rx_pt; uint32_t rx_ssrc;
    int peer_muted, muted;
    /* send */
    uint32_t ts; int marker; unsigned pkts_out; tgl_rtcp_tx tx;
    /* receive */
    tgl_jb *jb; tgl_rtcp_rx rx; int64_t last_rx_ms;
    /* rtcp and quality */
    int64_t next_rtcp; int rtt_ms, peer_loss; int loss_set;
    int bad_secs; int64_t bucket_at; unsigned b_recv, b_lost; int64_t weak_until;
    /* governor */
    int level, enc_us, dec_us; int64_t gov_at;
    tgl_callaudio_stats st;
    /* the media thread (optional): everything that touches the engine runs under mu */
    pthread_mutex_t mu; pthread_t th; int th_run, th_stop, pump_rc;
    /* diagnostics: numbers only */
    tgl_callaudio_diag dg;
    int64_t pump_last, main_last, last_tx_ms, diag_at;
    int stall_win;                          /* longest pause of the pump since the last packet arrived */
    unsigned prev_in, prev_out;
    struct { unsigned sw, auth, replay, stun; } snap;    /* the counters when the last packet arrived */
};

/* ------------------------------------------------------------------ time */
static int64_t mono_us(void)
{
#ifdef __APPLE__
    static mach_timebase_info_data_t tb;
    if (!tb.denom) mach_timebase_info(&tb);
    return (int64_t)(mach_absolute_time() * tb.numer / tb.denom / 1000);
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
#endif
}
static int64_t cpu_us(const tgl_callaudio *a) { return a->o.clock_us ? a->o.clock_us(a->o.clock_ctx) : mono_us(); }
static uint64_t ntp_now(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (((uint64_t)tv.tv_sec + 2208988800ull) << 32) | (uint64_t)(((uint64_t)tv.tv_usec << 32) / 1000000);
}

/* ------------------------------------------------------------------ signalling */
static int send_msg(tgl_callaudio *a, const tgl_sig_msg *m)
{
    if (a->o.send_signal) return a->o.send_signal(a->o.signal_ctx, m);
    return a->mgr ? tgl_callmgr_send_message(a->mgr, m) : TGL_ERR_ARG;
}

static void fill_opus_pt(tgl_sig_pt *p, int id, int channels)
{
    memset(p, 0, sizeof *p);
    p->id = id; snprintf(p->name, sizeof p->name, "opus"); p->clockrate = CLOCK; p->channels = channels;
    p->nparam = 2;
    snprintf(p->param[0].key, sizeof p->param[0].key, "minptime"); snprintf(p->param[0].value, sizeof p->param[0].value, "10");
    snprintf(p->param[1].key, sizeof p->param[1].key, "useinbandfec"); snprintf(p->param[1].value, sizeof p->param[1].value, "1");
}

static void send_offer(tgl_callaudio *a, int64_t now)
{
    tgl_sig_msg m;
    tgl_sig_content c;
    if (!a->offer_pending) {
        uint32_t id = 0;
        while (id == 0) if (tgl_random(&id, sizeof id) != TGL_OK) { id = 1; break; }
        a->offer_id = id; a->offer_pending = 1; a->offer_tries = 0;
    }
    memset(&c, 0, sizeof c);
    c.ssrc = a->ssrc; c.npt = 1;
    fill_opus_pt(&c.pt[0], OPUS_PT, 2);        /* libwebrtc announces opus/48000/2 even for mono audio */
    tgl_sig_init(&m, TGL_SIG_NEGOTIATE);
    m.exchange_id = a->offer_id;
    if (tgl_sig_contents_build(&c, 1, &m.contents) == TGL_OK) (void)send_msg(a, &m);
    tgl_sig_free(&m);
    a->offer_sent = 1; a->offer_at = now; a->offer_tries++;
}

static const tgl_sig_pt *find_opus(const tgl_sig_content *c)
{
    int i;
    for (i = 0; i < c->npt; i++)
        if (strcasecmp(c->pt[i].name, "opus") == 0 && c->pt[i].clockrate == CLOCK) return &c->pt[i];
    return NULL;
}

static void handle_negotiate(tgl_callaudio *a, const tgl_sig_msg *m)
{
    tgl_sig_content c[TGL_SIG_MAX_CONTENTS];
    int n = 0, i;
    if (!m->contents || tgl_sig_contents_parse(m->contents, c, TGL_SIG_MAX_CONTENTS, &n) != TGL_OK) n = 0;
    if (a->offer_pending && m->exchange_id == a->offer_id) {              /* the answer to OUR offer */
        const tgl_sig_pt *pt = NULL;
        a->offer_pending = 0;
        for (i = 0; i < n && !pt; i++) if (!c[i].video && c[i].ssrc == a->ssrc) pt = find_opus(&c[i]);
        if (pt && pt->id >= 0 && pt->id < 128) a->tx_pt = pt->id; else a->neg_failed = 1;
        return;
    }
    /* an offer of the peer (or an old answer we no longer wait for: answering it is harmless) */
    if (a->offer_pending && a->outgoing) return;                          /* tgcalls: the caller wins a race, the peer answers our offer */
    if (a->offer_pending) a->offer_pending = 0;                           /* the callee gives way and offers again below */
    {
        tgl_sig_msg ans;
        tgl_sig_content out;
        const tgl_sig_pt *pt = NULL;
        int ci = -1, k;
        for (i = 0; i < n && !pt; i++) if (!c[i].video && c[i].ssrc != a->ssrc && c[i].ssrc != 0 && (pt = find_opus(&c[i])) != NULL) ci = i;
        if (pt && pt->id >= 0 && pt->id < 128) {
            if (!a->have_rx || a->rx_ssrc != c[ci].ssrc) { tgl_rtcp_rx_start(&a->rx, c[ci].ssrc); tgl_jb_reset(a->jb); }
            a->have_rx = 1; a->rx_ssrc = c[ci].ssrc; a->rx_pt = pt->id;
            memset(&out, 0, sizeof out);
            out.ssrc = c[ci].ssrc; out.npt = 1;
            out.pt[0].id = pt->id; snprintf(out.pt[0].name, sizeof out.pt[0].name, "%s", pt->name);
            out.pt[0].clockrate = pt->clockrate; out.pt[0].channels = pt->channels;
            for (k = 0; k < pt->nparam; k++)                              /* only the parameters we honour, with the peer's value */
                if (out.pt[0].nparam < 6 && (strcmp(pt->param[k].key, "minptime") == 0 || strcmp(pt->param[k].key, "useinbandfec") == 0))
                    out.pt[0].param[out.pt[0].nparam++] = pt->param[k];
        }
        tgl_sig_init(&ans, TGL_SIG_NEGOTIATE);
        ans.exchange_id = m->exchange_id;
        if (tgl_sig_contents_build(&out, pt ? 1 : 0, &ans.contents) == TGL_OK) (void)send_msg(a, &ans);
        tgl_sig_free(&ans);
    }
    if (!a->offer_sent) send_offer(a, a->now);
}

static void cb_message(void *ctx, const tgl_sig_msg *m)
{
    tgl_callaudio *a = (tgl_callaudio *)ctx;
    if (!a->started) return;
    if (m->type == TGL_SIG_NEGOTIATE) handle_negotiate(a, m);
    else if (m->type == TGL_SIG_MEDIA_STATE) a->peer_muted = m->muted;
}

/* ------------------------------------------------------------------ diagnostics */
enum { GAP_NONE = 0, GAP_STALL = 1, GAP_AUTH = 2, GAP_SWITCH = 3, GAP_SILENT = 4, GAP_PEER = 5, GAP_NOSEND = 6, GAP_NOCAPTURE = 7 };

static void gap_event(tgl_callaudio *a, int ms, int cause, int dir)
{
    a->dg.gaps++;
    if (ms > a->dg.gap_max_ms) a->dg.gap_max_ms = ms;
    a->dg.last_gap_ms = ms; a->dg.last_gap_cause = cause; a->dg.last_gap_dir = dir;
}

/* A packet arrived after a pause of more than a second: guess why from what the counters did meanwhile. */
static void note_rx(tgl_callaudio *a)
{
    tgl_callnet_stats ns;
    tgl_ice_stats is;
    int64_t gap = a->last_rx_ms ? a->now - a->last_rx_ms : 0;
    tgl_callnet_stats_get(a->net, &ns);
    tgl_callnet_ice_stats(a->net, &is);
    if (gap > 1000 && !a->peer_muted) {
        int cause = a->stall_win > 500 ? GAP_STALL : (ns.drop_auth + ns.drop_replay > a->snap.auth + a->snap.replay) ? GAP_AUTH :
                    is.pair_switches != a->snap.sw ? GAP_SWITCH : is.answers == a->snap.stun ? GAP_SILENT : GAP_PEER;
        gap_event(a, (int)gap, cause, 0);
    }
    a->snap.sw = is.pair_switches; a->snap.auth = ns.drop_auth; a->snap.replay = ns.drop_replay; a->snap.stun = is.answers;
    a->stall_win = 0;
}

/* Once a second: rates, and a refresh of the counters other layers keep. */
static void diag_work(tgl_callaudio *a, int64_t now)
{
    tgl_callnet_stats ns;
    tgl_ice_stats is;
    tgl_jb_stats js;
    if (now < a->diag_at) return;
    a->diag_at = now + 1000;
    a->dg.seconds++;
    a->dg.pkts_in_s = a->st.packets_in - a->prev_in; a->prev_in = a->st.packets_in;
    a->dg.pkts_out_s = a->pkts_out - a->prev_out; a->prev_out = a->pkts_out;
    tgl_callnet_stats_get(a->net, &ns); tgl_callnet_ice_stats(a->net, &is); tgl_jb_stats_get(a->jb, &js);
    a->dg.pair_switches = is.pair_switches; a->dg.consent_sent = is.consent_sent; a->dg.consent_fail = is.consent_fail;
    a->dg.turn_refresh = is.turn_refresh; a->dg.perm_refresh = is.perm_refresh;
    a->dg.srtp_auth = ns.drop_auth; a->dg.srtp_replay = ns.drop_replay;
    a->dg.jb_underruns = js.underruns; a->dg.play_underruns = __atomic_load_n(&a->play_underruns, __ATOMIC_RELAXED);
    a->dg.stun_in = ns.stun_in; a->dg.ice_answers = is.answers; a->dg.dtls_in = ns.dtls_in; a->dg.rtp_in = ns.rtp_in;
    a->dg.net_state = tgl_callnet_state(a->net); a->dg.negotiated = a->tx_pt >= 0 && a->have_rx;
    a->dg.gov_level = (unsigned)a->level;
    if ((unsigned)a->level > a->dg.gov_level_max) a->dg.gov_level_max = (unsigned)a->level;
    if (a->have_rx && !a->peer_muted && a->last_rx_ms && now - a->last_rx_ms > 1000 && now - a->last_rx_ms > a->dg.open_gap_ms) a->dg.open_gap_ms = (int)(now - a->last_rx_ms);
    if (a->last_rx_ms && now - a->last_rx_ms <= 1000) a->dg.open_gap_ms = 0;
}

/* ------------------------------------------------------------------ receive */
static void cb_rtp(void *ctx, const tgl_rtp_packet *p)
{
    tgl_callaudio *a = (tgl_callaudio *)ctx;
    int ns;
    if (!a->started || !a->have_rx || p->ssrc != a->rx_ssrc || p->pt != a->rx_pt || p->payload_n == 0 || p->payload_n > TGL_JB_MAX_PAYLOAD) { a->st.ignored_in++; return; }
    ns = opus_packet_get_nb_samples(p->payload, (opus_int32)p->payload_n, CLOCK);
    if (ns <= 0 || ns > MAX_FRAME) { a->st.ignored_in++; return; }
    tgl_rtcp_rx_packet(&a->rx, p->seq, p->ts, a->now);
    note_rx(a);
    a->last_rx_ms = a->now;
    a->st.packets_in++;
    (void)tgl_jb_put(a->jb, p->seq, p->ts, p->payload, p->payload_n, (uint32_t)ns, a->now);
}

static void cb_rtcp(void *ctx, const uint8_t *pkt, size_t n)
{
    tgl_callaudio *a = (tgl_callaudio *)ctx;
    tgl_rtcp_info in;
    if (!a->started || tgl_rtcp_parse(pkt, n, a->ssrc, &in) != TGL_OK) return;
    if (in.have_sr && a->have_rx && in.sr_ssrc == a->rx_ssrc) { a->rx.lsr = in.sr_mid32; a->rx.lsr_at_ms = a->now; }
    if (in.have_report) {
        int rtt = tgl_rtcp_rtt_ms(tgl_ntp_mid32(ntp_now()), in.lsr, in.dlsr);
        if (rtt >= 0) a->rtt_ms = rtt;
        a->peer_loss = (int)(in.fraction_lost * 100 / 256);
    }
}

static void cb_state(void *ctx, int st) { (void)ctx; (void)st; }
static int net_signal(void *ctx, const tgl_sig_msg *m) { tgl_callaudio *a = (tgl_callaudio *)ctx; return a->o.send_signal(a->o.signal_ctx, m); }

/* ------------------------------------------------------------------ codec */
static void apply_level(tgl_callaudio *a)
{
    static const int cx[LEVELS] = { 2, 1, 0, 0, 0 };
    int bitrate = a->o.bitrate, cplx = cx[a->level];
    if (!a->enc) return;
    if (a->level >= 3) bitrate = bitrate > 16000 ? 16000 : bitrate;
    if (a->level >= 4) bitrate = 12000;
    opus_encoder_ctl(a->enc, OPUS_SET_COMPLEXITY(cplx));
    opus_encoder_ctl(a->enc, OPUS_SET_BITRATE(bitrate));
    opus_encoder_ctl(a->enc, OPUS_SET_MAX_BANDWIDTH(a->level >= 4 ? OPUS_BANDWIDTH_NARROWBAND : OPUS_BANDWIDTH_WIDEBAND));
    a->st.complexity = cplx; a->st.bitrate = bitrate;
}

static int codec_open(tgl_callaudio *a)
{
    int err = 0;
    a->enc = opus_encoder_create(a->rate, 1, OPUS_APPLICATION_VOIP, &err);
    if (!a->enc || err != OPUS_OK) { a->enc = NULL; return TGL_ERR_MEM; }
    a->dec = opus_decoder_create(a->rate, 1, &err);
    if (!a->dec || err != OPUS_OK) { opus_encoder_destroy(a->enc); a->enc = NULL; a->dec = NULL; return TGL_ERR_MEM; }
    opus_encoder_ctl(a->enc, OPUS_SET_VBR(1));
    opus_encoder_ctl(a->enc, OPUS_SET_VBR_CONSTRAINT(1));
    opus_encoder_ctl(a->enc, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
    opus_encoder_ctl(a->enc, OPUS_SET_INBAND_FEC(1));
    opus_encoder_ctl(a->enc, OPUS_SET_PACKET_LOSS_PERC(5));
    opus_encoder_ctl(a->enc, OPUS_SET_DTX(0));              /* 7.0.0 negotiates no "usedtx": a peer is not told to expect pauses */
    opus_encoder_ctl(a->enc, OPUS_SET_LSB_DEPTH(16));
    a->loss_set = 5;
    apply_level(a);
    return TGL_OK;
}

static void codec_close(tgl_callaudio *a)
{
    if (a->enc) opus_encoder_destroy(a->enc);
    if (a->dec) opus_decoder_destroy(a->dec);
    a->enc = NULL; a->dec = NULL;
}

static int ewma(int old, int x) { return old + (x - old) / 16; }

/* ------------------------------------------------------------------ the two pumps */
static void send_work(tgl_callaudio *a, int64_t now)
{
    uint32_t avail = tgl_ring_avail(&a->cap), frame = (uint32_t)a->frame;
    int n = 0, can = a->tx_pt >= 0 && !a->neg_failed && tgl_callnet_state(a->net) != TGL_NET_FAILED;
    if (!can) {                                              /* not ready: keep only the freshest frame so no latency builds up */
        if (avail > frame) tgl_ring_skip(&a->cap, avail - frame);
        return;
    }
    if (avail > frame * 8) {                                 /* the client thread stalled: keep 60 ms, drop the rest */
        tgl_ring_skip(&a->cap, avail - frame * 3);
        a->st.cap_overruns++;
        avail = tgl_ring_avail(&a->cap);
    }
    while (avail >= frame && n < MAX_CATCHUP) {
        uint8_t pkt[1275];
        int len;
        int64_t t0;
        tgl_ring_read(&a->cap, a->pcm, frame);
        avail -= frame; n++;
        if (a->muted) { a->ts += 960; a->marker = 1; a->last_tx_ms = 0; continue; }
        t0 = cpu_us(a);
        len = opus_encode(a->enc, a->pcm, (int)frame, pkt, sizeof pkt);
        a->enc_us = ewma(a->enc_us, (int)(cpu_us(a) - t0));
        a->st.enc_us = a->enc_us;
        if (len > 0 && tgl_callnet_send_rtp(a->net, pkt, (size_t)len, (uint8_t)a->tx_pt, a->ts, a->marker, NULL, 0, now) == TGL_OK) {
            if (a->last_tx_ms && now - a->last_tx_ms > 1000) gap_event(a, (int)(now - a->last_tx_ms), a->stall_win > 500 ? GAP_STALL : GAP_NOSEND, 1);
            a->last_tx_ms = now;
            a->marker = 0; a->pkts_out++; a->tx.packets++; a->tx.octets += (uint32_t)len; a->tx.rtp_ts = a->ts;
        }
        a->ts += 960;
    }
}

static void write_play(tgl_callaudio *a, const int16_t *pcm, int n) { if (n > 0) (void)tgl_ring_write(&a->play, pcm, (uint32_t)n); }

static void play_work(tgl_callaudio *a, int64_t now)
{
    uint32_t goal = (uint32_t)(a->rate / 1000 * a->o.goal_ms);
    int guard;
    for (guard = 0; guard < 8 && tgl_ring_avail(&a->play) < goal; guard++) {
        tgl_jb_out o;
        int n = 0, fs, k;
        int64_t t0;
        if (tgl_jb_get(a->jb, now, &o) != 0 || o.kind == TGL_JB_EMPTY) break;
        fs = (int)((uint64_t)o.samples * (uint32_t)a->rate / CLOCK);
        if (fs > a->rate * 120 / 1000) fs = a->rate * 120 / 1000;
        fs = fs / (a->rate / 400) * (a->rate / 400);           /* whole 2.5 ms units, as Opus wants */
        if (fs <= 0) continue;
        t0 = cpu_us(a);
        switch (o.kind) {
        case TGL_JB_PACKET: n = opus_decode(a->dec, o.data, (opus_int32)o.len, a->pcm, MAX_FRAME, 0); break;
        case TGL_JB_LOST_FEC: n = opus_decode(a->dec, o.data, (opus_int32)o.len, a->pcm, fs, 1); break;
        case TGL_JB_LOST_PLC: n = opus_decode(a->dec, NULL, 0, a->pcm, fs, 0); break;
        case TGL_JB_GAP:
            if (fs > a->rate / 2) fs = a->rate / 2;
            for (k = 0; k < fs; k++) a->pcm[k] = 0;
            n = fs;
            break;
        default: break;
        }
        if (o.kind != TGL_JB_GAP) { a->dec_us = ewma(a->dec_us, (int)(cpu_us(a) - t0)); a->st.dec_us = a->dec_us; }
        if (n > 0) write_play(a, a->pcm, n);
        else if (n < 0 && o.kind == TGL_JB_PACKET) { a->st.ignored_in++; }     /* a packet the decoder refuses */
    }
}

static void rtcp_work(tgl_callaudio *a, int64_t now)
{
    uint8_t buf[64];
    size_t n;
    if (now < a->next_rtcp) return;
    a->next_rtcp = now + 1000;
    n = tgl_rtcp_build(buf, sizeof buf, a->ssrc, &a->tx, a->have_rx ? &a->rx : NULL, now, ntp_now());
    if (n) (void)tgl_callnet_send_rtcp(a->net, buf, n, now);
    /* tell the encoder how much loss to expect (FEC strength), in steps */
    if (a->enc && a->peer_loss != a->loss_set) {
        int want = a->peer_loss < 3 ? 3 : a->peer_loss > 25 ? 25 : a->peer_loss;
        if (want - a->loss_set >= 3 || a->loss_set - want >= 3) { opus_encoder_ctl(a->enc, OPUS_SET_PACKET_LOSS_PERC(want)); a->loss_set = want; a->st.loss_pct_encoder = want; }
    }
}

/* One second of quality accounting; marks the call weak when a sixth of the audio was lost or concealed, or nothing arrives. */
static void quality_work(tgl_callaudio *a, int64_t now)
{
    tgl_jb_stats js;
    unsigned recv, lost, dr, dl;
    if (now < a->bucket_at) return;
    a->bucket_at = now + 1000;
    tgl_jb_stats_get(a->jb, &js);
    recv = js.received; lost = js.lost + js.plc;
    dr = recv - a->b_recv; dl = lost - a->b_lost;
    a->b_recv = recv; a->b_lost = lost;
    if (a->peer_muted) return;
    /* weak needs two bad seconds in a row (or 4 s of silence): one lost burst is not worth a word on the screen */
    if (dr + dl > 0 && dl * 100 > (dr + dl) * 15) a->bad_secs++; else a->bad_secs = 0;
    if (a->bad_secs >= 2 || (a->last_rx_ms && now - a->last_rx_ms > 4000)) a->weak_until = now + 3000;
}

static void governor_work(tgl_callaudio *a, int64_t now)
{
    int load;
    if (now < a->gov_at) return;
    a->gov_at = now + 2000;
    load = (a->enc_us + a->dec_us) / 20;                      /* permille of the 20 ms frame */
    a->st.load_permille = load;
    if (load > 350 && a->level < LEVELS - 1) { a->level++; apply_level(a); a->enc_us = a->enc_us * 3 / 4; }
    a->st.level = a->level;
}

/* ------------------------------------------------------------------ audio thread */
void tgl_callaudio_capture(tgl_callaudio *a, const int16_t *pcm, int n)
{
    if (!a || n <= 0 || !__atomic_load_n(&a->active, __ATOMIC_ACQUIRE)) return;
    (void)tgl_ring_write(&a->cap, pcm, (uint32_t)n);
}

void tgl_callaudio_render(tgl_callaudio *a, int16_t *pcm, int n)
{
    uint32_t got;
    if (n <= 0) return;
    if (!a || !__atomic_load_n(&a->active, __ATOMIC_ACQUIRE)) { memset(pcm, 0, (size_t)n * sizeof(int16_t)); return; }
    if (__atomic_exchange_n(&a->flush_play, 0, __ATOMIC_ACQ_REL)) tgl_ring_skip(&a->play, tgl_ring_avail(&a->play));
    got = tgl_ring_read(&a->play, pcm, (uint32_t)n);
    if (got < (uint32_t)n) {
        memset(pcm + got, 0, ((size_t)n - got) * sizeof(int16_t));
        __atomic_fetch_add(&a->play_underruns, 1, __ATOMIC_RELAXED);
    }
}

/* ------------------------------------------------------------------ media plug point */
static void *pump_main(void *arg);

static int ca_start_l(void *ctx, tgl_callmgr *m, const tgl_callmedia_params *p, int64_t now)
{
    tgl_callaudio *a = (tgl_callaudio *)ctx;
    int rc;
    if (a->started) return TGL_ERR_ARG;
    if (p->video) return TGL_ERR_PROTO;                       /* audio only */
    a->now = now; a->mgr = m; a->outgoing = p->outgoing;
    rc = codec_open(a);
    if (rc != TGL_OK) return rc;
    a->ssrc = 0;
    while (a->ssrc == 0) if (tgl_random(&a->ssrc, sizeof a->ssrc) != TGL_OK) { a->ssrc = 0x4c470001u; break; }
    if (tgl_random(&a->ts, sizeof a->ts) != TGL_OK) a->ts = 0;
    a->started = 1;
    a->offer_pending = a->offer_sent = a->neg_failed = 0; a->tx_pt = -1; a->have_rx = 0;
    a->peer_muted = 0; a->marker = 1; a->pkts_out = 0; memset(&a->tx, 0, sizeof a->tx);
    tgl_rtcp_rx_init(&a->rx, CLOCK); tgl_jb_reset(a->jb);
    a->rtt_ms = -1; a->peer_loss = 0; a->next_rtcp = now + 1500; a->bucket_at = now + 1000; a->gov_at = now + 3000; a->weak_until = 0; a->last_rx_ms = 0;
    a->b_recv = a->b_lost = 0; a->bad_secs = 0; a->level = 0; a->enc_us = a->dec_us = 0;
    apply_level(a);
    memset(&a->st, 0, sizeof a->st);
    a->st.rtt_ms = -1; a->st.complexity = 2; a->st.bitrate = a->o.bitrate; a->st.loss_pct_encoder = 5;
    a->flush_play = 1; tgl_ring_skip(&a->cap, tgl_ring_avail(&a->cap));
    __atomic_store_n(&a->active, 1, __ATOMIC_RELEASE);
    tgl_callnet_set_ssrc(a->net, a->ssrc);
    rc = a->netm.start(a->netm.ctx, m, p, now);
    if (rc != TGL_OK) { __atomic_store_n(&a->active, 0, __ATOMIC_RELEASE); a->started = 0; codec_close(a); return rc; }
    if (a->outgoing) send_offer(a, now);                      /* tgcalls: the caller offers first, the callee after it has answered */
    memset(&a->dg, 0, sizeof a->dg); a->diag_at = now + 1000; a->prev_in = a->prev_out = 0; a->pump_last = a->main_last = 0; a->last_tx_ms = 0;
    a->stall_win = 0; a->pump_rc = TGL_CALLMEDIA_CONNECTING; memset(&a->snap, 0, sizeof a->snap);
    if (a->o.media_thread) {
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setstacksize(&at, 256 * 1024);
        a->th_stop = 0;
        if (pthread_create(&a->th, &at, pump_main, a) == 0) a->th_run = 1;      /* without it the client thread keeps doing the work */
        pthread_attr_destroy(&at);
    }
    return TGL_OK;
}

static int ca_start(void *ctx, tgl_callmgr *m, const tgl_callmedia_params *p, int64_t now)
{
    tgl_callaudio *a = (tgl_callaudio *)ctx;
    int rc;
    pthread_mutex_lock(&a->mu);
    rc = ca_start_l(ctx, m, p, now);
    pthread_mutex_unlock(&a->mu);
    return rc;
}

static void ca_on_signal(void *ctx, tgl_callmgr *m, const tgl_sig_msg *msg, const uint8_t *raw, size_t n)
{
    tgl_callaudio *a = (tgl_callaudio *)ctx;
    pthread_mutex_lock(&a->mu);
    if (a->started && m) a->mgr = m;
    a->netm.on_signal(a->netm.ctx, m, msg, raw, n);
    pthread_mutex_unlock(&a->mu);
}

/* The media work of one step, with mu held. rc is what the network layer said. */
static void media_work(tgl_callaudio *a, int64_t now)
{
    int st = tgl_callnet_state(a->net);
    send_work(a, now);
    play_work(a, now);
    if (st == TGL_NET_CONNECTED || st == TGL_NET_RECONNECTING) { rtcp_work(a, now); quality_work(a, now); }
    governor_work(a, now);
    diag_work(a, now);
}

static void *pump_main(void *arg)
{
    tgl_callaudio *a = (tgl_callaudio *)arg;
    for (;;) {
        int64_t now;
        pthread_mutex_lock(&a->mu);
        now = mono_us() / 1000;                              /* after the lock: a wait for the client thread shows up as a stall */
        if (a->th_stop || !a->started) { pthread_mutex_unlock(&a->mu); break; }
        if (a->pump_last) {
            int dt = (int)(now - a->pump_last);
            if (dt > a->dg.pump_stall_max_ms) a->dg.pump_stall_max_ms = dt;
            if (dt > a->stall_win) a->stall_win = dt;
        }
        a->pump_last = now;
        a->now = now;
        a->pump_rc = tgl_callnet_pump(a->net, now);
        if (a->pump_rc != TGL_CALLMEDIA_FAILED) media_work(a, now);
        pthread_mutex_unlock(&a->mu);
        usleep(5000);
    }
    return NULL;
}

static int ca_tick(void *ctx, tgl_callmgr *m, int64_t now)
{
    tgl_callaudio *a = (tgl_callaudio *)ctx;
    int rc;
    pthread_mutex_lock(&a->mu);
    if (!a->started) { pthread_mutex_unlock(&a->mu); return TGL_CALLMEDIA_FAILED; }
    if (a->main_last) {
        int dt = (int)(now - a->main_last);
        if (dt > a->dg.main_stall_max_ms) a->dg.main_stall_max_ms = dt;
    }
    a->main_last = now;
    if (a->th_run) {                                         /* the media thread does the I/O and the codec; here only what needs the call manager */
        rc = a->pump_rc;
        tgl_callnet_flush_signals(a->net);
        if (rc != TGL_CALLMEDIA_FAILED && a->offer_pending && now - a->offer_at >= OFFER_RETRY_MS && a->offer_tries < 4) send_offer(a, now);
        pthread_mutex_unlock(&a->mu);
        return rc;
    }
    a->now = now;
    rc = a->netm.tick(a->netm.ctx, m, now);
    if (rc != TGL_CALLMEDIA_FAILED) {
        if (a->offer_pending && now - a->offer_at >= OFFER_RETRY_MS && a->offer_tries < 4) send_offer(a, now);   /* V1 signalling has no resend layer */
        media_work(a, now);
    }
    pthread_mutex_unlock(&a->mu);
    return rc;
}

static void ca_set_muted(void *ctx, int muted)
{
    tgl_callaudio *a = (tgl_callaudio *)ctx;
    pthread_mutex_lock(&a->mu);
    a->muted = muted ? 1 : 0;
    pthread_mutex_unlock(&a->mu);
}

static int ca_net_state(void *ctx)
{
    tgl_callaudio *a = (tgl_callaudio *)ctx;
    int st, r;
    pthread_mutex_lock(&a->mu);
    st = tgl_callnet_state(a->net);
    r = st == TGL_NET_CONNECTED && a->now < a->weak_until ? TGL_NET_WEAK : st;
    pthread_mutex_unlock(&a->mu);
    return r;
}

static void ca_stop(void *ctx)
{
    tgl_callaudio *a = (tgl_callaudio *)ctx;
    pthread_mutex_lock(&a->mu);
    if (!a->started) { pthread_mutex_unlock(&a->mu); return; }
    if (a->th_run) {                                         /* let the media thread go first; it needs mu to notice */
        a->th_stop = 1;
        pthread_mutex_unlock(&a->mu);
        pthread_join(a->th, NULL);
        pthread_mutex_lock(&a->mu);
        a->th_run = 0; a->th_stop = 0;
    }
    __atomic_store_n(&a->active, 0, __ATOMIC_RELEASE);
    a->started = 0;
    a->netm.stop(a->netm.ctx);
    codec_close(a);
    a->flush_play = 1;
    a->have_rx = 0; a->tx_pt = -1; a->mgr = NULL; a->muted = 0;
    pthread_mutex_unlock(&a->mu);
}

/* ------------------------------------------------------------------ API */
tgl_callaudio *tgl_callaudio_new(const tgl_callaudio_opts *opts)
{
    tgl_callaudio *a;
    tgl_callnet_cb cb;
    tgl_jb_cfg jc;
    tgl_callaudio_opts o;
    memset(&o, 0, sizeof o);
    if (opts) o = *opts;
    if (o.rate == 0) o.rate = 16000;
    if (o.rate != 8000 && o.rate != 12000 && o.rate != 16000 && o.rate != 24000 && o.rate != 48000) return NULL;
    if (o.bitrate <= 0) o.bitrate = 20000;
    if (o.bitrate < 6000 || o.bitrate > 64000) return NULL;
    if (o.goal_ms <= 0) o.goal_ms = 50;
    a = (tgl_callaudio *)calloc(1, sizeof *a);
    if (!a) return NULL;
    pthread_mutex_init(&a->mu, NULL);
    a->o = o; a->rate = o.rate; a->frame = o.rate / 50; a->tx_pt = -1; a->rtt_ms = -1;
    memset(&jc, 0, sizeof jc);
    a->jb = tgl_jb_new(&jc, CLOCK);
    memset(&cb, 0, sizeof cb);
    cb.ctx = a; cb.on_rtp = cb_rtp; cb.on_rtcp = cb_rtcp; cb.on_state = cb_state; cb.on_message = cb_message;
    cb.send_signal = o.send_signal ? net_signal : NULL;
    a->net = tgl_callnet_new(&cb, &o.net);
    if (!a->jb || !a->net || tgl_ring_init(&a->cap, 16384) != 0 || tgl_ring_init(&a->play, 32768) != 0) { tgl_callaudio_free(a); return NULL; }
    tgl_callnet_media(a->net, &a->netm);
    tgl_rtcp_rx_init(&a->rx, CLOCK);
    return a;
}

void tgl_callaudio_free(tgl_callaudio *a)
{
    if (!a) return;
    if (a->started) ca_stop(a);
    if (a->net) tgl_callnet_free(a->net);
    tgl_jb_free(a->jb);
    tgl_ring_free(&a->cap); tgl_ring_free(&a->play);
    pthread_mutex_destroy(&a->mu);
    tgl_wipe(a, sizeof *a);
    free(a);
}

void tgl_callaudio_media(tgl_callaudio *a, tgl_callmedia *out)
{
    memset(out, 0, sizeof *out);
    out->ctx = a; out->start = ca_start; out->on_signal = ca_on_signal; out->tick = ca_tick;
    out->set_muted = ca_set_muted; out->stop = ca_stop; out->net_state = ca_net_state;
}

tgl_callnet *tgl_callaudio_net(tgl_callaudio *a) { return a->net; }
int tgl_callaudio_rate(const tgl_callaudio *a) { return a->rate; }

void tgl_callaudio_stats_get(tgl_callaudio *a, tgl_callaudio_stats *out)
{
    pthread_mutex_lock(&a->mu);
    *out = a->st;
    out->active = a->started;
    out->negotiated = a->started && a->tx_pt >= 0 && a->have_rx;
    out->packets_out = a->pkts_out;
    out->play_underruns = __atomic_load_n(&a->play_underruns, __ATOMIC_RELAXED);
    out->level = a->level; out->rtt_ms = a->rtt_ms; out->peer_loss_pct = a->peer_loss;
    out->weak = a->now < a->weak_until; out->peer_muted = a->peer_muted;
    if (a->jb) tgl_jb_stats_get(a->jb, &out->jb);
    pthread_mutex_unlock(&a->mu);
}

void tgl_callaudio_diag_get(tgl_callaudio *a, tgl_callaudio_diag *out)
{
    pthread_mutex_lock(&a->mu);
    *out = a->dg;
    pthread_mutex_unlock(&a->mu);
}
