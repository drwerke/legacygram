/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_video.h"
#include "tgl_crypto.h"
#include "tgl_mp4.h"
#include "tgl_rtcp.h"
#include "tgl_swdec.h"
#include "tgl_vp8rtp.h"
#include <vpx/vp8cx.h>
#include <vpx/vp8dx.h>
#include <vpx/vpx_decoder.h>
#include <vpx/vpx_encoder.h>
#include <pthread.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#ifdef __APPLE__
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <sched.h>
#endif

#define TXQ 256                      /* packets waiting for the pacer */
#define HIST 256                     /* packets kept for retransmission */
#define DECQ 12                      /* room for what arrives at once after a hold-up: decoding H.264 catches up in milliseconds */
#define DECQ_VP8 4                   /* VP8 does not catch up on these phones: more would only be delay */
#define BOTH_FPS 8                   /* one core, pictures both ways: what we send at most */
/* The network: a peer cannot be told to stop, only to use very little (REMB), so a pause is that plus no recovery traffic and no
 * decoding; after a while the least useful rate is allowed again and one key frame asked for. */
#define PEER_FLOOR_KBPS 80          /* under this a key frame of a large picture hardly ever gets through */
#define PEER_PAUSE_KBPS 30
#define PAUSE_FIRST_MS 6000
#define PAUSE_MAX_MS 30000
#define PROBE_MS 8000
#define NO_PICTURE_MS 8000          /* packets keep coming and no whole picture for this long */
#define PLI_FIRST_MS 500
#define PLI_MAX_MS 4000             /* an unanswered request is repeated ever less often: each key frame floods a weak link */
enum { RX_ON = 0, RX_PAUSED, RX_PROBING };
#define MAX_DIM 1920
#define MAX_AREA (1280 * 720)        /* a peer's picture larger than this is refused: no phone here could show it */
#define HW_TRIES 3                   /* failures in a row before the encoder gives up its place to VP8 */
#define HW_DEC_TRIES 5
#define SOFT_MBS (MAX_AREA / 256 + MAX_AREA / 4096)    /* what the CPU decoder is allowed to allocate for */
#define ENC_OUT (300 * 1024)

/* What each class of phone may start with: the picture it sends, and the bit rate it lets the peer use (REMB). */
static const struct { int w, h, fps, kbps, peer_kbps; } CLASS[3] = {
    { 160, 120, 6, 90, 220 },        /* iPhone 3GS: its one core spends over 200 ms on a picture of 240x180 */
    { 320, 240, 15, 280, 350 },      /* iPhone 4 */
    { 480, 360, 18, 600, 800 },      /* A5 and later */
};
/* The same with the hardware codec, which costs a tenth: what limits here is the network. */
static const struct { int w, h, fps, kbps, peer_kbps; } HW[3] = {
    { 320, 240, 12, 250, 400 },
    { 480, 360, 18, 500, 900 },
    { 640, 480, 20, 900, 1500 },
};
/* The governor's steps: percent of size, frame rate and bit rate, and of the peer's allowance. */
static const struct { int size, fps, kbps, peer; } STEP[TGL_VIDEO_LEVEL_OFF] = { { 100, 100, 100, 100 }, { 100, 75, 70, 80 }, { 75, 65, 50, 60 }, { 50, 60, 30, 40 } };

typedef struct { uint16_t len; uint16_t seq; uint32_t ts; uint8_t marker, rotation, used; uint8_t data[TGL_VP8_MAX_PAYLOAD]; } pkt;
typedef struct { uint8_t *p; size_t n; int key, rotation, h264; } encframe;
/* p: I420. nat: a platform picture to show or encode (one reference held). pool: our own picture to scale into. */
typedef struct { uint8_t *p; size_t cap; int w, h, rotation; void *nat, *pool; int pool_w, pool_h; } picture;

struct tgl_video {
    /* for the life of the object: the picture buffers are reused, because the renderer and the camera may still be looking at them */
    tgl_video_opts o;
    pthread_mutex_t mu;
    pthread_cond_t enc_cv, dec_cv;
    picture raw[3];                  /* camera -> encoder: being filled, waiting, being encoded */
    picture out[3];                  /* decoder -> renderer: being written, ready, on screen */
    int raw_fill, raw_wait, raw_work, out_back, out_ready, out_front;
    unsigned serial;                 /* grows with every decoded picture, over all calls */
    tgl_vp8rx *rxbuf;
    uint8_t *popbuf;                 /* deliver_frames: one frame; made once, not a hundred times a second */
    int hw_caps;                     /* TGL_VHW_*: what the hardware answered at the start of this call */
    int bg;                          /* in the background: no hardware (kept over calls) */
    unsigned bg_gen;                 /* grows when the sessions must be made anew */
    /* EVERYTHING below belongs to one call and is cleared as a whole by tgl_video_start */
    int active;
    pthread_t enc_th, dec_th; int enc_run, dec_run, quit;
    int has_tx, has_rx;
    tgl_video_tx_cfg tx; tgl_video_rx_cfg rx;
    /* send */
    int raw_have, raw_rot; int64_t raw_ms, last_taken_ms;
    uint32_t ts_base; uint16_t seq, rtx_seq; unsigned picture_id;
    int want_key; int64_t last_key_ms;
    pkt txq[TXQ]; int txq_head, txq_n;
    pkt hist[HIST];
    int64_t pace_ms; int pace_bytes;
    int net_kbps, peer_remb;
    unsigned rtx_window; int64_t rtx_window_ms;
    tgl_rtcp_tx txst;
    /* receive */
    tgl_rtcp_rx rxst;
    int rx_rot, have_cvo, peer_rot;
    encframe decq[DECQ]; int decq_head, decq_n;
    int need_key_dec;                /* the decoder failed: tell the reassembler */
    int64_t last_pli_ms, next_report_ms, last_pic_ms;
    int rx_scale;                    /* percent of the class allowance, from the loss of the incoming picture */
    int have_pic, receiving;
    /* the network */
    int net_bad, net_windows;
    int rx_state; int64_t rx_until, rx_pause_ms, rx_since, rx_rtp_ms, rx_good_ms; int lossy_secs;
    int64_t tx_until, tx_pause_ms;
    int pli_gap;
    /* governor */
    int level, off, tx_off, bad_windows, good_windows;
    int64_t gov_ms;
    unsigned win_tx, win_rx, win_overflow;
    int tx_fps_now, rx_fps_now;
    tgl_video_stats st;
    /* hardware */
    int tx_broken, rx_broken;        /* it kept failing: not used again in this call */
    int tx_fails, rx_fails;          /* in a row */
    int enc_open_hw, dec_open_hw;    /* a session exists (so that its thread is woken to close it) */
    int rx_codec;                    /* what the peer sends now */
};

/* CPU time of the calling thread. Not the wall clock: the codec threads run at low priority, and the time they spend waiting for the
 * voice or the screen is not load they cause. That they fall behind shows in the queue instead (win_overflow). */
int64_t tgl_thread_cpu_us(void)
{
#ifdef __APPLE__
    thread_basic_info_data_t t;
    mach_msg_type_number_t n = THREAD_BASIC_INFO_COUNT;
    if (thread_info(pthread_mach_thread_np(pthread_self()), THREAD_BASIC_INFO, (thread_info_t)&t, &n) != KERN_SUCCESS) return 0;
    return ((int64_t)t.user_time.seconds + t.system_time.seconds) * 1000000 + t.user_time.microseconds + t.system_time.microseconds;
#else
    struct timespec t;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
#endif
}
static int64_t timer_us(tgl_video *v) { return v->o.clock_us ? v->o.clock_us(v->o.clock_ctx) : tgl_thread_cpu_us(); }
static int ewma(int old, int x) { return old ? old + (x - old) / 8 : x; }

/* Only around libvpx, which takes tens of milliseconds a picture. Never while the lock is held or wanted: a thread of low priority that is
 * set aside with the lock makes the voice wait for it. H.264 costs a few milliseconds and runs at the normal priority: on the one core
 * of a 3GS a low one meant that it did not run for a second and then found its queue thrown away (call of 23 Dec 2026). */
static void low_priority(int low)
{
#ifndef __APPLE__
    (void)low;
#else
    struct sched_param sp;
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = low ? 20 : 31;          /* 31 is the default: the voice and the screen come first */
    (void)pthread_setschedparam(pthread_self(), SCHED_OTHER, &sp);
#endif
}

static int fit(picture *p, int w, int h)
{
    size_t need = (size_t)w * (size_t)h + 2 * (size_t)((w + 1) / 2) * (size_t)((h + 1) / 2);
    if (need > p->cap) {
        uint8_t *n = (uint8_t *)realloc(p->p, need);
        if (!n) return 0;
        p->p = n; p->cap = need;
    }
    p->w = w; p->h = h;
    return 1;
}

/* ------------------------------------------------------------------ targets */
/* What our picture goes out as. */
static int tx_codec(const tgl_video *v)
{
    if (!v->has_tx) return TGL_VIDEO_NONE;
    if (v->tx.h264 && v->o.hw && (v->hw_caps & TGL_VHW_ENC) && !v->tx_broken) return TGL_VIDEO_H264;
    return !v->tx.h264 || v->tx.vp8_pt ? TGL_VIDEO_VP8 : TGL_VIDEO_NONE;
}
static int tx_hw(const tgl_video *v) { return tx_codec(v) == TGL_VIDEO_H264; }
static int top_kbps(const tgl_video *v) { return tx_hw(v) ? HW[v->o.device_class].kbps : CLASS[v->o.device_class].kbps; }

