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
#define VP8_PT 100                          /* the same for the picture and its retransmissions */
#define RTX_PT 101
#define H264_PT 102                         /* offered only with a hardware codec */
#define H264_RTX_PT 103
#define CVO_ID 13                           /* the extension number tgcalls gives video-orientation */
#define CVO_URI "urn:3gpp:video-orientation"
#define MAX_FRAME 5760                      /* 120 ms at 48 kHz */
#define MAX_CATCHUP 12                      /* frames encoded per tick after a stall */
#define OFFER_RETRY_MS 4000
#define QUIET_MS 5000                       /* connected, answered, and not one packet of the peer: our answer may be lost */
#define REOFFER_MS 3000
#define OFFER_AGAIN_MS 8000                 /* our voice still not agreed after all the repeats: a new offer */
#define UNAGREED_MS 3000                    /* path up this long and negotiation unfinished: the screen must not say all is well */
#define SILENT_MS 6000                      /* agreed, and nothing heard yet */
#define ANSWER_AGAIN_MAX 3                  /* the same offer is answered at most this often (breaks any loop) */
#define THREAD_TRIAL_MS 4000
#define MIC_VOICE_PEAK 2000                 /* -24 dBFS: speech near the microphone passes it, a silent room does not */
#define LEVELS 5
#define CALM_WINDOWS 5                /* light governor windows (2 s each) before the voice gets its quality back; doubled at each relapse */
#define CALM_MAX 40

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
    int mic_sec;                            /* atomic: loudest microphone sample of this second */
    int mic_peak, out_peak;                 /* atomics: who could not be heard, and where the sound stopped */
    /* codec */
    OpusEncoder *enc; OpusDecoder *dec;
    int16_t pcm[MAX_FRAME];
    /* negotiation */
    uint32_t ssrc, offer_id; int offer_pending, offer_sent, offer_tries; int64_t offer_at;
    int tx_pt, neg_failed;
    /* an offer of the peer that arrived while ours was unanswered (the caller only): kept until the answer tells whether it stands */
    char *held; uint32_t held_id, held_seq;
    /* A 7.0.0 peer never repeats anything, so our last answer is kept: it can be sent again when the peer seems not to have it. */
    char *ans; uint32_t ans_id; int ans_times, resends; int64_t ans_at, up_at, reoffer_at;
    int64_t start_ms;
    int have_rx, rx_pt; uint32_t rx_ssrc;
    int peer_muted, muted;
    /* video: the camera wish of the user, our two streams, and what is being negotiated */
    int want_video, offer_dirty, offer_video, offer_h264;
    uint32_t vssrc, vrtx;
    unsigned prev_underruns, prev_overruns; int64_t trouble_at; int trouble;
    /* send */
    uint32_t ts; int marker; unsigned pkts_out; tgl_rtcp_tx tx;
    /* receive */
    tgl_jb *jb; tgl_rtcp_rx rx; int64_t last_rx_ms;
    tgl_video *vid;                         /* NULL: voice only build */
    /* rtcp and quality */
    int64_t next_rtcp; int rtt_ms, peer_loss; int loss_set;
    int bad_secs; int64_t bucket_at; unsigned b_recv, b_lost; int64_t weak_until;
    /* evidence about the current path, for ICE (tgl_ice_media): everything restarts when the path changes */
    struct {
        unsigned switches; int64_t since, hint_at, in_at, rtcp_at, rtcp_gap, report_at, report_gap;
        unsigned rtcps, reports, in_expected, in_got;
        int peer_run, peer_sum, peer_now, in_run, in_sum, in_now;
    } pe;
    /* governor */
    int level, enc_us, dec_us; int64_t gov_at; int calm, calm_need;
    tgl_callaudio_stats st;
    /* the media thread (optional): everything that touches the engine runs under mu */
    pthread_mutex_t mu; pthread_t th; int th_run, th_stop, pump_rc;
    /* diagnostics: numbers only */
    tgl_callaudio_diag dg;
    int64_t pump_last, main_last, last_tx_ms, diag_at;
    int64_t ev_at, ev_over_at; int ev_path, ev_state, ev_level, ev_video; unsigned ev_over;
    int stall_win;                          /* longest pause of the pump since the last packet arrived */
    unsigned prev_in, prev_out;
    struct { unsigned sw, auth, replay, stun; } snap;    /* the counters when the last packet arrived */
};

/* ------------------------------------------------------------------ time */
static int64_t mono_us(void)
{
#ifdef __APPLE__
    static mach_timebase_info_data_t tb;
    uint64_t t;
    if (!tb.denom) mach_timebase_info(&tb);
    t = mach_absolute_time();              /* t * numer may not fit in 64 bits (numer can be 10^9): the same steps as tgl_client_now_ms, or the media thread lives in another time */
    return (int64_t)(((t / tb.denom) * tb.numer + (t % tb.denom) * tb.numer / tb.denom) / 1000u);
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
#endif
}
/* CPU time, not the wall clock: on one core the picture's threads and the screen interrupt the voice, and that is not its load. */
static int64_t cpu_us(const tgl_callaudio *a) { return a->o.clock_us ? a->o.clock_us(a->o.clock_ctx) : tgl_thread_cpu_us(); }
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

static void add_fb(tgl_sig_pt *p, const char *type, const char *subtype)
{
    if (p->nfb >= TGL_SIG_MAX_FB) return;
    snprintf(p->fb[p->nfb].type, sizeof p->fb[0].type, "%s", type);
    snprintf(p->fb[p->nfb].subtype, sizeof p->fb[0].subtype, "%s", subtype);
    p->nfb++;
}

static void add_param(tgl_sig_pt *p, const char *key, int value)
{
    if (p->nparam >= 6) return;
    snprintf(p->param[p->nparam].key, sizeof p->param[0].key, "%s", key);
    snprintf(p->param[p->nparam].value, sizeof p->param[0].value, "%d", value);
    p->nparam++;
}

static void fill_video_pt(tgl_sig_pt *p, int id, const char *name)
{
    memset(p, 0, sizeof *p);
    p->id = id; snprintf(p->name, sizeof p->name, "%s", name); p->clockrate = 90000;
}

static void add_video_fb(tgl_sig_pt *p)
{
    add_fb(p, "goog-remb", ""); add_fb(p, "ccm", "fir"); add_fb(p, "nack", ""); add_fb(p, "nack", "pli");
}

static void add_text_param(tgl_sig_pt *p, const char *key, const char *value)
{
    if (p->nparam >= 6) return;
    snprintf(p->param[p->nparam].key, sizeof p->param[0].key, "%s", key);
    snprintf(p->param[p->nparam].value, sizeof p->param[0].value, "%s", value);
    p->nparam++;
}

/* The H.264 level this phone says it decodes: 3.1 (720p), 3.0 for the oldest. */
static const char *level_hex(const tgl_callaudio *a) { return a->o.video_opts.device_class <= 0 ? "1e" : "1f"; }

