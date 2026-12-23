/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The picture of a one-to-one call: VP8 encoder and decoder (libvpx), the RTP / RTCP of one video stream each way (RFC 7741 payload,
 * RTX, NACK, PLI, REMB), rate control, and the governor that lowers size and rate, then turns video off, BEFORE the voice suffers.
 * The voice engine (tgl_callaudio) owns one of these, does the negotiation and hands it the video packets.
 *
 * With opts.hw it also does H.264 (RFC 6184) on the hardware of the phone, chosen by the negotiation; VP8 in software stays for
 * peers and phones without it, and takes over our picture when the hardware encoder keeps failing.
 *
 * Threads. Codec work NEVER runs on the thread of the voice or of the signalling: with opts.threads it has two low-priority threads
 * of its own (encode, decode), created only when a call really carries video. Who calls what:
 *   camera thread     tgl_video_capture
 *   network thread    start / stop / set_tx / set_rx / rtp / rtcp / pump (pump is the only place that sends)
 *   render thread     tgl_video_frame_get (the returned picture stays valid until the next call of the same function)
 *   any thread        tgl_video_stats_get
 * Everything is bounded and drops frames rather than fall behind. No logging. */
#ifndef TGL_VIDEO_H
#define TGL_VIDEO_H
#include "tgl_callnet.h"
#include "tgl_vhw.h"

typedef struct {
    int device_class;          /* 0: iPhone 3GS class, 1: iPhone 4 class, 2: A5 and later */
    int cores;                 /* processor cores, 0 = 1: with two, encoder and decoder do not share one */
    int threads;               /* 0 (tests): the codec runs inside tgl_video_work */
    int64_t (*clock_us)(void *ctx); void *clock_ctx;       /* the governor's CPU timer (tests) */
    const tgl_vhw *hw;         /* NULL: VP8 only; must outlive the object */
    int soft_h264;             /* 1: received H.264 may be decoded by the CPU (tgl_swdec) when hw cannot */
} tgl_video_opts;

/* pt / rtx_pt carry H.264 when h264 is set, and vp8_pt / vp8_rtx_pt (0: not agreed) are then the way back to VP8. */
typedef struct { uint32_t ssrc, rtx_ssrc; int pt, rtx_pt /* -1: resend as is */, cvo_id /* 0: we rotate the picture ourselves */, nack;
                 int h264, vp8_pt, vp8_rtx_pt; } tgl_video_tx_cfg;
/* pt / rtx_pt are VP8 (pt -1: not agreed), h264_pt / h264_rtx_pt (0: none) H.264: whichever arrives is decoded. */
typedef struct { uint32_t ssrc, rtx_ssrc; int pt, rtx_pt, cvo_id, nack, remb; int h264_pt, h264_rtx_pt; } tgl_video_rx_cfg;
enum { TGL_VIDEO_NONE = 0, TGL_VIDEO_VP8 = 1, TGL_VIDEO_H264 = 2 };

typedef struct {
    const uint8_t *y, *u, *v;
    int w, h, stride_y, stride_uv;
    int rotation;              /* clockwise degrees to turn it for display */
    void *picture;             /* hardware decoded: the platform's NV12 buffer (y, u, v are NULL); give it back with frame_release */
} tgl_video_frame;

typedef struct {
    unsigned frames_in, frames_out, frames_dropped, nack_in, nack_out, pli_in, pli_out, retransmits, lost_frames;
    int level;                 /* governor, 0 = full; TGL_VIDEO_LEVEL_OFF = video turned off */
    int off;                   /* the governor turned video off: tell the user */
    int tx_off;                /* it stopped OUR picture only, to keep showing the peer's: turn the camera off and say so */
    int cause;                 /* why it last stepped down: 1 CPU, 2 pictures arrive faster than they are decoded; 3: paused for the network */
    int paused, tx_paused;     /* the network is too bad: the peer's picture / ours is paused and comes back by itself */
    unsigned pauses;
    unsigned camera, taken;    /* camera pictures offered to us / taken for the encoder; frames_out is what left it */
    int enc_us, dec_us, tx_kbps, remb_kbps, peer_remb_kbps, tx_w, tx_h, tx_fps, rx_w, rx_h;
    int sending;               /* camera on and negotiated */
    int receiving;             /* a picture of the peer arrived in the last 3 s */
    int codec_tx, codec_rx;    /* TGL_VIDEO_* */
    int hw;                    /* 1: the hardware was usable when the call started */
    int hw_backend, hw_delay_ms;          /* TGL_VHW_*; capture to encoded bytes, the writer only */
    unsigned hw_restarts, hw_stalls;      /* writers replaced on purpose / because they stopped */
    unsigned hw_errors, fallbacks, keys_tx, keys_rx;
    int enc_wall_us, dec_wall_us;     /* per frame, by the clock: lateness (enc_us / dec_us are CPU time) */
} tgl_video_stats;