static void send_size(const tgl_video *v, int *w, int *h, int *fps)
{
    int c = v->o.device_class, l = v->level < TGL_VIDEO_LEVEL_OFF ? v->level : TGL_VIDEO_LEVEL_OFF - 1;
    int hw = tx_hw(v);
    *w = ((hw ? HW[c].w : CLASS[c].w) * STEP[l].size / 100) & ~3;
    *h = ((hw ? HW[c].h : CLASS[c].h) * STEP[l].size / 100) & ~3;
    if (*w < 128) { *w = 128; *h = 96; }                  /* smaller is not worth looking at */
    *fps = (hw ? HW[c].fps : CLASS[c].fps) * STEP[l].fps / 100;
    if (*fps < 5) *fps = 5;
    if (v->o.cores <= 1 && v->receiving && *fps > BOTH_FPS) *fps = BOTH_FPS;
}

static int send_kbps(const tgl_video *v)
{
    int l = v->level < TGL_VIDEO_LEVEL_OFF ? v->level : TGL_VIDEO_LEVEL_OFF - 1;
    int k = top_kbps(v) * STEP[l].kbps / 100;
    if (v->net_kbps && v->net_kbps < k) k = v->net_kbps;
    if (v->peer_remb && v->peer_remb / 1000 < k) k = v->peer_remb / 1000;
    return k < 40 ? 40 : k;
}

static int allow_kbps(const tgl_video *v)
{
    int c = v->o.device_class, k;
    if (v->off || (v->rx_broken && v->rx_codec == TGL_VIDEO_H264)) return 30;
    k = (v->rx_codec == TGL_VIDEO_H264 && (v->hw_caps & TGL_VHW_DEC) ? HW[c].peer_kbps : CLASS[c].peer_kbps) * STEP[v->level].peer / 100 * v->rx_scale / 100;
    return k < PEER_FLOOR_KBPS ? PEER_FLOOR_KBPS : k;
}

/* ------------------------------------------------------------------ scaling */
/* out / out_stride / out_step per plane (y, u, v): step 2 writes the two chroma planes interleaved. */
static void scale(const uint8_t *sy, int ssy, const uint8_t *suv, int ssuv, int w, int h, int rot, uint8_t *const out[3],
                  const int out_stride[3], int out_step, int dw, int dh)
{
    int tw = rot == 90 || rot == 270 ? dh : dw, th = rot == 90 || rot == 270 ? dw : dh;     /* target in sensor orientation */
    int cw = w, ch = h, x0, y0, plane;
    if (w < 2 || h < 2 || dw < 2 || dh < 2) return;
    if ((int64_t)w * th > (int64_t)h * tw) cw = (int)((int64_t)h * tw / th); else ch = (int)((int64_t)w * th / tw);
    x0 = ((w - cw) / 2) & ~1; y0 = ((h - ch) / 2) & ~1;
    for (plane = 0; plane < 3; plane++) {
        int chroma = plane > 0, pw = chroma ? dw / 2 : dw, ph = chroma ? dh / 2 : dh;
        int ptw = chroma ? tw / 2 : tw, pth = chroma ? th / 2 : th, pcw = chroma ? cw / 2 : cw, pch = chroma ? ch / 2 : ch;
        int stride = chroma ? ssuv : ssy, step = chroma ? 2 : 1;
        const uint8_t *src = chroma ? suv + (y0 / 2) * ssuv + x0 + (plane - 1) : sy + y0 * ssy + x0;
        uint32_t fx, fy;
        int x, y, half;
        if (ptw < 1 || pth < 1 || pcw < 1 || pch < 1) continue;
        fx = (uint32_t)(((uint64_t)pcw << 16) / (uint32_t)ptw); fy = (uint32_t)(((uint64_t)pch << 16) / (uint32_t)pth);
        half = !chroma && fx >= (3u << 15) && fy >= (3u << 15);            /* shrinking by 1.5 or more: average 2 x 2 */
        if (rot != 90 && rot != 180 && rot != 270) {                       /* upright, the common case: no turning per pixel */
            int ds = chroma ? out_step : 1;
            for (y = 0; y < ph; y++) {
                uint8_t *dst = out[plane] + y * out_stride[plane];
                int py = (int)(((uint32_t)y * fy) >> 16);
                const uint8_t *row = src + py * stride;
                uint32_t at = 0;
                if (half && py + 1 < pch) {
                    for (x = 0; x < pw; x++, at += fx) {
                        const uint8_t *p = row + (at >> 16);
                        *dst++ = (int)(at >> 16) + 1 < pcw ? (uint8_t)((p[0] + p[1] + p[stride] + p[stride + 1] + 2) >> 2) : *p;
                    }
                } else for (x = 0; x < pw; x++, at += fx, dst += ds) *dst = row[(at >> 16) * (uint32_t)step];
            }
            continue;
        }
        for (y = 0; y < ph; y++) {
            uint8_t *dst = out[plane] + y * out_stride[plane];
            int ds = chroma ? out_step : 1;
            for (x = 0; x < pw; x++) {
                int u, t, px, py;
                const uint8_t *p;
                switch (rot) {
                case 90: u = y; t = pth - 1 - x; break;
                case 180: u = ptw - 1 - x; t = pth - 1 - y; break;
                case 270: u = ptw - 1 - y; t = x; break;
                default: u = x; t = y; break;
                }
                px = (int)(((uint32_t)u * fx) >> 16); py = (int)(((uint32_t)t * fy) >> 16);
                p = src + py * stride + px * step;
                if (half && px + 1 < pcw && py + 1 < pch) *dst = (uint8_t)((p[0] + p[step] + p[stride] + p[stride + step] + 2) >> 2);
                else *dst = *p;
                dst += ds;
            }
        }
    }
}

void tgl_video_scale_nv12(const uint8_t *y, int sy, const uint8_t *uv, int suv, int w, int h, int rot, uint8_t *dst, int dw, int dh)
{
    uint8_t *out[3];
    int stride[3];
    out[0] = dst; out[1] = dst + (size_t)dw * (size_t)dh; out[2] = out[1] + (size_t)(dw / 2) * (size_t)(dh / 2);
    stride[0] = dw; stride[1] = stride[2] = dw / 2;
    scale(y, sy, uv, suv, w, h, rot, out, stride, 1, dw, dh);
}

void tgl_video_scale_nv12_nv12(const uint8_t *y, int sy, const uint8_t *uv, int suv, int w, int h, int rot,
                               uint8_t *dy, int dsy, uint8_t *duv, int dsuv, int dw, int dh)
{
    uint8_t *out[3];
    int stride[3];
    out[0] = dy; out[1] = duv; out[2] = duv + 1;
    stride[0] = dsy; stride[1] = stride[2] = dsuv;
    scale(y, sy, uv, suv, w, h, rot, out, stride, 2, dw, dh);
}

/* ------------------------------------------------------------------ camera */
static void drop_picture(tgl_video *v, picture *p)
{
    if (p->nat) v->o.hw->pic_release(p->nat);
    p->nat = NULL;
}

/* A hardware picture of the send size holding the camera frame: the camera's own buffer when nothing has to change. */
static void *picture_for(tgl_video *v, picture *slot, void *cam, const uint8_t *y, int sy, const uint8_t *uv, int suv,
                         int w, int h, int turn, int dw, int dh)
{
    const tgl_vhw *hw = v->o.hw;
    uint8_t *py, *puv;
    int psy, psuv, pw, ph;
    if (cam && !turn && w == dw && h == dh) return hw->pic_retain(cam);
    if (!slot->pool || slot->pool_w != dw || slot->pool_h != dh) {
        if (slot->pool) hw->pic_release(slot->pool);
        slot->pool = hw->pic_new(hw->ctx, dw, dh);
        slot->pool_w = dw; slot->pool_h = dh;
    }
    if (!slot->pool || !hw->pic_map(slot->pool, 1, &py, &psy, &puv, &psuv, &pw, &ph)) return NULL;
    if (pw >= dw && ph >= dh) tgl_video_scale_nv12_nv12(y, sy, uv, suv, w, h, turn, py, psy, puv, psuv, dw, dh);
    hw->pic_unmap(slot->pool, 1);
    return hw->pic_retain(slot->pool);
}

void tgl_video_capture_picture(tgl_video *v, void *cam, const uint8_t *y, int sy, const uint8_t *uv, int suv, int w, int h, int rotation, int64_t now)
{
    int dw, dh, fps, turn, fill, hw;
    void *nat = NULL;
    if (!v || !y || !uv || w < 16 || h < 16 || w > MAX_DIM || h > MAX_DIM) return;
    rotation = rotation == 90 || rotation == 180 || rotation == 270 ? rotation : 0;
    pthread_mutex_lock(&v->mu);
    v->st.camera++;
    send_size(v, &dw, &dh, &fps);
    if (!v->active || tx_codec(v) == TGL_VIDEO_NONE || v->off || v->tx_off || v->tx_until || v->bg ||
        (v->last_taken_ms && now - v->last_taken_ms < 1000 / fps - 5)) { pthread_mutex_unlock(&v->mu); return; }
    /* the next one is due from when this one was, so that a camera of 12 a second gives 8 and not 6 */
    v->last_taken_ms = v->last_taken_ms && now - v->last_taken_ms < 2000 / fps ? v->last_taken_ms + 1000 / fps : now;
    v->st.taken++;
    turn = v->tx.cvo_id ? 0 : rotation;
    hw = tx_hw(v);
    fill = v->raw_fill;
    pthread_mutex_unlock(&v->mu);
    if (turn == 90 || turn == 270) { int t = dw; dw = dh; dh = t; }
    if (hw) {
        nat = picture_for(v, &v->raw[fill], cam, y, sy, uv, suv, w, h, turn, dw, dh);
        if (!nat) return;
        v->raw[fill].w = dw; v->raw[fill].h = dh;
    } else {
        if (!fit(&v->raw[fill], dw, dh)) return;
        tgl_video_scale_nv12(y, sy, uv, suv, w, h, turn, v->raw[fill].p, dw, dh);
    }
    v->raw[fill].rotation = turn ? 0 : rotation;
    pthread_mutex_lock(&v->mu);
    if (v->o.hw) { drop_picture(v, &v->raw[fill]); v->raw[fill].nat = nat; }
    if (v->raw_have) v->st.frames_dropped++;                     /* the encoder is still busy: the newer picture wins */
    v->raw_fill = v->raw_wait; v->raw_wait = fill; v->raw_have = 1; v->raw_ms = now;
    if (v->o.hw) drop_picture(v, &v->raw[v->raw_fill]);          /* a camera buffer is not kept longer than needed */
    pthread_cond_signal(&v->enc_cv);
    pthread_mutex_unlock(&v->mu);
}