/* profile: the four hex digits of profile and constraints. */
static void fill_h264_pt(tgl_sig_pt *p, int id, const char *profile, const char *level)
{
    char plid[8];
    fill_video_pt(p, id, "H264");
    snprintf(plid, sizeof plid, "%.4s%.2s", profile, level);
    add_text_param(p, "level-asymmetry-allowed", "1");
    add_text_param(p, "packetization-mode", "1");
    add_text_param(p, "profile-level-id", plid);
}

/* Our picture: with a hardware codec H.264 first, VP8 always, each with its retransmission stream. */
static void fill_video_offer(const tgl_callaudio *a, tgl_sig_content *c, int h264)
{
    tgl_sig_pt *p;
    memset(c, 0, sizeof *c);
    c->video = 1; c->ssrc = a->vssrc;
    if (h264) {
        p = &c->pt[c->npt++];
        fill_h264_pt(p, H264_PT, "42e0", level_hex(a)); add_video_fb(p);
        p = &c->pt[c->npt++];
        fill_video_pt(p, H264_RTX_PT, "rtx"); add_param(p, "apt", H264_PT);
    }
    p = &c->pt[c->npt++];
    fill_video_pt(p, VP8_PT, "VP8"); add_video_fb(p);
    p = &c->pt[c->npt++];
    fill_video_pt(p, RTX_PT, "rtx"); add_param(p, "apt", VP8_PT);
    c->next = 1; c->ext[0].id = CVO_ID; snprintf(c->ext[0].uri, sizeof c->ext[0].uri, "%s", CVO_URI);
    c->ngroup = 1; snprintf(c->group[0].semantics, sizeof c->group[0].semantics, "FID");
    c->group[0].n = 2; c->group[0].ssrc[0] = a->vssrc; c->group[0].ssrc[1] = a->vrtx;
}

static void send_offer(tgl_callaudio *a, int64_t now)
{
    tgl_sig_msg m;
    tgl_sig_content *c = (tgl_sig_content *)calloc(2, sizeof *c);
    int n = 1;
    if (!c) return;
    if (!a->offer_pending) {
        uint32_t id = 0;
        while (id == 0) if (tgl_random(&id, sizeof id) != TGL_OK) { id = 1; break; }
        a->offer_id = id; a->offer_pending = 1; a->offer_tries = 0; a->offer_dirty = 0;
        a->offer_video = a->vid && a->want_video;       /* a repeat says the same as the first time */
        a->offer_h264 = a->offer_video && tgl_video_hw_usable(a->vid, 0);
    }
    c[0].ssrc = a->ssrc; c[0].npt = 1;
    fill_opus_pt(&c[0].pt[0], OPUS_PT, 2);        /* libwebrtc announces opus/48000/2 even for mono audio */
    if (a->offer_video) fill_video_offer(a, &c[n++], a->offer_h264);
    tgl_sig_init(&m, TGL_SIG_NEGOTIATE);
    m.exchange_id = a->offer_id;
    if (tgl_sig_contents_build(c, n, &m.contents) == TGL_OK) (void)send_msg(a, &m);
    tgl_sig_free(&m);
    free(c);
    a->offer_sent = 1; a->offer_at = now; a->offer_tries++;
    a->dg.neg_offers_out++;
    if (!a->dg.neg_offer_sent_ms) a->dg.neg_offer_sent_ms = (unsigned)(now - a->start_ms);
}

static const tgl_sig_pt *find_opus(const tgl_sig_content *c)
{
    int i;
    for (i = 0; i < c->npt; i++)
        if (strcasecmp(c->pt[i].name, "opus") == 0 && c->pt[i].clockrate == CLOCK) return &c->pt[i];
    return NULL;
}

static const tgl_sig_pt *find_video_pt(const tgl_sig_content *c, const char *name, int apt)
{
    int i, k;
    for (i = 0; i < c->npt; i++) {
        const tgl_sig_pt *p = &c->pt[i];
        if (strcasecmp(p->name, name) != 0 || p->clockrate != 90000 || p->id < 0 || p->id > 127) continue;
        if (apt < 0) return p;
        for (k = 0; k < p->nparam; k++) if (strcmp(p->param[k].key, "apt") == 0 && atoi(p->param[k].value) == apt) return p;
    }
    return NULL;
}

static int has_fb(const tgl_sig_pt *p, const char *type, const char *subtype)
{
    int i;
    for (i = 0; i < p->nfb; i++) if (strcmp(p->fb[i].type, type) == 0 && strcmp(p->fb[i].subtype, subtype) == 0) return 1;
    return 0;
}

static int cvo_id_of(const tgl_sig_content *c)
{
    int i;
    for (i = 0; i < c->next; i++) if (strcmp(c->ext[i].uri, CVO_URI) == 0 && c->ext[i].id >= 1 && c->ext[i].id <= 14) return c->ext[i].id;
    return 0;
}

static const char *param_of(const tgl_sig_pt *p, const char *key)
{
    int k;
    for (k = 0; k < p->nparam; k++) if (strcmp(p->param[k].key, key) == 0) return p->param[k].value;
    return NULL;
}

/* The H.264 entry we can take: baseline (profile 0x42), one NAL unit or fragment per packet (mode 1). Constrained first. */
static const tgl_sig_pt *find_h264(const tgl_sig_content *c)
{
    const tgl_sig_pt *any = NULL;
    int i;
    for (i = 0; i < c->npt; i++) {
        const tgl_sig_pt *p = &c->pt[i];
        const char *mode = param_of(p, "packetization-mode"), *plid = param_of(p, "profile-level-id");
        if (strcasecmp(p->name, "H264") != 0 || p->clockrate != 90000 || p->id <= 0 || p->id > 127) continue;
        if (!mode || strcmp(mode, "1") != 0 || !plid || strlen(plid) != 6 || strncmp(plid, "42", 2) != 0) continue;
        if (strncasecmp(plid, "42e0", 4) == 0) return p;
        if (!any) any = p;
    }
    return any;
}

/* The answer to our offer: may we send a picture, and how. */
static void video_answer(tgl_callaudio *a, const tgl_sig_content *c, int n)
{
    int i;
    if (!a->vid) return;
    for (i = 0; i < n && a->offer_video; i++) {
        const tgl_sig_pt *vp8, *rtx, *h264, *use;
        tgl_video_tx_cfg t;
        if (!c[i].video || c[i].ssrc != a->vssrc) continue;
        vp8 = find_video_pt(&c[i], "VP8", -1);
        h264 = a->offer_h264 ? find_h264(&c[i]) : NULL;
        use = h264 ? h264 : vp8;
        if (!use) continue;
        memset(&t, 0, sizeof t);
        rtx = find_video_pt(&c[i], "rtx", use->id);
        t.ssrc = a->vssrc; t.rtx_ssrc = a->vrtx; t.pt = use->id; t.rtx_pt = rtx ? rtx->id : -1;
        t.cvo_id = cvo_id_of(&c[i]); t.nack = has_fb(use, "nack", "");
        if (h264) {
            t.h264 = 1;
            if (vp8) {                                   /* the way back if the hardware gives up */
                const tgl_sig_pt *back = find_video_pt(&c[i], "rtx", vp8->id);
                t.vp8_pt = vp8->id; t.vp8_rtx_pt = back ? back->id : 0;
            }
        }
        tgl_video_set_tx(a->vid, &t);
        return;
    }
    tgl_video_set_tx(a->vid, NULL);
}

