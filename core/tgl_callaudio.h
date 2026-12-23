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
#include "tgl_video.h"

typedef struct {
    int rate;                    /* PCM rate of capture() / render(): 8000, 12000, 16000 (default 0), 24000, 48000 */
    int bitrate;                 /* bit/s at level 0 (default 20000) */
    int goal_ms;                 /* the playout ring is kept this full (default 50; the jitter buffer holds the rest) */
    tgl_callnet_opts net;
    int media_thread;            /* 1: the engine runs its own thread (5 ms steps) for I/O, codec and timers, so a busy client thread cannot starve the voice */
    int video;                   /* 1: this engine also does the picture (tgl_video), with video_opts */
    tgl_video_opts video_opts;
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
tgl_video *tgl_callaudio_video(tgl_callaudio *a);                      /* NULL without opts.video; camera in, pictures out, stats */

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
    int own_thread;                              /* the media thread runs: the client thread need not hurry */
    int rtt_ms, peer_loss_pct;                   /* -1 / 0 until the peer reports */
    int weak, peer_muted;
    tgl_jb_stats jb;
} tgl_callaudio_stats;
void tgl_callaudio_stats_get(tgl_callaudio *a, tgl_callaudio_stats *out);

/* What happened when (ms after the start): path selected (types local * 10 + remote, 1 = reflector), voice gap over (ms, cause; negative:
 * outgoing), picture (governor level, cause), microphone frames thrown away (how many), pictures agreed (sending, receiving), state (TGL_NET_*). */
#define TGL_CALL_EVENTS 40
enum { TGL_CE_PATH = 1, TGL_CE_GAP, TGL_CE_VIDEO_LEVEL, TGL_CE_MIC, TGL_CE_VIDEO, TGL_CE_STATE };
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
    unsigned v_in, v_out, v_dropped, v_lost, v_nack_in, v_nack_out, v_pli_in, v_pli_out;      /* video frames and feedback */
    int v_enc_us, v_dec_us, v_level, v_tx_kbps, v_remb_kbps, v_rx_w, v_rx_h;                   /* governor level 4 = video off */
    int v_cause, v_tx_off;                                   /* tgl_video_stats.cause, and 1 when only our picture was stopped */
    unsigned a_in, a_ignored;                                /* voice packets accepted, and packets that fit nothing agreed */
    unsigned connected_s, first_voice_s;                     /* call age when the path was up / when the first voice packet came, 0 = never */
    int mic_peak, out_peak;                                  /* loudest sample taken from the microphone / handed to the sound card */
    /* the picture's codecs (TGL_VIDEO_*), the hardware, and lateness */
    int v_codec_tx, v_codec_rx, v_hw, v_enc_wall_us, v_dec_wall_us;
    unsigned v_hw_errors, v_fallbacks, v_keys_tx, v_keys_rx;
    int v_hw_backend, v_hw_delay_ms; unsigned v_hw_restarts, v_hw_stalls;
    /* signalling and negotiation: why a voice came late. Times are ms after the media started, 0 = never. */
    unsigned sig_in, sig_rejected, sig_dropped, sig_send_failed;
    unsigned neg_offers_in, neg_offers_held, neg_answers_in, neg_answers_out;
    unsigned neg_answered_ms, first_voice_ms;                /* our first answer to an offer of the peer; its first voice packet */
    int v_paused, v_tx_paused; unsigned v_pauses;            /* paused for the network, and how often */
    unsigned sig_sent, sig_resent, sig_acked, sig_duplicate, sig_unparsed, sig_gave_up, neg_offers_out;
    unsigned neg_offer_sent_ms, neg_answer_in_ms, neg_offer_in_ms, neg_resends;   /* our first offer, its answer, the peer's offer */
    int voice_enc_us, voice_dec_us; unsigned mic_overruns, dtls_first_ms;    /* CPU per 20 ms of voice; frames thrown away late; the peer's first handshake packet */
    int outgoing, media_thread;                              /* we called; 1 own thread, 2 it did not work and the client thread took over */
    unsigned v_camera, v_taken;
    unsigned path_shunned;                                   /* mute pairs we stopped answering on */
    struct { uint32_t ms; uint8_t what; int16_t a, b; } ev[TGL_CALL_EVENTS]; unsigned nev;     /* the last events (TGL_CE_*), a ring */
    unsigned dtls_ms, rtp_first_ms;                          /* our handshake done; the first authenticated RTP packet of any kind */
    /* did the peer hear us: its reports about our voice, the packets it says it lost, and the seconds with a clear voice in our microphone */
    unsigned peer_reports, peer_lost, mic_voice_s; int peer_loss_max_pct;
    unsigned rtcp_in, drop_early, drop_other;                /* feedback received; media before the keys; datagrams of no known kind */
    /* the path: types TGL_CAND_* plus 1 (0: none selected), pairs tried, when the selection last changed, datagrams of unknown paths */
    int path_local, path_remote, path_reflector, p2p_allowed;
    unsigned path_pairs, path_switch_ms, path_unknown;
    /* moves away from a bad path: how many, why the last one (TGL_ICE_BAD_*) and the loss seen before it */
    unsigned path_quality_switches, path_quality_reason, path_quality_loss_pct;
} tgl_callaudio_diag;
void tgl_callaudio_diag_get(tgl_callaudio *a, tgl_callaudio_diag *out);
#endif