void tgl_video_capture(tgl_video *v, const uint8_t *y, int sy, const uint8_t *uv, int suv, int w, int h, int rotation, int64_t now)
{
    tgl_video_capture_picture(v, NULL, y, sy, uv, suv, w, h, rotation, now);
}

/* ------------------------------------------------------------------ encoder */
typedef struct {
    vpx_codec_ctx_t c; vpx_codec_enc_cfg_t cfg; int open, w, h, kbps; int64_t pts;
    void *hw; int hw_w, hw_h, hw_kbps; unsigned gen; uint8_t *out; tgl_h264_params ps;     /* the hardware session */
} encoder;

static void enc_close(encoder *e) { if (e->open) vpx_codec_destroy(&e->c); e->open = 0; }

static void hw_enc_close(tgl_video *v, encoder *e)
{
    if (!e->hw) return;
    v->o.hw->enc_free(e->hw);
    e->hw = NULL;
    free(e->out); e->out = NULL;
    memset(&e->ps, 0, sizeof e->ps);
}
/* With the lock: should a hardware encoder exist now? */
static int enc_wanted(const tgl_video *v) { return v->active && tx_hw(v) && !v->off && !v->tx_off && !v->bg; }

static int64_t wall_us(void)
{
#ifdef __APPLE__
    static mach_timebase_info_data_t tb;
    if (!tb.denom) mach_timebase_info(&tb);
    {
        uint64_t t = mach_absolute_time();       /* t * numer may not fit in 64 bits */
        return (int64_t)((t / tb.denom * tb.numer + t % tb.denom * tb.numer / tb.denom) / 1000u);
    }
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
#endif
}

/* The hardware encoder failed. It is made anew for the next picture; after HW_TRIES in a row VP8 takes its place. */
static void enc_failed(tgl_video *v)
{
    pthread_mutex_lock(&v->mu);
    if (!v->bg) {                                   /* in the background the system takes it away: not a fault */
        v->st.hw_errors++; v->want_key = 1;
        if (++v->tx_fails >= HW_TRIES && !v->tx_broken) {
            int i;
            v->tx_broken = 1; v->st.fallbacks++; v->txq_n = 0;
            for (i = 0; i < HIST; i++) v->hist[i].used = 0;
            v->net_kbps = top_kbps(v) * 3 / 4; v->st.enc_us = v->st.enc_wall_us = 0;
        }
    }
    pthread_mutex_unlock(&v->mu);
}

/* Queue space for a frame of `need` packets (with the lock): the network cannot keep up, so drop it all and start over. */
static int tx_room(tgl_video *v, int need)
{
    if (v->txq_n + need <= TXQ) return 1;
    v->st.frames_dropped++; v->txq_n = 0; v->want_key = 1;
    return 0;
}

static void encode_hw(tgl_video *v, encoder *e, picture *p, void *nat, int kbps, int fps, int force, uint32_t ts)
{
    const tgl_vhw *hw = v->o.hw;
    size_t n = 0;
    int64_t t0 = timer_us(v), w0 = wall_us();
    int idr, rot = p->rotation;
    if (!nat) return;
    if (e->hw && (e->hw_w != p->w || e->hw_h != p->h)) hw_enc_close(v, e);
    if (!e->hw) {
        e->hw = hw->enc_new(hw->ctx, p->w, p->h, fps, kbps);
        if (!e->hw) { enc_failed(v); return; }
        e->out = (uint8_t *)malloc(ENC_OUT);
        e->hw_w = p->w; e->hw_h = p->h; e->hw_kbps = kbps; force = 1;
        if (!e->out) { hw_enc_close(v, e); return; }
    } else if (kbps * 10 > e->hw_kbps * 11 || kbps * 11 < e->hw_kbps * 10) {
        hw->enc_rate(e->hw, kbps);
        e->hw_kbps = kbps;
    }
    if (hw->enc_encode(e->hw, nat, force, e->out, ENC_OUT, &n, &e->ps) != 0) { hw_enc_close(v, e); enc_failed(v); return; }
    idr = n && tgl_h264_is_idr(e->out, n);
    pthread_mutex_lock(&v->mu);
    v->tx_fails = 0;
    if (force && n && !idr) v->want_key = 1;                   /* a key picture was asked for and did not come */
    if (n && tx_hw(v)) {
        tgl_h264_pk pk;
        int need = tgl_h264_pk_init(&pk, e->out, n, 4, &e->ps, TGL_VP8_MAX_PAYLOAD), last = 0;
        if (need > 0 && tx_room(v, need)) {
            while (!last) {
                pkt *q = &v->txq[(v->txq_head + v->txq_n) % TXQ];
                size_t len = tgl_h264_pk_next(&pk, q->data, TGL_VP8_MAX_PAYLOAD, &last);
                if (!len) break;
                q->len = (uint16_t)len; q->seq = v->seq++; q->ts = ts; q->marker = (uint8_t)last; q->rotation = (uint8_t)(rot / 90); q->used = 1;
                v->txq_n++;
            }
            v->st.frames_out++; v->win_tx++; v->st.tx_w = p->w; v->st.tx_h = p->h;
            if (idr) v->st.keys_tx++;
        }
    }
    v->st.enc_us = ewma(v->st.enc_us, (int)(timer_us(v) - t0));
    v->st.enc_wall_us = ewma(v->st.enc_wall_us, (int)(wall_us() - w0));
    pthread_mutex_unlock(&v->mu);
}

static int enc_open(encoder *e, int w, int h, int kbps, int fps)
{
    enc_close(e);
    if (vpx_codec_enc_config_default(vpx_codec_vp8_cx(), &e->cfg, 0) != VPX_CODEC_OK) return 0;
    e->cfg.g_w = (unsigned)w; e->cfg.g_h = (unsigned)h;
    e->cfg.g_timebase.num = 1; e->cfg.g_timebase.den = 1000;
    e->cfg.g_threads = 1; e->cfg.g_lag_in_frames = 0; e->cfg.g_error_resilient = 0;
    e->cfg.rc_end_usage = VPX_CBR; e->cfg.rc_target_bitrate = (unsigned)kbps;
    e->cfg.rc_min_quantizer = 4; e->cfg.rc_max_quantizer = 56;
    e->cfg.rc_undershoot_pct = 100; e->cfg.rc_overshoot_pct = 15;
    e->cfg.rc_buf_sz = 1000; e->cfg.rc_buf_initial_sz = 500; e->cfg.rc_buf_optimal_sz = 600;
    e->cfg.rc_dropframe_thresh = 30;
    e->cfg.kf_mode = VPX_KF_AUTO; e->cfg.kf_min_dist = 0; e->cfg.kf_max_dist = (unsigned)fps * 60;   /* key frames on demand (PLI) */
    if (vpx_codec_enc_init(&e->c, vpx_codec_vp8_cx(), &e->cfg, 0) != VPX_CODEC_OK) return 0;
    e->open = 1; e->w = w; e->h = h; e->kbps = kbps; e->pts = 0;
    (void)vpx_codec_control(&e->c, VP8E_SET_CPUUSED, -12);        /* the fastest realtime setting */
    (void)vpx_codec_control(&e->c, VP8E_SET_STATIC_THRESHOLD, 1);
    (void)vpx_codec_control(&e->c, VP8E_SET_MAX_INTRA_BITRATE_PCT, 300);
    return 1;
}

