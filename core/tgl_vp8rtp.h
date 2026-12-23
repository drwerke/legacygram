/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* VP8 over RTP (RFC 7741): splitting an encoded frame into packets, and putting received packets back into frames through a BOUNDED
 * buffer that survives loss, reordering, duplicates and hostile input. It also says which sequence numbers to ask for again (NACK)
 * and when only a new key frame can help (PLI). The same window reassembles H.264 (tgl_vp8rx_set_h264, payloads of RFC 6184): a frame
 * is then the NAL units of one time stamp with 4-byte lengths, complete at its marker or when the time stamp changes, and a key
 * frame one that holds an IDR slice. No codec, no sockets, no clock of its own, no logging. One thread. */
#ifndef TGL_VP8RTP_H
#define TGL_VP8RTP_H
#include <stddef.h>
#include <stdint.h>

#define TGL_VP8_MAX_PAYLOAD 1100            /* RTP payload incl. descriptor: fits any path, also after the RTX and SRTP overhead */
#define TGL_VP8_DESC 4                      /* our descriptor: X, I, 15-bit picture id */
#define TGL_VP8_SLOTS 256                   /* packets kept while waiting for a hole to be filled */
#define TGL_VP8_SLOT_DATA 1500
#define TGL_VP8_MAX_FRAME (200 * 1024)

/* Writes packet number idx (0 ..) of a frame into out (cap >= TGL_VP8_MAX_PAYLOAD): returns its size, 0 when idx is past the end.
 * *last is set on the packet that must carry the RTP marker. */
size_t tgl_vp8_packetize(const uint8_t *frame, size_t n, unsigned picture_id, int idx, uint8_t *out, size_t cap, int *last);
/* Key frame test on the first bytes of an encoded frame; w / h are the coded size of a key frame. 0 when not a key frame. */
int tgl_vp8_keyframe(const uint8_t *frame, size_t n, int *w, int *h);

typedef struct { unsigned packets, late, duplicate, bad, frames, lost_frames, resets; } tgl_vp8rx_stats;
typedef struct tgl_vp8rx tgl_vp8rx;
tgl_vp8rx *tgl_vp8rx_new(void);
void tgl_vp8rx_free(tgl_vp8rx *r);
void tgl_vp8rx_reset(tgl_vp8rx *r);
/* Which payload format follows. A change drops everything held and waits for a key frame. */
void tgl_vp8rx_set_h264(tgl_vp8rx *r, int h264);
/* One RTP packet of the stream. n == 0 is a padding-only packet: it still occupies its sequence number. */
void tgl_vp8rx_put(tgl_vp8rx *r, uint16_t seq, uint32_t ts, int marker, const uint8_t *payload, size_t n, int64_t now_ms);
/* The next complete frame in order, copied to out: 1 = a frame (*key set for a key frame, *ts its RTP time, *last_seq its last
 * packet), 0 = nothing to decode yet. Gives up on a hole after a wait that depends on rtt_ms; then only a key frame continues. */
int tgl_vp8rx_pop(tgl_vp8rx *r, int64_t now_ms, int rtt_ms, uint8_t *out, size_t cap, size_t *n, int *key, uint32_t *ts, uint16_t *last_seq);
/* Sequence numbers to ask for now: each at most 4 times with doubling pauses, none missing for over 1.5 s, at most 60 a second;
 * while a key frame is awaited only those that can belong to it. Returns how many. */
int tgl_vp8rx_nacks(tgl_vp8rx *r, int64_t now_ms, int rtt_ms, uint16_t *out, int max);
/* 1 while only a key frame can continue the picture (the caller sends PLI, rate limited). */
int tgl_vp8rx_need_key(const tgl_vp8rx *r);
/* The decoder failed or frames were thrown away downstream: wait for a key frame. */
void tgl_vp8rx_lose(tgl_vp8rx *r);
void tgl_vp8rx_stats_get(const tgl_vp8rx *r, tgl_vp8rx_stats *out);
#endif
