/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Adaptive jitter buffer for ONE encoded audio stream (codec independent: it never looks inside a payload). The playout side asks
 * for "the next piece of audio" whenever it needs 20 ms or more; the buffer answers with one of
 *   PACKET    the next packet in sequence, to decode normally;
 *   LOST_FEC  a packet is missing but the next one is here: decode the NEXT packet with its in-band FEC to recover the lost audio
 *             (the packet itself is delivered by the following call);
 *   LOST_PLC  a packet is missing and nothing follows (or the buffer ran dry): conceal it (Opus PLC);
 *   GAP       the sender paused (DTX): the time stamps jump while the sequence numbers do not; `samples` of silence / comfort noise;
 *   EMPTY     nothing to play (buffering at the start, or after a long dry spell): the caller plays silence.
 * Behaviour: playout starts when the buffered audio reaches the target delay; the target follows the measured interarrival jitter
 * (RFC 3550 estimate: four times it plus 20 ms) between min_ms and max_ms, grows by 20 ms after an underrun or a late packet, and
 * shrinks by 20 ms after 8 s without trouble. A queue that stays 60 ms above the target is shortened by dropping one packet
 * every 0.5 s (clock drift). Late packets (already played) and duplicates are dropped and counted; sequence numbers wrap; a jump of
 * more than 1000 starts a new stream. Single thread (the client thread); no allocation after tgl_jb_new, no clock of its own
 * (callers pass milliseconds), no logging. Time stamps are in the codec clock (48 kHz for Opus). */
#ifndef TGL_JITTER_H
#define TGL_JITTER_H
#include <stddef.h>
#include <stdint.h>

#define TGL_JB_SLOTS 64
#define TGL_JB_MAX_PAYLOAD 512

typedef enum { TGL_JB_EMPTY = 0, TGL_JB_PACKET, TGL_JB_LOST_FEC, TGL_JB_LOST_PLC, TGL_JB_GAP } tgl_jb_kind;

typedef struct {
    tgl_jb_kind kind;
    const uint8_t *data; size_t len;     /* PACKET: the packet; LOST_FEC: the packet that FOLLOWS the lost one (valid until the next put / get) */
    uint32_t samples;                    /* duration in codec clock units: of the packet, or of the lost / missing / silent audio */
} tgl_jb_out;

typedef struct {
    unsigned received, late, duplicate, lost, fec, plc, gaps, underruns, dropped_fast, overflow, resets;
    int target_ms, depth_ms, jitter_ms;
} tgl_jb_stats;

typedef struct { int min_ms, max_ms, start_ms; } tgl_jb_cfg;     /* defaults when 0: 40, 200, 60 */

typedef struct tgl_jb tgl_jb;
tgl_jb *tgl_jb_new(const tgl_jb_cfg *cfg, int clock_rate);       /* NULL on memory */
void tgl_jb_free(tgl_jb *jb);
void tgl_jb_reset(tgl_jb *jb);                                   /* new stream; keeps the learned target */
/* A packet came in. dur = its duration in clock units (the caller asks the codec). Oversized payloads (> TGL_JB_MAX_PAYLOAD) and
 * dur == 0 are refused (-1). Returns 0 stored, 1 dropped as late, 2 dropped as duplicate. */
int tgl_jb_put(tgl_jb *jb, uint16_t seq, uint32_t ts, const uint8_t *data, size_t len, uint32_t dur, int64_t now_ms);
/* The next piece of audio; see above. */
int tgl_jb_get(tgl_jb *jb, int64_t now_ms, tgl_jb_out *out);
void tgl_jb_stats_get(const tgl_jb *jb, tgl_jb_stats *s);
#endif