/* One waiting camera picture: encode, cut into packets. Called without the lock; returns 0 when there was nothing to do. */
static int encode_one(tgl_video *v, encoder *e)
{
    picture *p;
    vpx_image_t img;
    const vpx_codec_cx_pkt_t *cx;
    vpx_codec_iter_t it = NULL;
    int work, kbps, fps, dw, dh, force, rot, produced = 0;
    int64_t ms, t0;
    int use_hw;
    void *nat = NULL;
    uint32_t ts;
    pthread_mutex_lock(&v->mu);
    if (e->hw && (!enc_wanted(v) || e->gen != v->bg_gen)) {
        pthread_mutex_unlock(&v->mu);
        hw_enc_close(v, e);
        pthread_mutex_lock(&v->mu);
        v->enc_open_hw = 0;
    }
    if (!v->raw_have || tx_codec(v) == TGL_VIDEO_NONE || v->off || v->tx_off || v->tx_until || v->bg) { v->raw_have = 0; pthread_mutex_unlock(&v->mu); return 0; }
    use_hw = tx_hw(v);
    e->gen = v->bg_gen; v->enc_open_hw = use_hw;
    work = v->raw_wait; v->raw_wait = v->raw_work; v->raw_work = work; v->raw_have = 0;
    send_size(v, &dw, &dh, &fps);
    kbps = send_kbps(v);
    ms = v->raw_ms; force = v->want_key; v->want_key = 0;
    ts = v->ts_base + (uint32_t)(ms * 90);
    p = &v->raw[work];
    if (v->o.hw) { nat = p->nat; p->nat = NULL; }
    pthread_mutex_unlock(&v->mu);
    if (use_hw) {
        encode_hw(v, e, p, nat, kbps, fps, force, ts);
        if (nat) v->o.hw->pic_release(nat);
        return 1;
    }
    if (nat) v->o.hw->pic_release(nat);
    if (!p->p || p->cap < (size_t)p->w * (size_t)p->h * 3 / 2) return 1;    /* a picture taken before the way back to VP8 */
    rot = p->rotation;
    t0 = timer_us(v);
    if (!e->open || e->w != p->w || e->h != p->h) { if (!enc_open(e, p->w, p->h, kbps, fps)) return 1; force = 1; }
    else if (kbps * 10 > e->kbps * 11 || kbps * 11 < e->kbps * 10) {
        e->cfg.rc_target_bitrate = (unsigned)kbps;
        if (vpx_codec_enc_config_set(&e->c, &e->cfg) == VPX_CODEC_OK) e->kbps = kbps;
    }
    if (!vpx_img_wrap(&img, VPX_IMG_FMT_I420, (unsigned)p->w, (unsigned)p->h, 1, p->p)) return 1;
    e->pts += 1000 / fps;
    {
        vpx_codec_err_t bad;
        low_priority(1);
        bad = vpx_codec_encode(&e->c, &img, e->pts, (unsigned long)(1000 / fps), force ? VPX_EFLAG_FORCE_KF : 0, VPX_DL_REALTIME);
        low_priority(0);
        if (bad != VPX_CODEC_OK) return 1;
    }
    while ((cx = vpx_codec_get_cx_data(&e->c, &it)) != NULL) {
        int idx, last = 0, need;
        if (cx->kind != VPX_CODEC_CX_FRAME_PKT || cx->data.frame.sz == 0 || cx->data.frame.sz > TGL_VP8_MAX_FRAME) continue;
        need = (int)(cx->data.frame.sz / (TGL_VP8_MAX_PAYLOAD - TGL_VP8_DESC) + 1);
        pthread_mutex_lock(&v->mu);
        if (tx_room(v, need)) {
            for (idx = 0; !last; idx++) {
                pkt *q = &v->txq[(v->txq_head + v->txq_n) % TXQ];
                size_t n = tgl_vp8_packetize((const uint8_t *)cx->data.frame.buf, cx->data.frame.sz, v->picture_id, idx, q->data, sizeof q->data, &last);
                if (!n) break;
                q->len = (uint16_t)n; q->seq = v->seq++; q->ts = ts; q->marker = (uint8_t)last; q->rotation = (uint8_t)(rot / 90); q->used = 1;
                v->txq_n++;
            }
            v->picture_id++; v->st.frames_out++; v->win_tx++; produced = 1;
            if (cx->data.frame.flags & VPX_FRAME_IS_KEY) v->st.keys_tx++;
        }
        pthread_mutex_unlock(&v->mu);
    }
    pthread_mutex_lock(&v->mu);
    if (produced) { v->st.tx_w = p->w; v->st.tx_h = p->h; }
    v->st.enc_us = ewma(v->st.enc_us, (int)(timer_us(v) - t0));
    pthread_mutex_unlock(&v->mu);
    return 1;
}

/* ------------------------------------------------------------------ decoder */
typedef struct {
    vpx_codec_ctx_t c; int open;
    void *hw; unsigned gen; int w, h; tgl_h264_params ps;                                  /* the hardware session */
    tgl_swdec *sw; tgl_swframe *sf;                                                        /* or the CPU one */
} decoder;

static void dec_close(decoder *d) { if (d->open) vpx_codec_destroy(&d->c); d->open = 0; }

static void hw_dec_close(tgl_video *v, decoder *d)
{
    if (d->sw) { tgl_swdec_close(d->sw); d->sw = NULL; tgl_swframe_free(d->sf); d->sf = NULL; }
    if (!d->hw) return;
    v->o.hw->dec_free(d->hw);
    d->hw = NULL;
}
static int dec_wanted(const tgl_video *v) { return v->active && v->has_rx && v->rx_codec == TGL_VIDEO_H264 && !v->off && !v->bg && !v->rx_broken; }

/* A picture came out: it becomes the one to show. With the lock. */
static void publish(tgl_video *v, int back, int w, int h)
{
    v->out_back = v->out_ready; v->out_ready = back; v->serial++; v->have_pic = 1;
    v->st.frames_in++; v->win_rx++; v->st.rx_w = w; v->st.rx_h = h;
}

/* One access unit for the hardware. The parameter sets travel apart (the session is made from them, and anew when they change). */
static void decode_hw(tgl_video *v, decoder *d, encframe *f, int back)
{
    const tgl_vhw *hw = v->o.hw;
    int64_t t0 = timer_us(v), w0 = wall_us();
    void *nat = NULL;
    int changed = 0, w = 0, h = 0, fault = 0;
    size_t n = tgl_h264_take_sets(f->p, f->n, &d->ps, &changed);
    if (changed) {
        hw_dec_close(v, d);
        if (d->ps.sps_n && (!tgl_h264_sps_size(d->ps.sps, (size_t)d->ps.sps_n, &d->w, &d->h) ||
                            d->w > MAX_DIM || d->h > MAX_DIM || d->w * d->h > MAX_AREA + MAX_AREA / 16)) {
            d->ps.sps_n = 0; goto lost;                        /* too large for this phone, or nonsense */
        }
    }
    if (!n) return;                                            /* only parameter sets */
    if (!(v->hw_caps & TGL_VHW_DEC)) {
        picture *o = &v->out[back];
        uint8_t *dst;
        int r, plane, y;
        if (!d->sw) {
            uint8_t avcc[2 * TGL_H264_MAX_SET + 16];
            size_t an = tgl_h264_avcc_build(&d->ps, avcc, sizeof avcc);
            if (!an || !tgl_h264_is_idr(f->p, n)) goto lost;
            d->sf = tgl_swframe_new();
            d->sw = d->sf ? tgl_swdec_open(avcc, an, SOFT_MBS) : NULL;
            if (!d->sw) { tgl_swframe_free(d->sf); d->sf = NULL; fault = 1; goto lost; }
        }
        r = tgl_swdec_send(d->sw, f->p, n, 0, TGL_PACE_ALL) == TGL_OK ? tgl_swdec_receive(d->sw, d->sf) : -1;
        if (r < 0) { hw_dec_close(v, d); fault = 1; goto lost; }
        if (!r) return;
        if (d->sf->width > MAX_DIM || d->sf->height > MAX_DIM || !fit(o, d->sf->width, d->sf->height)) goto lost;
        drop_picture(v, o);
        for (dst = o->p, plane = 0; plane < 3; plane++) {
            int pw = plane ? (o->w + 1) / 2 : o->w, ph = plane ? (o->h + 1) / 2 : o->h;
            for (y = 0; y < ph; y++) { memcpy(dst, d->sf->plane[plane] + y * d->sf->stride[plane], (size_t)pw); dst += pw; }
        }
        o->rotation = f->rotation;
        w = o->w; h = o->h;
        goto shown;
    }
    if (!d->hw) {
        uint8_t avcc[2 * TGL_H264_MAX_SET + 16];
        size_t an = tgl_h264_avcc_build(&d->ps, avcc, sizeof avcc);
        if (!an || !tgl_h264_is_idr(f->p, n)) goto lost;       /* a session starts at a key picture */
        d->hw = hw->dec_new(hw->ctx, avcc, an, d->w, d->h);
        if (!d->hw) { fault = 1; goto lost; }
    }
    if (hw->dec_decode(d->hw, f->p, n, &nat) != 0) { hw_dec_close(v, d); fault = 1; goto lost; }
    if (!nat) return;
    {
        picture *o = &v->out[back];
        drop_picture(v, o);                                    /* the back slot is nobody else's */
        o->nat = nat; o->w = d->w; o->h = d->h; o->rotation = f->rotation;
        w = o->w; h = o->h;
    }
shown:
    pthread_mutex_lock(&v->mu);
    v->rx_fails = 0;
    publish(v, back, w, h);
    v->st.dec_us = ewma(v->st.dec_us, (int)(timer_us(v) - t0));
    v->st.dec_wall_us = ewma(v->st.dec_wall_us, (int)(wall_us() - w0));
    pthread_mutex_unlock(&v->mu);
    return;
lost:
    pthread_mutex_lock(&v->mu);
    if (!v->bg) {
        v->need_key_dec = 1; v->st.frames_dropped++;
        if (fault) {
            v->st.hw_errors++;
            if (++v->rx_fails >= HW_DEC_TRIES && !v->rx_broken) { v->rx_broken = 1; v->st.fallbacks++; }
        }
    }
    pthread_mutex_unlock(&v->mu);
}