/* One codec of our answer: the offered id, the feedback we act on, and the limits of this phone. */
static void answer_video_pt(tgl_sig_content *out, const tgl_sig_pt *offer, const tgl_sig_pt *out_pt, const tgl_sig_pt *rtx, int max_fr, int max_fs, int kbps)
{
    tgl_sig_pt *p = &out->pt[out->npt++];
    *p = *out_pt;
    if (has_fb(offer, "goog-remb", "")) add_fb(p, "goog-remb", "");
    if (has_fb(offer, "ccm", "fir")) add_fb(p, "ccm", "fir");
    if (has_fb(offer, "nack", "")) add_fb(p, "nack", "");
    if (has_fb(offer, "nack", "pli")) add_fb(p, "nack", "pli");
    if (max_fs) { add_param(p, "max-fr", max_fr); add_param(p, "max-fs", max_fs); }      /* VP8 only */
    add_param(p, "x-google-max-bitrate", kbps);
    add_param(p, "x-google-start-bitrate", kbps * 3 / 4);
    if (rtx) { p = &out->pt[out->npt++]; fill_video_pt(p, rtx->id, "rtx"); add_param(p, "apt", offer->id); }
}

/* The peer's offer of a picture: our answer for it (returns 1 when *out was filled), and the receiving side is set up. What we put
 * here configures the peer's SENDER, so this is where we hold it to what this phone can decode: REMB while the call runs, and the
 * x-google-* / max-fs / max-fr parameters for the start. ASSUMPTION (not verified on the wire): the official apps honour the
 * x-google-*-bitrate parameters of an answer; max-fs / max-fr may be ignored. With a hardware decoder H.264 is taken too (the
 * official apps then send it in preference to VP8); VP8 stays in the answer. */
static int video_offer(tgl_callaudio *a, const tgl_sig_content *c, int n, tgl_sig_content *out)
{
    static const struct { int kbps, max_fs, fps, hw_kbps; } lim[3] = { { 220, 300, 15, 400 }, { 350, 300, 15, 900 }, { 800, 1200, 20, 1500 } };
    int cls = a->o.video_opts.device_class < 0 ? 0 : a->o.video_opts.device_class > 2 ? 2 : a->o.video_opts.device_class, i, g;
    for (i = 0; a->vid && i < n; i++) {
        const tgl_sig_pt *vp8, *vrtx, *h264, *hrtx;
        tgl_video_rx_cfg r;
        uint32_t rtx_ssrc = 0;
        if (!c[i].video || c[i].ssrc == 0 || c[i].ssrc == a->vssrc || c[i].ssrc == a->ssrc) continue;
        vp8 = find_video_pt(&c[i], "VP8", -1);
        h264 = tgl_video_hw_usable(a->vid, 1) ? find_h264(&c[i]) : NULL;
        if (!vp8 && !h264) continue;
        vrtx = vp8 ? find_video_pt(&c[i], "rtx", vp8->id) : NULL;
        hrtx = h264 ? find_video_pt(&c[i], "rtx", h264->id) : NULL;
        for (g = 0; g < c[i].ngroup; g++)
            if (strcmp(c[i].group[g].semantics, "FID") == 0 && c[i].group[g].n >= 2 && c[i].group[g].ssrc[0] == c[i].ssrc) rtx_ssrc = c[i].group[g].ssrc[1];
        memset(&r, 0, sizeof r);
        r.ssrc = c[i].ssrc; r.pt = vp8 ? vp8->id : -1; r.rtx_pt = vrtx ? vrtx->id : -1; r.rtx_ssrc = vrtx || hrtx ? rtx_ssrc : 0;
        if (h264) { r.h264_pt = h264->id; r.h264_rtx_pt = hrtx ? hrtx->id : 0; }
        r.cvo_id = cvo_id_of(&c[i]); r.nack = has_fb(h264 ? h264 : vp8, "nack", ""); r.remb = has_fb(h264 ? h264 : vp8, "goog-remb", "");
        memset(out, 0, sizeof *out);
        out->video = 1; out->ssrc = c[i].ssrc; out->ngroup = c[i].ngroup; memcpy(out->group, c[i].group, sizeof out->group);
        if (h264) {
            tgl_sig_pt p;
            fill_h264_pt(&p, h264->id, param_of(h264, "profile-level-id"), level_hex(a));
            answer_video_pt(out, h264, &p, hrtx, 0, 0, lim[cls].hw_kbps);
        }
        if (vp8) {
            tgl_sig_pt p;
            fill_video_pt(&p, vp8->id, "VP8");
            answer_video_pt(out, vp8, &p, vrtx, lim[cls].fps, lim[cls].max_fs, lim[cls].kbps);
        }
        if (r.cvo_id) { out->next = 1; out->ext[0].id = r.cvo_id; snprintf(out->ext[0].uri, sizeof out->ext[0].uri, "%s", CVO_URI); }
        tgl_video_set_rx(a->vid, &r);
        return 1;
    }
    if (a->vid) tgl_video_set_rx(a->vid, NULL);
    return 0;
}

/* Answers an offer of the peer: its channels are the ones we hear and see. */
static void answer_offer(tgl_callaudio *a, uint32_t exchange_id, const tgl_sig_content *c, int n, tgl_sig_content *out)
{
    tgl_sig_msg ans;
    const tgl_sig_pt *pt = NULL;
    int ci = -1, i, k, no = 0;
    for (i = 0; i < n && !pt; i++) if (!c[i].video && c[i].ssrc != a->ssrc && c[i].ssrc != 0 && (pt = find_opus(&c[i])) != NULL) ci = i;
    if (pt && pt->id >= 0 && pt->id < 128) {
        if (!a->have_rx || a->rx_ssrc != c[ci].ssrc) { tgl_rtcp_rx_start(&a->rx, c[ci].ssrc); tgl_jb_reset(a->jb); }
        a->have_rx = 1; a->rx_ssrc = c[ci].ssrc; a->rx_pt = pt->id;
        out[0].ssrc = c[ci].ssrc; out[0].npt = 1;
        out[0].pt[0].id = pt->id; snprintf(out[0].pt[0].name, sizeof out[0].pt[0].name, "%s", pt->name);
        out[0].pt[0].clockrate = pt->clockrate; out[0].pt[0].channels = pt->channels;
        for (k = 0; k < pt->nparam; k++)                              /* only the parameters we honour, with the peer's value */
            if (out[0].pt[0].nparam < 6 && (strcmp(pt->param[k].key, "minptime") == 0 || strcmp(pt->param[k].key, "useinbandfec") == 0))
                out[0].pt[0].param[out[0].pt[0].nparam++] = pt->param[k];
        no = 1;
    }
    if (video_offer(a, c, n, &out[no])) no++;
    tgl_sig_init(&ans, TGL_SIG_NEGOTIATE);
    ans.exchange_id = exchange_id;
    if (tgl_sig_contents_build(out, no, &ans.contents) == TGL_OK && send_msg(a, &ans) == TGL_OK) {
        a->dg.neg_answers_out++;
        if (!a->dg.neg_answered_ms && no) a->dg.neg_answered_ms = (unsigned)(a->now - a->start_ms);
    }
    if (no && ans.contents) {
        a->ans_times = a->ans && a->ans_id == exchange_id ? a->ans_times + 1 : 1;
        free(a->ans); a->ans = strdup(ans.contents); a->ans_id = exchange_id; a->ans_at = a->now;
    }
    tgl_sig_free(&ans);
}

