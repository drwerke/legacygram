/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* H.264 over RTP (RFC 6184, packetization-mode 1): single NAL unit, STAP-A and FU-A, both ways, and the little of the bit stream
 * itself that the call needs (parameter sets, avcC, picture size). Frames are NAL units with length prefixes ("AVCC", what the
 * iOS codecs take and give), never start codes. Reassembly, loss and NACK are the job of the tgl_vp8rx window (tgl_vp8rtp.h) in
 * its H.264 mode, which uses tgl_h264_peek and tgl_h264_append. Everything here treats its input as hostile. No I/O, no logging. */
#ifndef TGL_H264RTP_H
#define TGL_H264RTP_H
#include <stddef.h>
#include <stdint.h>

#define TGL_H264_MAX_SET 128            /* longest parameter set kept (baseline ones are a few dozen bytes) */
typedef struct { uint8_t sps[TGL_H264_MAX_SET], pps[TGL_H264_MAX_SET]; int sps_n, pps_n; } tgl_h264_params;

/* The next NAL unit of a length-prefixed buffer (prefix of 1, 2 or 4 bytes): 1 = got one, 0 = end, -1 = a length that lies. */
int tgl_h264_next(const uint8_t *p, size_t n, int prefix, size_t *pos, const uint8_t **nal, size_t *len);

/* ---- sending ---- */
typedef struct {
    const uint8_t *frame; size_t n; int prefix;
    const tgl_h264_params *ps;          /* sent in front of an IDR picture, as one STAP-A */
    size_t pos, off; const uint8_t *nal; size_t len; int sets_due;
} tgl_h264_pk;
/* Prepares a frame: returns how many packets it takes (0: nothing or malformed). max is the largest payload. */
int tgl_h264_pk_init(tgl_h264_pk *k, const uint8_t *frame, size_t n, int prefix, const tgl_h264_params *ps, size_t max);
/* The next payload (returns its size, 0 at the end). *last: this one carries the RTP marker. */
size_t tgl_h264_pk_next(tgl_h264_pk *k, uint8_t *out, size_t max, int *last);

/* ---- receiving ---- */
/* Checks one payload: -1 malformed. *opens: it may be the first packet of a key picture: 2 when it holds an SPS (nothing of a
 * picture comes before one), 1 when an IDR slice starts in it (only the first if the packet before it ended a picture). */
int tgl_h264_peek(const uint8_t *p, size_t n, int *opens);
/* Appends the NAL units of one payload to out (4-byte lengths). *fu holds the open fragmented unit and starts as (size_t)-1.
 * -1: malformed, out of room, or a fragment without its beginning. */
int tgl_h264_append(const uint8_t *p, size_t n, uint8_t *out, size_t cap, size_t *len, size_t *fu);
/* 1 when a length-prefixed (4) frame holds an IDR slice. */
int tgl_h264_is_idr(const uint8_t *p, size_t n);
/* Moves SPS and PPS out of a frame (4-byte lengths) into ps. *changed: they differ from before. Returns the new frame length;
 * a malformed frame gives 0. */
size_t tgl_h264_take_sets(uint8_t *p, size_t n, tgl_h264_params *ps, int *changed);
/* AVCDecoderConfigurationRecord from / to the two sets. Build returns the size (0: no sets or no room); parse returns the NAL
 * length prefix size (0: malformed). */
size_t tgl_h264_avcc_build(const tgl_h264_params *ps, uint8_t *out, size_t cap);
int tgl_h264_avcc_parse(const uint8_t *p, size_t n, tgl_h264_params *ps);
/* Picture size of an SPS NAL unit (after cropping). 0: not understood (the caller then refuses it). */
int tgl_h264_sps_size(const uint8_t *sps, size_t n, int *w, int *h);
#endif
