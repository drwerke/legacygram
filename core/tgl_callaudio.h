/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The voice of a one-to-one call (phase 3): owns the network layer (tgl_callnet) and puts everything between the sound card and
 * the SRTP socket around it.
 *
 *   microphone -> capture() -> [ring] -> 20 ms frames -> Opus -> RTP -> tgl_callnet_send_rtp
 *   tgl_callnet on_rtp -> tgl_jb (adaptive jitter buffer) -> Opus decoder (FEC / PLC) -> [ring] -> render() -> speaker
 *
 * It also speaks the signalling of tgcalls 7.0.0 for media: it offers ONE audio channel (our SSRC, Opus, no header extension, no
 * feedback type), answers the peer's offer, and keeps the peer's MediaState (muted). It sends RTCP SR / RR once a second and reads
 * the peer's reports (round trip, loss, which also tunes the encoder's expected loss). A CPU governor lowers the encoder complexity,
 * bit rate and bandwidth when encoding plus decoding take too large a share of the frame time (an iPhone 3GS is slow).
 *
 * Threads: capture() and render() are for the AUDIO THREAD (a Remote I/O or voice-processing callback): lock free, wait free, no
 * allocation, no logging. EVERYTHING ELSE is for the client thread (the tgl_callmedia functions, stats). The rings are the only
 * thing the two sides share. The engine works at one PCM rate for both directions (default 16000; 8000, 12000, 24000 and 48000 are
 * valid Opus rates); the platform layer converts when the hardware insists on another rate (tgl_resample.h). RTP time stamps run at
 * 48000 whatever the PCM rate is.
 * Nothing is logged: no audio, key, address or SSRC ever leaves through a log. */
#ifndef TGL_CALLAUDIO_H
#define TGL_CALLAUDIO_H
#include "tgl_callnet.h"
#include "tgl_jitter.h"

typedef struct {
    int rate;                    /* PCM rate of capture() / render(): 8000, 12000, 16000 (default 0), 24000, 48000 */
    int bitrate;                 /* bit/s at level 0 (default 20000) */
    int goal_ms;                 /* the playout ring is kept this full (default 50; the jitter buffer holds the rest) */
    tgl_callnet_opts net;
    int media_thread;            /* 1: the engine runs its own thread (5 ms steps) for I/O, codec and timers, so a busy client thread cannot starve the voice */
    /* tests */
    int (*send_signal)(void *ctx, const tgl_sig_msg *msg);   /* replaces tgl_callmgr_send_message (also for the network layer) */
    void *signal_ctx;
    int64_t (*clock_us)(void *ctx);                          /* replaces the CPU timer of the governor */
    void *clock_ctx;
} tgl_callaudio_opts;

typedef struct tgl_callaudio tgl_callaudio;
tgl_callaudio *tgl_callaudio_new(const tgl_callaudio_opts *opts);       /* NULL on memory or bad options */
void tgl_callaudio_free(tgl_callaudio *a);                              /* the audio device must be stopped first */
/* The plug point for tgl_callmgr_set_media: network layer + audio. */
void tgl_callaudio_media(tgl_callaudio *a, tgl_callmedia *out);
tgl_callnet *tgl_callaudio_net(tgl_callaudio *a);
int tgl_callaudio_rate(const tgl_callaudio *a);

/* ---- audio thread ---- */
void tgl_callaudio_capture(tgl_callaudio *a, const int16_t *pcm, int n);   /* n mono samples from the microphone */
void tgl_callaudio_render(tgl_callaudio *a, int16_t *pcm, int n);          /* fills n mono samples for the speaker (silence when there is nothing) */

/* ---- client thread ---- */
typedef struct {
    int active;                                  /* media started and not stopped */
    int negotiated;                              /* both directions known: we may send and we know whom to hear */
    unsigned packets_out, packets_in, ignored_in, cap_overruns;
    unsigned play_underruns;                     /* render() calls that found the ring short */
    int level;                                   /* CPU governor level, 0 = full quality */
    int complexity, bitrate, loss_pct_encoder;
    int enc_us, dec_us, load_permille;           /* average per 20 ms frame, and (enc + dec) / 20 ms */
    int rtt_ms, peer_loss_pct;                   /* -1 / 0 until the peer reports */
    int weak, peer_muted;
    tgl_jb_stats jb;
} tgl_callaudio_stats;
void tgl_callaudio_stats_get(tgl_callaudio *a, tgl_callaudio_stats *out);

/* Numbers about the call for the diagnostics screen, never an address or content. Gap causes: 1 our thread stalled, 2 packets rejected
 * (auth / replay), 3 the path switched, 4 the path was silent (not even checks answered), 5 the path lived but no media came (peer or relay),
 * 6 we could not send, 7 no microphone samples. last_gap_dir: 0 incoming, 1 outgoing. */
typedef struct {
    unsigned seconds, pkts_in_s, pkts_out_s;                 /* call age, and packets in the last full second */
    unsigned gaps; int gap_max_ms, last_gap_ms, last_gap_cause, last_gap_dir, open_gap_ms;
    unsigned pair_switches, consent_sent, consent_fail, turn_refresh, perm_refresh;
    unsigned srtp_auth, srtp_replay, jb_underruns, play_underruns, gov_level, gov_level_max;
    unsigned stun_in, ice_answers, dtls_in, rtp_in;          /* how far the path got: STUN seen, check answers, DTLS packets, SRTP packets */
    int net_state, negotiated;                               /* TGL_NET_*, and 1 when both audio directions are agreed */
    int pump_stall_max_ms, main_stall_max_ms;                /* the longest pause between two steps of the media thread / of the client thread */
} tgl_callaudio_diag;
void tgl_callaudio_diag_get(tgl_callaudio *a, tgl_callaudio_diag *out);
#endif