static void drop_held(tgl_callaudio *a) { free(a->held); a->held = NULL; }

/* The last answer once more, with a new signalling number. A peer that never got it now creates its channels. One that did takes
 * it for an offer of ours and is set right by the next offer we send, which the callers of this make sure follows. */
static void resend_answer(tgl_callaudio *a)
{
    tgl_sig_msg m;
    if (!a->ans) return;
    tgl_sig_init(&m, TGL_SIG_NEGOTIATE);
    m.exchange_id = a->ans_id;
    m.contents = strdup(a->ans);
    if (m.contents && send_msg(a, &m) == TGL_OK) a->dg.neg_resends++;
    tgl_sig_free(&m);
}

/* Our offer stayed unanswered, or nothing at all comes from a connected peer: what a lost or overtaken message needs. */
static void answer_held(tgl_callaudio *a)
{
    tgl_sig_content *c;
    int n = 0;
    if (!a->held) return;
    c = (tgl_sig_content *)calloc(TGL_SIG_MAX_CONTENTS + 2, sizeof *c);
    if (c && tgl_sig_contents_parse(a->held, c, TGL_SIG_MAX_CONTENTS, &n) == TGL_OK) answer_offer(a, a->held_id, c, n, c + TGL_SIG_MAX_CONTENTS);
    free(c);
    drop_held(a);
}

/* A late copy of the answer to an offer of ours (we repeat unanswered ones) holds nothing but our own channels. Treating it as
 * an offer of the peer would close the picture we receive and confuse the peer. */
static int is_echo(const tgl_callaudio *a, const tgl_sig_content *c, int n)
{
    int i;
    for (i = 0; i < n; i++) if (c[i].ssrc != a->ssrc && c[i].ssrc != a->vssrc) return 0;
    return n > 0;
}

static void handle_negotiate(tgl_callaudio *a, const tgl_sig_msg *m)
{
    tgl_sig_content *c = (tgl_sig_content *)calloc(TGL_SIG_MAX_CONTENTS + 2, sizeof *c), *out;
    int n = 0, i, dropped = 0;
    if (!c) return;
    out = c + TGL_SIG_MAX_CONTENTS;
    if (!m->contents || tgl_sig_contents_parse(m->contents, c, TGL_SIG_MAX_CONTENTS, &n) != TGL_OK) n = 0;
    if (a->offer_pending && m->exchange_id == a->offer_id) {              /* the answer to OUR offer */
        const tgl_sig_pt *pt = NULL;
        a->offer_pending = 0;
        a->dg.neg_answers_in++;
        if (!a->dg.neg_answer_in_ms) a->dg.neg_answer_in_ms = (unsigned)(a->now - a->start_ms);
        for (i = 0; i < n && !pt; i++) if (!c[i].video && c[i].ssrc == a->ssrc) pt = find_opus(&c[i]);
        if (pt && pt->id >= 0 && pt->id < 128) a->tx_pt = pt->id; else a->neg_failed = 1;
        video_answer(a, c, n);
        /* A held offer the peer wrote AFTER this answer is still open on its side (it was only overtaken on the way): answer it,
         * or the peer never creates its voice channel. One written before was given up by the peer when ours reached it. */
        if (a->held && m->seq && a->held_seq > m->seq &&
            tgl_sig_contents_parse(a->held, c, TGL_SIG_MAX_CONTENTS, &n) == TGL_OK) {
            memset(out, 0, 2 * sizeof *out);
            answer_offer(a, a->held_id, c, n, out);
        }
        drop_held(a);
        goto done;
    }
    if (is_echo(a, c, n)) goto done;
    if (a->ans && m->exchange_id == a->ans_id && a->ans_times >= ANSWER_AGAIN_MAX) goto done;
    a->dg.neg_offers_in++;
    if (!a->dg.neg_offer_in_ms) a->dg.neg_offer_in_ms = (unsigned)(a->now - a->start_ms);
    /* an offer of the peer */
    if (a->offer_pending && a->outgoing) {                                /* tgcalls: the caller wins a race */
        a->dg.neg_offers_held++;
        drop_held(a);
        if (m->contents) { a->held = strdup(m->contents); a->held_id = m->exchange_id; a->held_seq = m->seq; }
        goto done;
    }
    if (a->offer_pending) { a->offer_pending = 0; dropped = 1; }          /* the callee gives way and offers again below */
    answer_offer(a, m->exchange_id, c, n, out);
    if (!a->offer_sent || dropped) send_offer(a, a->now);
done:
    free(c);
}

static void cb_message(void *ctx, const tgl_sig_msg *m)
{
    tgl_callaudio *a = (tgl_callaudio *)ctx;
    if (!a->started) return;
    if (m->type == TGL_SIG_NEGOTIATE) handle_negotiate(a, m);
    else if (m->type == TGL_SIG_MEDIA_STATE) {
        a->peer_muted = m->muted;
        if (a->vid) tgl_video_set_peer_rotation(a->vid, m->video_rotation);
    }
}

/* ------------------------------------------------------------------ diagnostics */
enum { GAP_NONE = 0, GAP_STALL = 1, GAP_AUTH = 2, GAP_SWITCH = 3, GAP_SILENT = 4, GAP_PEER = 5, GAP_NOSEND = 6, GAP_NOCAPTURE = 7 };