static int decode_one(tgl_video *v, decoder *d)
{
    encframe f;
    vpx_codec_iter_t it = NULL;
    vpx_image_t *img;
    int w = 0, h = 0, ok = 0, back, y;
    int64_t t0;
    pthread_mutex_lock(&v->mu);
    if ((d->hw || d->sw) && (!dec_wanted(v) || d->gen != v->bg_gen)) {
        pthread_mutex_unlock(&v->mu);
        hw_dec_close(v, d);
        pthread_mutex_lock(&v->mu);
        v->dec_open_hw = 0;
    }
    if (!v->decq_n) { pthread_mutex_unlock(&v->mu); return 0; }
    f = v->decq[v->decq_head]; v->decq[v->decq_head].p = NULL;
    v->decq_head = (v->decq_head + 1) % DECQ; v->decq_n--;
    back = v->out_back;
    if (f.h264) {
        int go = dec_wanted(v);
        d->gen = v->bg_gen; v->dec_open_hw = go;
        pthread_mutex_unlock(&v->mu);
        dec_close(d);
        if (go) decode_hw(v, d, &f, back);
        free(f.p);
        return 1;
    }
    v->dec_open_hw = 0;
    pthread_mutex_unlock(&v->mu);
    if (v->o.hw) { hw_dec_close(v, d); drop_picture(v, &v->out[back]); }
    t0 = timer_us(v);
    if (tgl_vp8_keyframe(f.p, f.n, &w, &h) && (w < 1 || h < 1 || w > MAX_DIM || h > MAX_DIM || w * h > MAX_AREA)) goto bad;
    if (!d->open) {
        vpx_codec_dec_cfg_t cfg;
        memset(&cfg, 0, sizeof cfg);
        cfg.threads = 1;
        if (!f.key || vpx_codec_dec_init(&d->c, vpx_codec_vp8_dx(), &cfg, 0) != VPX_CODEC_OK) goto bad;
        d->open = 1;
    }
    {
        vpx_codec_err_t bad;
        low_priority(1);
        bad = vpx_codec_decode(&d->c, f.p, (unsigned)f.n, NULL, 0);
        low_priority(0);
        if (bad != VPX_CODEC_OK) { dec_close(d); goto bad; }
    }
    while ((img = vpx_codec_get_frame(&d->c, &it)) != NULL) {
        picture *o = &v->out[back];
        uint8_t *dst;
        int plane;
        if (img->fmt != VPX_IMG_FMT_I420 || img->d_w < 2 || img->d_h < 2 || img->d_w > MAX_DIM || img->d_h > MAX_DIM) continue;
        if (!fit(o, (int)img->d_w, (int)img->d_h)) continue;
        dst = o->p;
        for (plane = 0; plane < 3; plane++) {
            int pw = plane ? (o->w + 1) / 2 : o->w, ph = plane ? (o->h + 1) / 2 : o->h;
            for (y = 0; y < ph; y++) { memcpy(dst, img->planes[plane] + y * img->stride[plane], (size_t)pw); dst += pw; }
        }
        o->rotation = f.rotation;
        ok = 1;
    }
    free(f.p);
    pthread_mutex_lock(&v->mu);
    if (ok) {
        publish(v, back, v->out[back].w, v->out[back].h);
    }
    v->st.dec_us = ewma(v->st.dec_us, (int)(timer_us(v) - t0));
    pthread_mutex_unlock(&v->mu);
    return 1;
bad:
    free(f.p);
    pthread_mutex_lock(&v->mu);
    v->need_key_dec = 1; v->st.frames_dropped++;
    pthread_mutex_unlock(&v->mu);
    return 1;
}

static void *enc_main(void *arg)
{
    tgl_video *v = (tgl_video *)arg;
    encoder e;
    memset(&e, 0, sizeof e);
    pthread_mutex_lock(&v->mu);
    while (!v->quit) {
        if (!v->raw_have && !(e.hw && (!enc_wanted(v) || e.gen != v->bg_gen))) { pthread_cond_wait(&v->enc_cv, &v->mu); continue; }
        pthread_mutex_unlock(&v->mu);
        (void)encode_one(v, &e);
        pthread_mutex_lock(&v->mu);
    }
    pthread_mutex_unlock(&v->mu);
    enc_close(&e);
    hw_enc_close(v, &e);
    return NULL;
}

static void *dec_main(void *arg)
{
    tgl_video *v = (tgl_video *)arg;
    decoder d;
    memset(&d, 0, sizeof d);
    pthread_mutex_lock(&v->mu);
    while (!v->quit) {
        if (!v->decq_n && !((d.hw || d.sw) && (!dec_wanted(v) || d.gen != v->bg_gen))) { pthread_cond_wait(&v->dec_cv, &v->mu); continue; }
        pthread_mutex_unlock(&v->mu);
        (void)decode_one(v, &d);
        pthread_mutex_lock(&v->mu);
    }
    pthread_mutex_unlock(&v->mu);
    dec_close(&d);
    hw_dec_close(v, &d);
    return NULL;
}

/* threads = 0: the codecs live in the object's test slots */
typedef struct { encoder e; decoder d; } inline_codecs;
struct tgl_video_box { struct tgl_video v; inline_codecs c; };

void tgl_video_work(tgl_video *v)
{
    struct tgl_video_box *b = (struct tgl_video_box *)v;
    if (!v || v->o.threads || !v->active) return;
    (void)encode_one(v, &b->c.e);
    while (decode_one(v, &b->c.d)) { }
}

static void start_thread(tgl_video *v, pthread_t *th, int *run, void *(*fn)(void *))
{
    pthread_attr_t at;
    if (*run || !v->o.threads) return;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 512 * 1024);
    if (pthread_create(th, &at, fn, v) == 0) *run = 1;
    pthread_attr_destroy(&at);
}

/* ------------------------------------------------------------------ life cycle */
tgl_video *tgl_video_new(const tgl_video_opts *o)
{
    struct tgl_video_box *b = (struct tgl_video_box *)calloc(1, sizeof *b);
    tgl_video *v;
    if (!b) return NULL;
    v = &b->v;
    if (o) v->o = *o;
    if (v->o.device_class < 0) v->o.device_class = 0;
    if (v->o.device_class > 2) v->o.device_class = 2;
    v->rxbuf = tgl_vp8rx_new();
    if (!v->rxbuf) { free(b); return NULL; }
    pthread_mutex_init(&v->mu, NULL);
    pthread_cond_init(&v->enc_cv, NULL);
    pthread_cond_init(&v->dec_cv, NULL);
    v->raw_fill = 0; v->raw_wait = 1; v->raw_work = 2; v->out_back = 0; v->out_ready = 1; v->out_front = 2;
    return v;
}

void tgl_video_free(tgl_video *v)
{
    int i;
    if (!v) return;
    tgl_video_stop(v);
    for (i = 0; i < 3; i++) {
        free(v->raw[i].p); free(v->out[i].p);
        if (v->o.hw) {
            drop_picture(v, &v->raw[i]); drop_picture(v, &v->out[i]);
            if (v->raw[i].pool) v->o.hw->pic_release(v->raw[i].pool);
        }
    }
    tgl_vp8rx_free(v->rxbuf);
    free(v->popbuf);
    pthread_mutex_destroy(&v->mu);
    pthread_cond_destroy(&v->enc_cv);
    pthread_cond_destroy(&v->dec_cv);
    free(v);                          /* the box starts with the object */
}

void tgl_video_stop(tgl_video *v)
{
    struct tgl_video_box *b = (struct tgl_video_box *)v;
    int i, e, d;
    if (!v) return;
    pthread_mutex_lock(&v->mu);
    v->active = 0; v->quit = 1;
    e = v->enc_run; d = v->dec_run;
    pthread_cond_broadcast(&v->enc_cv);
    pthread_cond_broadcast(&v->dec_cv);
    pthread_mutex_unlock(&v->mu);
    if (e) pthread_join(v->enc_th, NULL);
    if (d) pthread_join(v->dec_th, NULL);
    enc_close(&b->c.e); dec_close(&b->c.d);
    if (v->o.hw) { hw_enc_close(v, &b->c.e); hw_dec_close(v, &b->c.d); memset(&b->c.d.ps, 0, sizeof b->c.d.ps); }
    pthread_mutex_lock(&v->mu);
    v->enc_open_hw = v->dec_open_hw = 0;
    if (v->o.hw) for (i = 0; i < 3; i++) { drop_picture(v, &v->raw[i]); drop_picture(v, &v->out[i]); }
    v->enc_run = v->dec_run = 0; v->quit = 0; v->has_tx = v->has_rx = 0; v->raw_have = 0; v->have_pic = 0;
    for (i = 0; i < DECQ; i++) { free(v->decq[i].p); v->decq[i].p = NULL; }
    v->decq_n = v->decq_head = 0; v->txq_n = 0;
    pthread_mutex_unlock(&v->mu);
}

void tgl_video_start(tgl_video *v, int64_t now)
{
    int hw_caps;
    tgl_video_stop(v);
    hw_caps = v->o.hw ? v->o.hw->ready(v->o.hw->ctx) : 0;
    pthread_mutex_lock(&v->mu);
    v->hw_caps = hw_caps;
    memset((char *)v + offsetof(struct tgl_video, active), 0, sizeof *v - offsetof(struct tgl_video, active));
    v->active = 1;
    tgl_vp8rx_set_h264(v->rxbuf, 0);
    tgl_vp8rx_reset(v->rxbuf);
    if (tgl_random(&v->ts_base, sizeof v->ts_base) != TGL_OK) v->ts_base = 0;
    if (tgl_random(&v->seq, sizeof v->seq) != TGL_OK) v->seq = 0;
    v->seq &= 0x3FFF; v->rtx_seq = v->seq;
    v->want_key = 1; v->rx_scale = 100;
    v->net_kbps = CLASS[v->o.device_class].kbps * 3 / 4;       /* start a little low, climb on clean reports */
    v->rx_pause_ms = v->tx_pause_ms = PAUSE_FIRST_MS; v->pli_gap = PLI_FIRST_MS;
    v->gov_ms = now + 3000; v->next_report_ms = now + 1000;
    tgl_rtcp_rx_init(&v->rxst, 90000);
    pthread_mutex_unlock(&v->mu);
}