#define TGL_VIDEO_LEVEL_OFF 4

typedef struct tgl_video tgl_video;
tgl_video *tgl_video_new(const tgl_video_opts *o);
void tgl_video_free(tgl_video *v);
void tgl_video_start(tgl_video *v, int64_t now_ms);     /* a new call: nothing of the previous one is left */
void tgl_video_stop(tgl_video *v);                      /* the call ended: threads joined, codecs freed */
/* The negotiated streams; NULL = none in that direction. */
void tgl_video_set_tx(tgl_video *v, const tgl_video_tx_cfg *c);
void tgl_video_set_rx(tgl_video *v, const tgl_video_rx_cfg *c);
int64_t tgl_thread_cpu_us(void);                        /* CPU time used by the calling thread */
void tgl_video_retry(tgl_video *v);                     /* the user turned video on again after the governor turned it off */
/* 1: H.264 may be agreed for receiving (receive = 1) or sending (0): hardware there, checked by tgl_video_start, and that
 * direction not failing since. */
int tgl_video_hw_usable(tgl_video *v, int receive);
/* The app went to the back (1) or came back (0): the system takes the hardware away there, so the sessions are closed, and on
 * return made again with a key frame each way. */
void tgl_video_set_background(tgl_video *v, int background);
void tgl_video_set_peer_rotation(tgl_video *v, int degrees);   /* from MediaState, used when packets carry none */
/* A camera frame (NV12, sensor orientation). rotation = clockwise degrees the receiver needs. Ignored unless sending; frames beyond
 * the target rate are ignored; a busy encoder loses the older one. */
void tgl_video_capture(tgl_video *v, const uint8_t *y, int stride_y, const uint8_t *uv, int stride_uv, int w, int h, int rotation, int64_t now_ms);
/* The same with the camera's own buffer as a platform picture (may be NULL): the hardware encoder takes it without a copy when
 * no scaling or turning is needed. */
void tgl_video_capture_picture(tgl_video *v, void *picture, const uint8_t *y, int stride_y, const uint8_t *uv, int stride_uv, int w, int h,
                               int rotation, int64_t now_ms);
int tgl_video_rtp(tgl_video *v, const tgl_rtp_packet *p, int64_t now_ms);     /* 1: the packet was video */
void tgl_video_rtcp(tgl_video *v, const uint8_t *p, size_t n, int64_t now_ms);
/* Sends what is due (frames at a paced rate, feedback, reports) and runs the governor. audio_trouble: the voice is suffering,
 * 1 from the network (rates go down, video pauses and returns), 2 from this phone's CPU (the governor's steps).
 * sender_ssrc: used in reports while we send no video. Call every few milliseconds. */
void tgl_video_pump(tgl_video *v, tgl_callnet *net, uint32_t sender_ssrc, int64_t now_ms, int audio_trouble, int rtt_ms);
void tgl_video_work(tgl_video *v);                      /* threads = 0 only */
/* 1 when a picture newer than *serial is available (serial updated). */
int tgl_video_frame_get(tgl_video *v, unsigned *serial, tgl_video_frame *f);
void tgl_video_frame_release(tgl_video *v, tgl_video_frame *f);     /* only needed when f->picture is set */
void tgl_video_stats_get(tgl_video *v, tgl_video_stats *s);
/* NV12 to I420 with centre crop to the target shape and a turn of 0 / 90 / 180 / 270 (dw x dh is the size AFTER the turn, even). */
void tgl_video_scale_nv12(const uint8_t *y, int sy, const uint8_t *uv, int suv, int w, int h, int rotation, uint8_t *dst, int dw, int dh);
/* The same, NV12 out. */
void tgl_video_scale_nv12_nv12(const uint8_t *y, int sy, const uint8_t *uv, int suv, int w, int h, int rotation,
                               uint8_t *dy, int dsy, uint8_t *duv, int dsuv, int dw, int dh);
#endif