static void event(tgl_callaudio *a, int what, int x, int y)
{
    unsigned i = a->dg.nev++ % TGL_CALL_EVENTS;
    a->dg.ev[i].ms = (uint32_t)(a->now - a->start_ms); a->dg.ev[i].what = (uint8_t)what;
    a->dg.ev[i].a = (int16_t)(x > 32767 ? 32767 : x < -32767 ? -32767 : x); a->dg.ev[i].b = (int16_t)y;
}
static void gap_event(tgl_callaudio *a, int ms, int cause, int dir)
{
    event(a, TGL_CE_GAP, dir ? -ms : ms, cause);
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
/* Changes worth a line in the call's diary. Ten times a second. */
static void event_work(tgl_callaudio *a, int64_t now)
{
    int lt = 0, rt = 0, refl = 0, path, st = tgl_callnet_state(a->net);
    if (now < a->ev_at) return;
    a->ev_at = now + 100;
    path = tgl_callnet_selected(a->net, &lt, &rt, &refl) ? 1000 * refl + (lt + 1) * 10 + rt + 1 : 0;
    if (path != a->ev_path) { a->ev_path = path; event(a, TGL_CE_PATH, path % 1000, refl); }
    if (st != a->ev_state) { a->ev_state = st; event(a, TGL_CE_STATE, st, 0); }
    if (a->st.cap_overruns != a->ev_over && now >= a->ev_over_at) { event(a, TGL_CE_MIC, (int)(a->st.cap_overruns - a->ev_over), 0); a->ev_over = a->st.cap_overruns; a->ev_over_at = now + 2000; }
    if (a->vid) {
        tgl_video_stats vs;
        int v;
        tgl_video_stats_get(a->vid, &vs);
        v = (vs.sending ? 2 : 0) + (vs.receiving ? 1 : 0);
        if (vs.level != a->ev_level) { a->ev_level = vs.level; event(a, TGL_CE_VIDEO_LEVEL, vs.level, vs.cause); }
        if (v != a->ev_video) { a->ev_video = v; event(a, TGL_CE_VIDEO, v / 2, v % 2); }
    }
}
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
    a->dg.rtcp_in = ns.rtcp_in; a->dg.drop_early = ns.drop_early; a->dg.drop_other = ns.drop_other;
    a->dg.path_pairs = is.pairs; a->dg.path_switch_ms = is.last_switch_ms; a->dg.path_unknown = is.data_unknown;
    {
        int lt = 0, rt = 0, refl = 0;
        if (tgl_callnet_selected(a->net, &lt, &rt, &refl)) { a->dg.path_local = lt + 1; a->dg.path_remote = rt + 1; a->dg.path_reflector = refl; }
    }
    if (a->vid) {
        tgl_video_stats vs;
        tgl_video_stats_get(a->vid, &vs);
        a->dg.v_camera = vs.camera; a->dg.v_taken = vs.taken; a->dg.v_in = vs.frames_in; a->dg.v_out = vs.frames_out; a->dg.v_dropped = vs.frames_dropped; a->dg.v_lost = vs.lost_frames;
        a->dg.v_enc_us = vs.enc_us; a->dg.v_dec_us = vs.dec_us; a->dg.v_level = vs.level; a->dg.v_cause = vs.cause; a->dg.v_paused = vs.paused; a->dg.v_tx_paused = vs.tx_paused; a->dg.v_pauses = vs.pauses; a->dg.v_tx_off = vs.tx_off;
        a->dg.v_nack_in = vs.nack_in; a->dg.v_nack_out = vs.nack_out; a->dg.v_pli_in = vs.pli_in; a->dg.v_pli_out = vs.pli_out;
        a->dg.v_codec_tx = vs.codec_tx; a->dg.v_codec_rx = vs.codec_rx; a->dg.v_hw = vs.hw;
        a->dg.v_hw_errors = vs.hw_errors; a->dg.v_fallbacks = vs.fallbacks; a->dg.v_keys_tx = vs.keys_tx; a->dg.v_keys_rx = vs.keys_rx;
        a->dg.v_hw_backend = vs.hw_backend; a->dg.v_hw_delay_ms = vs.hw_delay_ms; a->dg.v_hw_restarts = vs.hw_restarts; a->dg.v_hw_stalls = vs.hw_stalls;
        a->dg.v_enc_wall_us = vs.enc_wall_us; a->dg.v_dec_wall_us = vs.dec_wall_us;
        a->dg.v_tx_kbps = vs.tx_kbps; a->dg.v_remb_kbps = vs.remb_kbps; a->dg.v_rx_w = vs.rx_w; a->dg.v_rx_h = vs.rx_h;
    }
    if (__atomic_exchange_n(&a->mic_sec, 0, __ATOMIC_RELAXED) >= MIC_VOICE_PEAK) a->dg.mic_voice_s++;
    a->dg.net_state = tgl_callnet_state(a->net); a->dg.negotiated = a->tx_pt >= 0 && a->have_rx;
    a->dg.a_in = a->st.packets_in; a->dg.a_ignored = a->st.ignored_in;
    a->dg.mic_peak = __atomic_load_n(&a->mic_peak, __ATOMIC_RELAXED); a->dg.out_peak = __atomic_load_n(&a->out_peak, __ATOMIC_RELAXED);
    if (!a->dg.connected_s && a->dg.net_state == TGL_NET_CONNECTED) a->dg.connected_s = a->dg.seconds;
    if (!a->dg.first_voice_s && a->dg.a_in) a->dg.first_voice_s = a->dg.seconds;
    a->dg.gov_level = (unsigned)a->level; a->dg.voice_enc_us = a->enc_us; a->dg.voice_dec_us = a->dec_us; a->dg.mic_overruns = a->st.cap_overruns;
    if ((unsigned)a->level > a->dg.gov_level_max) a->dg.gov_level_max = (unsigned)a->level;
    if (a->have_rx && !a->peer_muted && a->last_rx_ms && now - a->last_rx_ms > 1000 && now - a->last_rx_ms > a->dg.open_gap_ms) a->dg.open_gap_ms = (int)(now - a->last_rx_ms);
    if (a->last_rx_ms && now - a->last_rx_ms <= 1000) a->dg.open_gap_ms = 0;
}

/* ------------------------------------------------------------------ receive */
static void cb_rtp(void *ctx, const tgl_rtp_packet *p)
{
    tgl_callaudio *a = (tgl_callaudio *)ctx;
    int ns;
    if (a->started && a->vid && !(a->have_rx && p->ssrc == a->rx_ssrc) && tgl_video_rtp(a->vid, p, a->now)) return;
    if (!a->started || !a->have_rx || p->ssrc != a->rx_ssrc || p->pt != a->rx_pt || p->payload_n == 0 || p->payload_n > TGL_JB_MAX_PAYLOAD) { a->st.ignored_in++; return; }
    ns = opus_packet_get_nb_samples(p->payload, (opus_int32)p->payload_n, CLOCK);
    if (ns <= 0 || ns > MAX_FRAME) { a->st.ignored_in++; return; }
    tgl_rtcp_rx_packet(&a->rx, p->seq, p->ts, a->now);
    note_rx(a);
    a->last_rx_ms = a->now;
    a->st.packets_in++;
    if (!a->dg.first_voice_ms) a->dg.first_voice_ms = (unsigned)(a->now - a->start_ms);
    (void)tgl_jb_put(a->jb, p->seq, p->ts, p->payload, p->payload_n, (uint32_t)ns, a->now);
}

/* A new path is judged on its own figures: what was counted on the old one is dropped. */
#define PATH_LOSS_PCT 25          /* this much, three times running, is a voice hard to follow and more than FEC repairs */
#define PATH_LOSS_RUNS 3          /* three one-second figures: a burst shorter than about 1.5 s cannot fill them */
#define PATH_SETTLE_MS 1500       /* the first figures after a move still describe the old path */
#define PATH_SILENT_MS 2500       /* the peer sends 50 packets a second with no pauses (no DTX) */
#define PATH_RTCP_MIN_MS 3000     /* and never less than three of its own intervals */
#define PATH_RTCP_SEEN 3          /* reports of a kind before their absence means anything */