void tgl_video_set_tx(tgl_video *v, const tgl_video_tx_cfg *c)
{
    pthread_mutex_lock(&v->mu);
    if (!v->active) { pthread_mutex_unlock(&v->mu); return; }
    if (c) {
        int was = tx_codec(v), i;
        if (!v->has_tx || v->tx.ssrc != c->ssrc) { v->want_key = 1; memset(&v->txst, 0, sizeof v->txst); v->txq_n = 0; v->last_taken_ms = 0; }
        v->tx = *c; v->has_tx = 1;
        if (tx_codec(v) != was) {
            v->want_key = 1; v->txq_n = 0; v->raw_have = 0; v->tx_fails = 0; v->st.enc_us = v->st.enc_wall_us = 0;
            for (i = 0; i < HIST; i++) v->hist[i].used = 0;
            if (tx_hw(v)) v->net_kbps = top_kbps(v) * 3 / 4;
            else if (v->net_kbps > top_kbps(v)) v->net_kbps = top_kbps(v);
        }
    } else { v->has_tx = 0; v->tx_off = 0; v->raw_have = 0; v->txq_n = 0; v->peer_remb = 0; v->st.tx_w = v->st.tx_h = 0; }
    pthread_cond_broadcast(&v->enc_cv);
    pthread_mutex_unlock(&v->mu);
    if (c) start_thread(v, &v->enc_th, &v->enc_run, enc_main);
}

void tgl_video_set_rx(tgl_video *v, const tgl_video_rx_cfg *c)
{
    pthread_mutex_lock(&v->mu);
    if (!v->active) { pthread_mutex_unlock(&v->mu); return; }
    if (c) {
        if (!v->has_rx || v->rx.ssrc != c->ssrc) {
            tgl_vp8rx_reset(v->rxbuf);
            tgl_rtcp_rx_start(&v->rxst, c->ssrc);
            v->have_cvo = 0; v->rx_rot = 0; v->last_pic_ms = 0; v->rx_codec = TGL_VIDEO_NONE;
            v->rx_state = RX_ON; v->rx_since = v->rx_rtp_ms = 0; v->lossy_secs = 0; v->pli_gap = PLI_FIRST_MS;
        }
        v->rx = *c; v->has_rx = 1;
    } else { v->has_rx = 0; v->have_pic = 0; v->last_pic_ms = 0; }
    pthread_cond_broadcast(&v->dec_cv);
    pthread_mutex_unlock(&v->mu);
    if (c) start_thread(v, &v->dec_th, &v->dec_run, dec_main);
}

void tgl_video_retry(tgl_video *v)
{
    pthread_mutex_lock(&v->mu);
    if (v->tx_off && !v->off) { v->tx_off = 0; v->bad_windows = 0; v->want_key = 1; }
    if (v->off) { v->off = v->tx_off = 0; v->level = TGL_VIDEO_LEVEL_OFF - 2; v->bad_windows = v->good_windows = 0; v->want_key = 1; tgl_vp8rx_lose(v->rxbuf); }
    pthread_mutex_unlock(&v->mu);
}

int tgl_video_hw_usable(tgl_video *v, int receive)
{
    int r;
    pthread_mutex_lock(&v->mu);
    r = v->active && v->o.hw &&
        (receive ? ((v->hw_caps & TGL_VHW_DEC) || v->o.soft_h264) && !v->rx_broken : (v->hw_caps & TGL_VHW_ENC) && !v->tx_broken);
    pthread_mutex_unlock(&v->mu);
    return r;
}

static void flush_decq(tgl_video *v)
{
    int i;
    for (i = 0; i < DECQ; i++) { free(v->decq[i].p); v->decq[i].p = NULL; }
    v->decq_n = v->decq_head = 0;
}

void tgl_video_set_background(tgl_video *v, int background)
{
    if (!v) return;
    pthread_mutex_lock(&v->mu);
    background = background != 0;
    if (background != v->bg) {
        v->bg = background;
        if (v->o.hw) {
            v->tx_fails = v->rx_fails = 0;
            if (background) v->bg_gen++;                       /* every session is made anew */
            else {
                v->want_key = 1;
                if (v->rx_codec == TGL_VIDEO_H264) { tgl_vp8rx_lose(v->rxbuf); flush_decq(v); }
            }
            v->raw_have = 0;
        }
        pthread_cond_broadcast(&v->enc_cv);
        pthread_cond_broadcast(&v->dec_cv);
    }
    pthread_mutex_unlock(&v->mu);
}

void tgl_video_set_peer_rotation(tgl_video *v, int deg)
{
    pthread_mutex_lock(&v->mu);
    v->peer_rot = deg == 90 || deg == 180 || deg == 270 ? deg : 0;
    pthread_mutex_unlock(&v->mu);
}

/* ------------------------------------------------------------------ receive */
/* The orientation byte of the video-orientation extension (3GPP TS 26.114), one- or two-byte form (RFC 8285). -1: none. */
static int cvo_of(const tgl_rtp_packet *p, int id)
{
    size_t i = 0;
    int two = (p->ext_profile & 0xFFF0) == 0x1000;
    if (!id || !p->ext || (!two && p->ext_profile != 0xBEDE)) return -1;
    while (i < p->ext_n) {
        int e, len;
        if (p->ext[i] == 0) { i++; continue; }
        if (two) { if (i + 2 > p->ext_n) break; e = p->ext[i]; len = p->ext[i + 1]; i += 2; }
        else { e = p->ext[i] >> 4; len = (p->ext[i] & 15) + 1; i++; if (e == 15) break; }
        if (i + (size_t)len > p->ext_n) break;
        if (e == id && len >= 1) return p->ext[i] & 3;
        i += (size_t)len;
    }
    return -1;
}

/* The codec of a payload type of the media or retransmission stream, TGL_VIDEO_NONE for one we did not agree to. */
static int rx_codec_of(const tgl_video *v, int pt, int rtx)
{
    if (rtx ? v->rx.h264_rtx_pt && pt == v->rx.h264_rtx_pt : v->rx.h264_pt && pt == v->rx.h264_pt)
        return v->o.hw ? TGL_VIDEO_H264 : TGL_VIDEO_NONE;
    return pt == (rtx ? v->rx.rtx_pt : v->rx.pt) ? TGL_VIDEO_VP8 : TGL_VIDEO_NONE;
}

int tgl_video_rtp(tgl_video *v, const tgl_rtp_packet *p, int64_t now)
{
    uint16_t seq = p->seq;
    const uint8_t *d = p->payload;
    size_t n = p->payload_n;
    int r, codec;
    pthread_mutex_lock(&v->mu);
    if (!v->active || !v->has_rx) { pthread_mutex_unlock(&v->mu); return 0; }
    if (p->ssrc == v->rx.ssrc && (codec = rx_codec_of(v, p->pt, 0)) != TGL_VIDEO_NONE) {
        tgl_rtcp_rx_packet(&v->rxst, p->seq, p->ts, now);
        if (codec != v->rx_codec && p->payload_n) {                 /* the first picture, or the peer changed codec */
            v->rx_codec = codec;
            tgl_vp8rx_set_h264(v->rxbuf, codec == TGL_VIDEO_H264);
            flush_decq(v);
            v->st.dec_us = v->st.dec_wall_us = 0;
        }
    } else if (v->rx.rtx_ssrc && p->ssrc == v->rx.rtx_ssrc && (codec = rx_codec_of(v, p->pt, 1)) != TGL_VIDEO_NONE) {
        if (n < 2 || codec != v->rx_codec) { pthread_mutex_unlock(&v->mu); return 1; }    /* padding used to probe the bandwidth */
        seq = (uint16_t)((d[0] << 8) | d[1]); d += 2; n -= 2;
    } else {
        r = p->ssrc == v->rx.ssrc || (v->rx.rtx_ssrc && p->ssrc == v->rx.rtx_ssrc);
        pthread_mutex_unlock(&v->mu);
        return r;
    }
    r = cvo_of(p, v->rx.cvo_id);
    if (r >= 0) { v->rx_rot = r * 90; v->have_cvo = 1; }
    tgl_vp8rx_put(v->rxbuf, seq, p->ts, p->marker, d, n, now);
    if (p->ssrc == v->rx.ssrc) {                              /* after a silence of the sender the wait for a picture starts anew */
        if (!v->rx_since || now - v->rx_rtp_ms > 2000) v->rx_since = now;
        v->rx_rtp_ms = now;
    }
    pthread_mutex_unlock(&v->mu);
    return 1;
}

/* Complete frames go to the decoder's short queue. Called with the lock held. */
static void deliver_frames(tgl_video *v, int64_t now, int rtt)
{
    static const size_t CAP = TGL_VP8_MAX_FRAME;
    uint8_t *buf;
    int guard;
    if (!v->popbuf && !(v->popbuf = (uint8_t *)malloc(CAP))) return;
    buf = v->popbuf;
    if (v->need_key_dec) { v->need_key_dec = 0; tgl_vp8rx_lose(v->rxbuf); }
    for (guard = 0; guard < DECQ; guard++) {
        size_t n = 0;
        int key = 0;
        uint32_t ts;
        uint16_t last;
        encframe *f;
        if (!tgl_vp8rx_pop(v->rxbuf, now, rtt, buf, CAP, &n, &key, &ts, &last)) break;
        v->last_pic_ms = now;
        if (key) v->pli_gap = PLI_FIRST_MS;
        if (v->rx_state == RX_PROBING) { v->rx_state = RX_ON; v->rx_good_ms = now; v->rx_scale = 25; v->lossy_secs = 0; }
        if (v->rx_state == RX_PAUSED) { tgl_vp8rx_lose(v->rxbuf); continue; }
        if (v->off) continue;                                    /* video turned off: keep track of the stream, decode nothing */
        if (v->rx_codec == TGL_VIDEO_H264) {
            if (v->rx_broken) continue;
            if (v->bg) { tgl_vp8rx_lose(v->rxbuf); continue; }   /* a key frame is asked for on return */
        }
        if (key) v->st.keys_rx++;
        if (v->decq_n >= (v->rx_codec == TGL_VIDEO_H264 ? DECQ : DECQ_VP8)) {                                 /* the decoder is behind: throw the queue away, restart at a key frame */
            int i;
            for (i = 0; i < DECQ; i++) { free(v->decq[i].p); v->decq[i].p = NULL; }
            v->st.frames_dropped += (unsigned)v->decq_n; v->win_overflow++;
            v->decq_n = v->decq_head = 0;
            if (!key) { tgl_vp8rx_lose(v->rxbuf); v->st.frames_dropped++; continue; }
        }
        f = &v->decq[(v->decq_head + v->decq_n) % DECQ];
        f->p = (uint8_t *)malloc(n ? n : 1);
        if (!f->p) break;
        memcpy(f->p, buf, n);
        f->n = n; f->key = key; f->rotation = v->have_cvo ? v->rx_rot : v->peer_rot; f->h264 = v->rx_codec == TGL_VIDEO_H264;
        v->decq_n++;
        pthread_cond_signal(&v->dec_cv);
    }
}