/* The usual interval between two events, and whether the last one is long overdue. */
static void every(int64_t now, int64_t *at, int64_t *gap, unsigned *n)
{
    if (*at && now - *at < 8000) *gap = *gap ? *gap + (now - *at - *gap) / 4 : now - *at;
    *at = now; (*n)++;
}
static int overdue(int64_t now, int64_t since, int64_t at, int64_t gap, unsigned n)
{
    int64_t limit = 3 * gap > PATH_RTCP_MIN_MS ? 3 * gap : PATH_RTCP_MIN_MS;
    return n >= PATH_RTCP_SEEN && now - (at > since ? at : since) >= limit;
}

static void loss_figure(int pct, int *run, int *sum, int *latest)
{
    *latest = pct;
    if (pct >= PATH_LOSS_PCT) { (*run)++; *sum += pct; } else { *run = 0; *sum = 0; }
}

static void path_work(tgl_callaudio *a, int64_t now)
{
    tgl_ice_stats is;
    tgl_ice_media m;
    if (now < a->pe.hint_at) return;
    a->pe.hint_at = now + 100;
    tgl_callnet_ice_stats(a->net, &is);
    if (is.pair_switches != a->pe.switches) {
        a->pe.switches = is.pair_switches; a->pe.since = now;
        a->pe.peer_run = a->pe.peer_sum = a->pe.peer_now = a->pe.in_run = a->pe.in_sum = a->pe.in_now = 0;
        a->pe.in_at = 0;
    }
    a->dg.path_shunned = is.shunned; a->dg.path_quality_switches = is.quality_switches; a->dg.path_quality_reason = is.quality_reason; a->dg.path_quality_loss_pct = is.quality_loss_pct;
    if (now >= a->pe.in_at && a->rx.started) {                  /* loss of the incoming voice, once a second */
        unsigned exp = tgl_rtcp_rx_extended_seq(&a->rx) - a->rx.base_seq + 1, got = a->rx.received;
        int de = (int)(exp - a->pe.in_expected), dg = (int)(got - a->pe.in_got);
        if (a->pe.in_at && !a->peer_muted && now - a->pe.since >= PATH_SETTLE_MS && de >= 10 && dg >= 0)
            loss_figure(de > dg ? (de - dg) * 100 / de : 0, &a->pe.in_run, &a->pe.in_sum, &a->pe.in_now);
        a->pe.in_expected = exp; a->pe.in_got = got;
        a->pe.in_at = now + 1000;
    }
    memset(&m, 0, sizeof m);
    if (a->pe.peer_run >= PATH_LOSS_RUNS && !a->muted) m.peer_loss_pct = a->pe.peer_sum / a->pe.peer_run;
    if (a->pe.in_run >= PATH_LOSS_RUNS && !a->peer_muted) m.in_loss_pct = a->pe.in_sum / a->pe.in_run;
    m.in_silent = a->have_rx && !a->peer_muted && a->last_rx_ms && now - (a->last_rx_ms > a->pe.since ? a->last_rx_ms : a->pe.since) >= PATH_SILENT_MS;
    if (a->have_rx && !a->peer_muted && a->last_rx_ms > a->pe.since) m.in_quiet_ms = (int)(now - a->last_rx_ms);     /* heard on this path, then not */
    m.rtcp_silent = overdue(now, a->pe.since, a->pe.rtcp_at, a->pe.rtcp_gap, a->pe.rtcps) ||
                    (!a->muted && overdue(now, a->pe.since, a->pe.report_at, a->pe.report_gap, a->pe.reports));
    m.loss_now_pct = a->pe.peer_now > a->pe.in_now ? a->pe.peer_now : a->pe.in_now;
    tgl_callnet_media_hint(a->net, &m);
}