/* ------------------------------------------------------------------ send */
static int send_one(tgl_video *v, tgl_callnet *net, const pkt *q, int64_t now, int again)
{
    uint8_t ext[4], buf[TGL_VP8_MAX_PAYLOAD + 2];
    size_t ext_n = 0;
    int rc;
    if (v->tx.cvo_id > 0 && v->tx.cvo_id < 15 && q->marker) { ext[0] = (uint8_t)(v->tx.cvo_id << 4); ext[1] = q->rotation; ext[2] = ext[3] = 0; ext_n = 4; }
    int fall = v->tx.h264 && !tx_hw(v);                            /* back on VP8 */
    int pt = fall ? v->tx.vp8_pt : v->tx.pt, rtx = fall ? (v->tx.vp8_rtx_pt ? v->tx.vp8_rtx_pt : -1) : v->tx.rtx_pt;
    if (again && rtx >= 0) {                              /* RTX (RFC 4588): the old number goes in front */
        buf[0] = (uint8_t)(q->seq >> 8); buf[1] = (uint8_t)q->seq;
        memcpy(buf + 2, q->data, q->len);
        rc = tgl_callnet_send_rtp_as(net, v->tx.rtx_ssrc, v->rtx_seq, buf, (size_t)q->len + 2, (uint8_t)rtx, q->ts, q->marker, ext_n ? ext : NULL, ext_n, now);
        if (rc == TGL_OK) v->rtx_seq++;
    } else {
        rc = tgl_callnet_send_rtp_as(net, v->tx.ssrc, q->seq, q->data, q->len, (uint8_t)pt, q->ts, q->marker, ext_n ? ext : NULL, ext_n, now);
        if (rc == TGL_OK && !again) { v->txst.packets++; v->txst.octets += q->len; v->txst.rtp_ts = q->ts; }
    }
    return rc;
}

/* A steady trickle at 1.5 times the target rate, so a key frame never floods the path the voice shares. */
static void pace(tgl_video *v, tgl_callnet *net, int64_t now)
{
    int budget, rate = send_kbps(v) * 3 / 2;
    if (!v->pace_ms || now - v->pace_ms > 200) v->pace_ms = now - 10;
    budget = v->pace_bytes + (int)((now - v->pace_ms) * rate / 8);
    v->pace_ms = now;
    if (budget > 4 * TGL_VP8_MAX_PAYLOAD) budget = 4 * TGL_VP8_MAX_PAYLOAD;
    while (v->txq_n && budget > 0) {
        pkt *q = &v->txq[v->txq_head];
        if (send_one(v, net, q, now, 0) != TGL_OK) break;
        budget -= q->len + 40;
        v->hist[q->seq % HIST] = *q;
        v->txq_head = (v->txq_head + 1) % TXQ;
        v->txq_n--;
    }
    v->pace_bytes = budget < 0 ? budget : (v->txq_n ? budget : 0);
}

void tgl_video_rtcp(tgl_video *v, const uint8_t *p, size_t n, int64_t now)
{
    tgl_rtcp_info in;
    tgl_rtcp_fb fb;
    int i;
    pthread_mutex_lock(&v->mu);
    if (!v->active) { pthread_mutex_unlock(&v->mu); return; }
    if (v->has_rx && tgl_rtcp_parse(p, n, 0, &in) == TGL_OK && in.have_sr && in.sr_ssrc == v->rx.ssrc) { v->rxst.lsr = in.sr_mid32; v->rxst.lsr_at_ms = now; }
    if (v->has_tx && tgl_rtcp_parse_fb(p, n, v->tx.ssrc, &fb) == TGL_OK) {
        if (fb.remb_bps) v->peer_remb = fb.remb_bps > 100000000u ? 100000000 : (int)fb.remb_bps;
        if (fb.have_report) {                                      /* loss on our picture: back off, climb again slowly */
            int max = top_kbps(v);
            if (fb.fraction_lost > 25) v->net_kbps = v->net_kbps * 85 / 100;
            else if (fb.fraction_lost < 6) v->net_kbps = v->net_kbps * 108 / 100 + 1;
            if (v->net_kbps < 40) v->net_kbps = 40;
            if (v->net_kbps > max) v->net_kbps = max;
        }
        if (fb.key_request) {
            v->st.pli_in++;
            if (now - v->last_key_ms >= 1000) { v->want_key = 1; v->last_key_ms = now; }
        }
        if (now - v->rtx_window_ms >= 1000) { v->rtx_window_ms = now; v->rtx_window = 0; }
        for (i = 0; i < fb.nnack; i++) {
            pkt *q = &v->hist[fb.nack[i] % HIST];
            v->st.nack_in++;
            if (q->used && q->seq == fb.nack[i] && v->rtx_window < 100) { q->used = 2; v->rtx_window++; }   /* resent by the next pump */
        }
    }
    pthread_mutex_unlock(&v->mu);
}

/* Every two seconds: is the CPU keeping up, is the voice well? Two bad windows go a step down, ten good ones a step up. After the
 * last step our own picture goes first (it costs the most, and the user came to see the other side), then all video. */
static void govern(tgl_video *v, int64_t now, int audio_trouble)
{
    int enc, dec, load, bad;
    if (now < v->gov_ms) return;
    v->gov_ms = now + 2000;
    v->tx_fps_now = (int)v->win_tx / 2; v->rx_fps_now = (int)v->win_rx / 2;
    /* permille of one core; with two, the busier of the two threads counts */
    enc = (int)((int64_t)v->st.enc_us * v->tx_fps_now / 1000);
    dec = (int)((int64_t)v->st.dec_us * v->rx_fps_now / 1000);
    load = enc + dec;
    if (v->o.cores > 1) load = enc > dec ? enc : dec;          /* never less than half the sum */
    /* The voice suffering because of the network is not a reason to go up the CPU's one-way ladder: rates go down at once, and
     * if two windows in a row are bad the pictures pause (see network()), to come back when the link does. */
    if (audio_trouble == 1) {
        v->net_kbps = v->net_kbps * 7 / 10 < 40 ? 40 : v->net_kbps * 7 / 10;
        if (++v->net_windows >= 2) v->net_bad = 1;
    } else v->net_windows = v->net_bad = 0;
    bad = audio_trouble == 2 ? 1 : v->win_overflow > 0 ? 2 : load > (v->o.cores > 1 ? 750 : 650) ? 1 : 0;
    if (!bad) {                                                /* lateness by the clock: the hardware is shared too */
        if (v->rx_codec == TGL_VIDEO_H264 && (int64_t)v->st.dec_wall_us * v->rx_fps_now > 900000) bad = 2;
        else if (tx_hw(v) && (int64_t)v->st.enc_wall_us * v->tx_fps_now > 900000) bad = 1;
    }
    if ((v->has_tx || v->has_rx) && !v->off) {
        if (bad) {
            v->good_windows = 0;
            if (++v->bad_windows >= 2) {
                v->bad_windows = 0;
                v->st.cause = bad;
                if (v->level == TGL_VIDEO_LEVEL_OFF - 1 && v->has_tx && v->has_rx && !v->tx_off) { v->tx_off = 1; v->txq_n = 0; v->raw_have = 0; }
                else v->level++;
                v->st.enc_us = v->st.enc_us * 3 / 4; v->st.dec_us = v->st.dec_us * 3 / 4;
                v->st.enc_wall_us = v->st.enc_wall_us * 3 / 4; v->st.dec_wall_us = v->st.dec_wall_us * 3 / 4;
                if (v->level >= TGL_VIDEO_LEVEL_OFF) { v->level = TGL_VIDEO_LEVEL_OFF; v->off = 1; v->txq_n = 0; v->raw_have = 0; }
            }
        } else {
            v->bad_windows = 0;
            if (load < 350 && v->level > 0 && ++v->good_windows >= 10) { v->level--; v->good_windows = 0; }
        }
    }
    v->win_tx = v->win_rx = v->win_overflow = 0;
}

static void rx_pause(tgl_video *v, int64_t now)
{
    if (v->rx_state == RX_PAUSED) return;
    v->rx_state = RX_PAUSED; v->rx_until = now + v->rx_pause_ms; v->st.pauses++; v->st.cause = 3;
    v->rx_pause_ms = v->rx_pause_ms * 2 > PAUSE_MAX_MS ? PAUSE_MAX_MS : v->rx_pause_ms * 2;
    v->have_pic = 0;
    tgl_vp8rx_lose(v->rxbuf);
}