static void cb_rtcp(void *ctx, const uint8_t *pkt, size_t n)
{
    tgl_callaudio *a = (tgl_callaudio *)ctx;
    tgl_rtcp_info in;
    if (a->started && a->vid) tgl_video_rtcp(a->vid, pkt, n, a->now);
    if (!a->started || tgl_rtcp_parse(pkt, n, a->ssrc, &in) != TGL_OK) return;
    every(a->now, &a->pe.rtcp_at, &a->pe.rtcp_gap, &a->pe.rtcps);
    if (in.have_sr && a->have_rx && in.sr_ssrc == a->rx_ssrc) { a->rx.lsr = in.sr_mid32; a->rx.lsr_at_ms = a->now; }
    if (in.have_report) {
        int rtt = tgl_rtcp_rtt_ms(tgl_ntp_mid32(ntp_now()), in.lsr, in.dlsr);
        if (rtt >= 0) a->rtt_ms = rtt;
        a->peer_loss = (int)(in.fraction_lost * 100 / 256);
        every(a->now, &a->pe.report_at, &a->pe.report_gap, &a->pe.reports);
        if (a->now - a->pe.since >= PATH_SETTLE_MS) loss_figure(a->peer_loss, &a->pe.peer_run, &a->pe.peer_sum, &a->pe.peer_now);
        a->dg.peer_reports++;
        a->dg.peer_lost = in.cum_lost & 0x800000u ? 0 : in.cum_lost;      /* 24 bits, signed: duplicates can make it negative */
        if (a->peer_loss > a->dg.peer_loss_max_pct) a->dg.peer_loss_max_pct = a->peer_loss;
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
    if (load > 350 && a->level < LEVELS - 1) { a->level++; apply_level(a); a->enc_us = a->enc_us * 3 / 4; a->calm = 0; }
    else if (load > 150 || !a->level) a->calm = 0;
    else if (++a->calm >= a->calm_need) {                     /* back up a step: a busy moment must not mark the whole call */
        a->level--; a->calm = 0; apply_level(a);
        a->calm_need = a->calm_need * 2 > CALM_MAX ? CALM_MAX : a->calm_need * 2;
    }
    a->st.level = a->level;
}

/* ------------------------------------------------------------------ audio thread */
static void note_peak(int *peak, const int16_t *pcm, int n)
{
    int i, top = __atomic_load_n(peak, __ATOMIC_RELAXED), was = top;
    for (i = 0; i < n; i++) { int s = pcm[i] < 0 ? -(int)pcm[i] : pcm[i]; if (s > top) top = s; }
    if (top > was) __atomic_store_n(peak, top, __ATOMIC_RELAXED);
}

void tgl_callaudio_capture(tgl_callaudio *a, const int16_t *pcm, int n)
{
    if (!a || n <= 0 || !__atomic_load_n(&a->active, __ATOMIC_ACQUIRE)) return;
    note_peak(&a->mic_peak, pcm, n);
    note_peak(&a->mic_sec, pcm, n);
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
    note_peak(&a->out_peak, pcm, n);
}

static tgl_jb *jb_new(void)
{
    tgl_jb_cfg jc;
    memset(&jc, 0, sizeof jc);
    return tgl_jb_new(&jc, CLOCK);
}

/* ------------------------------------------------------------------ media plug point */
static void *pump_main(void *arg);

static int ca_start_l(void *ctx, tgl_callmgr *m, const tgl_callmedia_params *p, int64_t now)
{
    tgl_callaudio *a = (tgl_callaudio *)ctx;
    int rc;
    if (a->started) return TGL_ERR_ARG;
    a->now = now; a->mgr = m; a->outgoing = p->outgoing;
    drop_held(a);
    free(a->ans); a->ans = NULL; a->ans_times = a->resends = 0; a->up_at = a->reoffer_at = a->ans_at = 0;
    memset(&a->dg, 0, sizeof a->dg); a->start_ms = now; a->dg.outgoing = p->outgoing != 0;
    a->ev_at = a->ev_over_at = 0; a->ev_path = a->ev_level = a->ev_video = 0; a->ev_state = -1; a->ev_over = 0; a->dg.p2p_allowed = p->p2p_allowed != 0;
    if (a->jb) tgl_jb_free(a->jb);
    a->jb = jb_new();                      /* per call: its adapted depth and its loss counters say nothing about the next one */
    if (!a->jb) return TGL_ERR_MEM;
    rc = codec_open(a);
    if (rc != TGL_OK) return rc;
    a->ssrc = 0;
    while (a->ssrc == 0) if (tgl_random(&a->ssrc, sizeof a->ssrc) != TGL_OK) { a->ssrc = 0x4c470001u; break; }
    if (tgl_random(&a->ts, sizeof a->ts) != TGL_OK) a->ts = 0;
    a->vssrc = a->vrtx = 0;
    while (a->vssrc == 0 || a->vssrc == a->ssrc) if (tgl_random(&a->vssrc, sizeof a->vssrc) != TGL_OK) { a->vssrc = 0x4c470002u; break; }
    while (a->vrtx == 0 || a->vrtx == a->ssrc || a->vrtx == a->vssrc) if (tgl_random(&a->vrtx, sizeof a->vrtx) != TGL_OK) { a->vrtx = 0x4c470003u; break; }
    a->offer_dirty = a->offer_video = 0; a->prev_underruns = a->prev_overruns = 0; a->trouble_at = 0; a->trouble = 0;
    if (a->vid) tgl_video_start(a->vid, now);
    a->started = 1;
    a->offer_pending = a->offer_sent = a->neg_failed = 0; a->tx_pt = -1; a->have_rx = 0;
    a->peer_muted = 0; a->marker = 1; a->pkts_out = 0; memset(&a->tx, 0, sizeof a->tx);
    tgl_rtcp_rx_init(&a->rx, CLOCK);
    a->rtt_ms = -1; a->peer_loss = 0; a->next_rtcp = now + 1500; a->bucket_at = now + 1000; a->gov_at = now + 3000; a->weak_until = 0; a->last_rx_ms = 0;
    memset(&a->pe, 0, sizeof a->pe);
    a->b_recv = a->b_lost = 0; a->bad_secs = 0; a->level = 0; a->enc_us = a->dec_us = 0; a->calm = 0; a->calm_need = CALM_WINDOWS;
    apply_level(a);
    memset(&a->st, 0, sizeof a->st);
    a->st.rtt_ms = -1; a->st.complexity = 2; a->st.bitrate = a->o.bitrate; a->st.loss_pct_encoder = 5;
    a->flush_play = 1; tgl_ring_skip(&a->cap, tgl_ring_avail(&a->cap));
    __atomic_store_n(&a->play_underruns, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&a->mic_peak, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&a->mic_sec, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&a->out_peak, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&a->active, 1, __ATOMIC_RELEASE);
    tgl_callnet_set_ssrc(a->net, a->ssrc);
    rc = a->netm.start(a->netm.ctx, m, p, now);
    if (rc != TGL_OK) { __atomic_store_n(&a->active, 0, __ATOMIC_RELEASE); a->started = 0; codec_close(a); if (a->vid) tgl_video_stop(a->vid); return rc; }
    if (a->outgoing) send_offer(a, now);                      /* tgcalls: the caller offers first, the callee after it has answered */
    a->diag_at = now + 1000; a->prev_in = a->prev_out = 0; a->pump_last = a->main_last = 0; a->last_tx_ms = 0;
    a->stall_win = 0; a->pump_rc = TGL_CALLMEDIA_CONNECTING; memset(&a->snap, 0, sizeof a->snap);
    if (a->o.media_thread) {
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setstacksize(&at, 512 * 1024);
        a->th_stop = 0;
        if (pthread_create(&a->th, &at, pump_main, a) == 0) a->th_run = 1, a->dg.media_thread = 1;      /* without it the client thread keeps doing the work */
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
/* Is the voice suffering? Then the picture must give way. 1: the network (lost packets, weak path), 2: this CPU cannot keep up. */
static int audio_trouble(tgl_callaudio *a, int64_t now)
{
    tgl_jb_stats js;
    if (now < a->trouble_at) return a->trouble;
    a->trouble_at = now + 2000;
    tgl_jb_stats_get(a->jb, &js);
    a->trouble = now < a->weak_until || a->peer_loss > 10 || (!a->peer_muted && js.underruns > a->prev_underruns + 1);
    /* The CPU, not the network, and only while it lasts: a voice that was made lighter and now fits is no reason to stop the picture. */
    if (a->st.load_permille > 350 || (a->th_run && a->st.cap_overruns > a->prev_overruns)) a->trouble = 2;     /* without the thread, lost microphone frames say that the client thread was busy, not the processor */
    a->prev_underruns = js.underruns; a->prev_overruns = a->st.cap_overruns;
    return a->trouble;
}

static void video_work(tgl_callaudio *a, int64_t now)
{
    if (!a->vid) return;
    tgl_video_work(a->vid);
    tgl_video_pump(a->vid, a->net, a->ssrc, now, audio_trouble(a, now), a->rtt_ms);
}

static void media_work(tgl_callaudio *a, int64_t now)
{
    int st = tgl_callnet_state(a->net);
    if (!a->dg.dtls_ms || !a->dg.rtp_first_ms) {
        tgl_callnet_stats ns;
        tgl_callnet_stats_get(a->net, &ns);
        if (!a->dg.dtls_first_ms && ns.dtls_in) a->dg.dtls_first_ms = (unsigned)(now - a->start_ms);
        if (!a->dg.dtls_ms && ns.ready) a->dg.dtls_ms = (unsigned)(now - a->start_ms);
        if (!a->dg.rtp_first_ms && ns.rtp_in) a->dg.rtp_first_ms = (unsigned)(now - a->start_ms);
    }
    send_work(a, now);                                       /* the voice always first */
    play_work(a, now);
    if (st == TGL_NET_CONNECTED || st == TGL_NET_RECONNECTING) { rtcp_work(a, now); quality_work(a, now); path_work(a, now); video_work(a, now); }
    governor_work(a, now);
    event_work(a, now);
    diag_work(a, now);
}

/* Signalling V1 has no resend layer: repeat an unanswered offer; a change of the camera wish waits for the answer, then is offered. */
static void offer_work(tgl_callaudio *a, int64_t now)
{
    tgl_callnet_stats ns;
    if (a->offer_pending && now - a->offer_at >= OFFER_RETRY_MS) {
        if (a->offer_tries < 4) {
            /* First the answer the peer may still be waiting for: the caller ignores our offers while its own is unanswered,
             * and the callee drops its own on seeing ours again and never makes another. */
            if (a->held) answer_held(a);
            else if (!a->outgoing) resend_answer(a);
            send_offer(a, now);
        } else a->offer_pending = 0;
    }
    /* A peer that has our answer sends its voice. Not a packet, though the path is up: say it again, then offer again. */
    tgl_callnet_stats_get(a->net, &ns);
    if (tgl_callnet_state(a->net) == TGL_NET_CONNECTED && !a->up_at) a->up_at = now;
    if (ns.rtp_in) a->reoffer_at = 0;             /* reports alone say nothing: it sends those about OUR stream */
    else if (a->up_at && a->ans && a->resends < 2 && now - a->up_at >= QUIET_MS && now - a->ans_at >= QUIET_MS) {
        a->resends++; a->ans_at = now;
        resend_answer(a);
        a->reoffer_at = now + REOFFER_MS;
    } else if (a->reoffer_at && now >= a->reoffer_at) { a->reoffer_at = 0; a->offer_dirty = 1; }
    if (a->tx_pt < 0 && !a->neg_failed && !a->offer_pending && a->offer_sent && a->up_at && now - a->offer_at >= OFFER_AGAIN_MS) a->offer_dirty = 1;
    if (a->offer_dirty && !a->offer_pending && a->offer_sent) send_offer(a, now);
}

static void *pump_main(void *arg)
{
    tgl_callaudio *a = (tgl_callaudio *)arg;
#ifdef __APPLE__
    struct sched_param sp;
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = 47;          /* as high as an app may ask: a few ms every 20, and the voice is what must not wait */
    (void)pthread_setschedparam(pthread_self(), SCHED_OTHER, &sp);
#endif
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
        usleep(a->o.video_opts.cores == 1 ? 9000 : 5000);         /* a voice packet every 20 ms; on one core every turn counts */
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
    if (a->mgr) {
        tgl_callmgr_sig_stats ss;
        tgl_callmgr_sig_stats_get(a->mgr, &ss);
        a->dg.sig_in = ss.received; a->dg.sig_rejected = ss.rejected; a->dg.sig_dropped = ss.dropped; a->dg.sig_send_failed = ss.send_failed;
        a->dg.sig_sent = ss.sent; a->dg.sig_resent = ss.resent; a->dg.sig_acked = ss.acked; a->dg.sig_duplicate = ss.duplicate;
        a->dg.sig_unparsed = ss.unparsed; a->dg.sig_gave_up = ss.gave_up;
    }
    if (a->th_run && now - a->start_ms >= THREAD_TRIAL_MS && now - a->start_ms < 2 * THREAD_TRIAL_MS) {
        /* The first build with this thread never connected on a phone, and the reason was not established. If it has not brought in one
         * answer although there are paths to try, the client thread takes over, and the call goes on from there. (Answers, not packets:
         * those that come through a relay are not counted as STUN. A working thread was stopped for that on 23 Dec 2026.) */
        tgl_callnet_stats ns;
        tgl_ice_stats is;
        tgl_callnet_stats_get(a->net, &ns); tgl_callnet_ice_stats(a->net, &is);
        if (!a->pump_last || (is.pairs && !is.answers && !ns.stun_in && !ns.dtls_in)) {
            a->th_stop = 1;
            pthread_mutex_unlock(&a->mu);
            pthread_join(a->th, NULL);
            pthread_mutex_lock(&a->mu);
            a->th_run = a->th_stop = 0; a->dg.media_thread = 2;
        }
    }
    if (a->th_run) {                                         /* the media thread does the I/O and the codec; here only what needs the call manager */
        rc = a->pump_rc;
        tgl_callnet_flush_signals(a->net);
        if (rc != TGL_CALLMEDIA_FAILED) offer_work(a, now);
        pthread_mutex_unlock(&a->mu);
        return rc;
    }
    a->now = now;
    rc = a->netm.tick(a->netm.ctx, m, now);
    if (rc != TGL_CALLMEDIA_FAILED) {
        offer_work(a, now);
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

static void ca_set_video(void *ctx, int on)
{
    tgl_callaudio *a = (tgl_callaudio *)ctx;
    pthread_mutex_lock(&a->mu);
    on = on && a->vid ? 1 : 0;
    if (on && a->started) tgl_video_retry(a->vid);           /* turned on again after the governor gave up */
    if (on != a->want_video) {
        a->want_video = on;
        if (a->started) {
            a->offer_dirty = 1;
            if (!on) tgl_video_set_tx(a->vid, NULL);          /* stop sending at once, the offer follows */
        }
    }
    pthread_mutex_unlock(&a->mu);
}

static int ca_net_state(void *ctx)
{
    tgl_callaudio *a = (tgl_callaudio *)ctx;
    int st, r;
    pthread_mutex_lock(&a->mu);
    st = tgl_callnet_state(a->net);
    r = st == TGL_NET_CONNECTED && a->now < a->weak_until ? TGL_NET_WEAK : st;
    if (st == TGL_NET_CONNECTED && a->up_at && !a->neg_failed) {
        if ((a->tx_pt < 0 || !a->have_rx) && a->now - a->up_at >= UNAGREED_MS) r = TGL_NET_CONNECTING;
        else if (!a->st.packets_in && !a->peer_muted && a->now - a->up_at >= SILENT_MS) r = TGL_NET_WEAK;
    }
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
    if (a->vid) tgl_video_stop(a->vid);
    a->want_video = 0;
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
    a->jb = jb_new();
    if (o.video) { a->vid = tgl_video_new(&o.video_opts); if (!a->vid) { tgl_callaudio_free(a); return NULL; } }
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
    free(a->held);
    free(a->ans);
    if (a->net) tgl_callnet_free(a->net);
    tgl_video_free(a->vid);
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
    out->set_muted = ca_set_muted; out->stop = ca_stop; out->net_state = ca_net_state; out->set_video = ca_set_video;
}

tgl_callnet *tgl_callaudio_net(tgl_callaudio *a) { return a->net; }
tgl_video *tgl_callaudio_video(tgl_callaudio *a) { return a->vid; }
int tgl_callaudio_rate(const tgl_callaudio *a) { return a->rate; }

void tgl_callaudio_stats_get(tgl_callaudio *a, tgl_callaudio_stats *out)
{
    pthread_mutex_lock(&a->mu);
    *out = a->st;
    out->active = a->started;
    out->own_thread = a->th_run;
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