/* Pause and return, both directions. Called with the lock held, before anything is sent. */
static void network(tgl_video *v, int64_t now)
{
    if (v->net_bad && v->has_tx && !v->tx_until && !v->off && !v->tx_off) {
        v->tx_until = now + v->tx_pause_ms; v->st.pauses++; v->st.cause = 3;
        v->tx_pause_ms = v->tx_pause_ms * 2 > PAUSE_MAX_MS ? PAUSE_MAX_MS : v->tx_pause_ms * 2;
        v->txq_n = 0; v->raw_have = 0;
    } else if (v->tx_until && (now >= v->tx_until || !v->has_tx) && !v->net_bad) {
        v->tx_until = 0; v->want_key = 1; v->net_kbps = PEER_FLOOR_KBPS;
    }
    if (!v->has_rx || v->off) return;
    if (v->rx_state == RX_ON) {
        int64_t last = v->last_pic_ms > v->rx_since ? v->last_pic_ms : v->rx_since;
        if (last < v->rx_good_ms) last = v->rx_good_ms;
        if (v->rx_since && (v->net_bad || (v->rx_rtp_ms && now - v->rx_rtp_ms < 2000 && now - last > NO_PICTURE_MS) ||
                            (v->lossy_secs >= 5 && now - last > 3000))) rx_pause(v, now);
        else if (v->rx_pause_ms > PAUSE_FIRST_MS && v->last_pic_ms && now - v->last_pic_ms < 1000 && now - v->rx_good_ms > 20000)
            v->rx_pause_ms = PAUSE_FIRST_MS;                     /* it has been well for long */
    } else if (v->rx_state == RX_PAUSED) {
        if (now >= v->rx_until && !v->net_bad) {
            v->rx_state = RX_PROBING; v->rx_until = now + PROBE_MS; v->pli_gap = PLI_FIRST_MS; v->last_pli_ms = 0;
        }
    } else if (now >= v->rx_until || v->net_bad) rx_pause(v, now);
}

static void send_rtcp(tgl_callnet *net, const uint8_t *b, size_t n, int64_t now) { if (n) (void)tgl_callnet_send_rtcp(net, b, n, now); }

void tgl_video_pump(tgl_video *v, tgl_callnet *net, uint32_t sender, int64_t now, int audio_trouble, int rtt)
{
    uint8_t buf[256];
    int i;
    pthread_mutex_lock(&v->mu);
    if (!v->active) { pthread_mutex_unlock(&v->mu); return; }
    v->receiving = v->has_rx && !v->off && v->rx_state == RX_ON && v->last_pic_ms && now - v->last_pic_ms < 3000;
    network(v, now);
    if (v->has_rx) {
        deliver_frames(v, now, rtt);
        if (v->rx.nack && v->rx_state != RX_PAUSED && !(v->bg && v->rx_codec == TGL_VIDEO_H264)) {
            uint16_t seqs[32];
            int k = tgl_vp8rx_nacks(v->rxbuf, now, rtt, seqs, 32);
            if (k && !v->off) { send_rtcp(net, buf, tgl_rtcp_build_nack(buf, sizeof buf, sender, v->rx.ssrc, seqs, k), now); v->st.nack_out += (unsigned)k; }
        }
        if (!v->off && v->rx_state != RX_PAUSED && !(v->rx_codec == TGL_VIDEO_H264 && (v->bg || v->rx_broken)) &&
            tgl_vp8rx_need_key(v->rxbuf) && now - v->last_pli_ms >= v->pli_gap) {
            v->last_pli_ms = now;
            v->pli_gap = v->pli_gap * 2 > PLI_MAX_MS ? PLI_MAX_MS : v->pli_gap * 2;
            send_rtcp(net, buf, tgl_rtcp_build_pli(buf, sizeof buf, sender, v->rx.ssrc), now);
            v->st.pli_out++;
        }
    }
    if (v->has_tx && !v->off && !v->tx_off && !v->tx_until) {
        for (i = 0; i < HIST && v->rtx_window; i++)
            if (v->hist[i].used == 2) { v->hist[i].used = 1; if (send_one(v, net, &v->hist[i], now, 1) == TGL_OK) v->st.retransmits++; }
        pace(v, net, now);
    }
    if (now >= v->next_report_ms && (v->has_tx || v->has_rx)) {
        struct timeval tv;
        uint64_t ntp;
        v->next_report_ms = now + 1000;
        gettimeofday(&tv, NULL);
        ntp = (((uint64_t)tv.tv_sec + 2208988800ull) << 32) | (uint64_t)(((uint64_t)tv.tv_usec << 32) / 1000000);
        if (v->has_tx || v->rxst.started) {
            int had = (int)v->rxst.received_prior, lost_before = (int)v->rxst.expected_prior;
            size_t n = tgl_rtcp_build(buf, sizeof buf, v->has_tx ? v->tx.ssrc : sender, v->has_tx ? &v->txst : NULL, v->has_rx ? &v->rxst : NULL, now, ntp);
            send_rtcp(net, buf, n, now);
            if (v->has_rx && v->rxst.started) {                    /* loss of the incoming picture moves the allowance */
                int exp = (int)v->rxst.expected_prior - lost_before, got = (int)v->rxst.received_prior - had;
                if (exp > 4 && (exp - got) * 10 > exp) v->rx_scale = v->rx_scale * 85 / 100;
                else v->rx_scale = v->rx_scale * 108 / 100 + 1;
                if (v->rx_scale < 25) v->rx_scale = 25;
                if (v->rx_scale > 100) v->rx_scale = 100;
                if (exp > 4 && (exp - got) * 4 > exp) v->lossy_secs++; else v->lossy_secs = 0;
            }
        }
        if (v->has_rx && v->rx.remb) {
            int k = allow_kbps(v);
            if (audio_trouble) k = k / 2 < PEER_FLOOR_KBPS ? PEER_FLOOR_KBPS : k / 2;
            if (v->rx_state == RX_PAUSED) k = PEER_PAUSE_KBPS;
            else if (v->rx_state == RX_PROBING) k = PEER_FLOOR_KBPS;
            v->st.remb_kbps = k;
            send_rtcp(net, buf, tgl_rtcp_build_remb(buf, sizeof buf, sender, v->rx.ssrc, (uint32_t)k * 1000), now);
        }
    }
    govern(v, now, audio_trouble);
    if (v->enc_open_hw && !enc_wanted(v)) pthread_cond_broadcast(&v->enc_cv);      /* video went off: free the sessions */
    if (v->dec_open_hw && !dec_wanted(v)) pthread_cond_broadcast(&v->dec_cv);
    pthread_mutex_unlock(&v->mu);
}

/* ------------------------------------------------------------------ render and figures */
int tgl_video_frame_get(tgl_video *v, unsigned *serial, tgl_video_frame *f)
{
    picture *p;
    int i;
    pthread_mutex_lock(&v->mu);
    if (!v->active || !v->have_pic || v->serial == *serial) { pthread_mutex_unlock(&v->mu); return 0; }
    *serial = v->serial;
    i = v->out_ready; v->out_ready = v->out_front; v->out_front = i;
    v->have_pic = 0;                               /* out_ready now holds the old picture */
    p = &v->out[i];
    memset(f, 0, sizeof *f);
    f->w = p->w; f->h = p->h; f->rotation = p->rotation;
    if (p->nat) {                                  /* a reference of the caller's own: the call may end while it draws */
        f->picture = v->o.hw->pic_retain(p->nat);
        pthread_mutex_unlock(&v->mu);
        return 1;
    }
    pthread_mutex_unlock(&v->mu);
    f->stride_y = p->w; f->stride_uv = (p->w + 1) / 2;
    f->y = p->p; f->u = p->p + (size_t)p->w * (size_t)p->h; f->v = f->u + (size_t)f->stride_uv * (size_t)((p->h + 1) / 2);
    return 1;
}

void tgl_video_frame_release(tgl_video *v, tgl_video_frame *f)
{
    if (f->picture) v->o.hw->pic_release(f->picture);
    f->picture = NULL;
}

void tgl_video_stats_get(tgl_video *v, tgl_video_stats *s)
{
    tgl_vp8rx_stats rs;
    int w, h, fps;
    pthread_mutex_lock(&v->mu);
    *s = v->st;
    tgl_vp8rx_stats_get(v->rxbuf, &rs);
    send_size(v, &w, &h, &fps);
    s->lost_frames = rs.lost_frames;
    s->level = v->level; s->off = v->off; s->tx_off = v->tx_off; s->tx_fps = v->has_tx ? fps : 0;
    s->paused = v->active && v->has_rx && v->rx_state != RX_ON; s->tx_paused = v->active && v->has_tx && v->tx_until;
    s->tx_kbps = v->has_tx && !v->off && !v->tx_off && !v->tx_until ? send_kbps(v) : 0;
    s->peer_remb_kbps = v->peer_remb / 1000;
    s->sending = v->active && tx_codec(v) != TGL_VIDEO_NONE && !v->off && !v->tx_off && !v->tx_until;
    s->codec_tx = v->active ? tx_codec(v) : TGL_VIDEO_NONE; s->codec_rx = v->has_rx ? v->rx_codec : TGL_VIDEO_NONE;
    s->hw = v->hw_caps != 0;
    s->receiving = v->active && v->receiving;
    if (v->o.hw && v->o.hw->stats) {
        tgl_vhw_stats h;
        v->o.hw->stats(v->o.hw->ctx, &h);
        s->hw_backend = h.backend; s->hw_delay_ms = h.delay_ms; s->hw_restarts = h.restarts; s->hw_stalls = h.stalls;
    } else if (v->hw_caps) s->hw_backend = TGL_VHW_SESSIONS;
    pthread_mutex_unlock(&v->mu);
}
