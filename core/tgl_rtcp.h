/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The little RTCP a one-to-one audio call needs (RFC 3550): reception statistics of the peer's stream (loss, jitter, extended
 * sequence number), Sender Report / Receiver Report builders with one report block, and a bounded parser that extracts what we use
 * (the peer's SR time stamp for the round trip, its report about OUR stream, BYE). Feedback messages (NACK, transport-cc, REMB, PLI)
 * and SDES are recognised by their length and skipped: we negotiate none of them (docs/CALLS.md, section 8). Pure functions, no
 * clock (callers pass milliseconds and the wall clock as NTP 32.32), no allocation, no logging. */
#ifndef TGL_RTCP_H
#define TGL_RTCP_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
    int started; uint32_t ssrc;
    uint16_t max_seq; uint32_t cycles, base_seq, received, expected_prior, received_prior;
    int rate;                              /* RTP clock rate (48000 for Opus) */
    uint32_t jitter16;                     /* RFC 3550 jitter estimate times 16, in clock units */
    int64_t transit; int have_transit;
    uint32_t lsr; int64_t lsr_at_ms;       /* middle 32 bits of the NTP time of the peer's last SR, and when we got it (0 = none) */
} tgl_rtcp_rx;

void tgl_rtcp_rx_init(tgl_rtcp_rx *r, int clock_rate);
void tgl_rtcp_rx_start(tgl_rtcp_rx *r, uint32_t ssrc);                                   /* a new stream: forgets the counters */
void tgl_rtcp_rx_packet(tgl_rtcp_rx *r, uint16_t seq, uint32_t ts, int64_t arrival_ms);  /* every accepted RTP packet */
uint32_t tgl_rtcp_rx_extended_seq(const tgl_rtcp_rx *r);
uint32_t tgl_rtcp_rx_jitter(const tgl_rtcp_rx *r);                                       /* clock units */

typedef struct { uint32_t packets, octets, rtp_ts; } tgl_rtcp_tx;     /* what we have sent (SR when packets > 0) */

/* Builds one RTCP packet: SR (tx != NULL and tx->packets > 0) or RR, with a report block when rx has started. Updates the loss
 * interval of rx. Returns the size, 0 when cap is too small. */
size_t tgl_rtcp_build(uint8_t *out, size_t cap, uint32_t our_ssrc, const tgl_rtcp_tx *tx, tgl_rtcp_rx *rx, int64_t now_ms, uint64_t ntp);

typedef struct {
    int have_sr; uint32_t sr_ssrc, sr_mid32;                       /* the peer's sender info */
    int have_report; uint32_t fraction_lost, cum_lost, jitter, lsr, dlsr;   /* its report about stream our_ssrc */
    int bye;
    int packets;                                                   /* RTCP packets walked */
} tgl_rtcp_info;
/* TGL_OK (out filled with what was found) or TGL_ERR_PROTO for a compound packet whose lengths do not add up. */
int tgl_rtcp_parse(const uint8_t *p, size_t n, uint32_t our_ssrc, tgl_rtcp_info *out);
/* Round trip in milliseconds from a report (lsr / dlsr) and the NTP time now, -1 when it cannot be computed. */
int tgl_rtcp_rtt_ms(uint32_t now_mid32, uint32_t lsr, uint32_t dlsr);
uint32_t tgl_ntp_mid32(uint64_t ntp);

/* ---- feedback for video (RFC 4585, RFC 5104, draft-alvestrand-rmcat-remb) ---- */
size_t tgl_rtcp_build_nack(uint8_t *out, size_t cap, uint32_t sender_ssrc, uint32_t media_ssrc, const uint16_t *seq, int n);
size_t tgl_rtcp_build_pli(uint8_t *out, size_t cap, uint32_t sender_ssrc, uint32_t media_ssrc);
size_t tgl_rtcp_build_remb(uint8_t *out, size_t cap, uint32_t sender_ssrc, uint32_t media_ssrc, uint32_t bps);
#define TGL_RTCP_MAX_NACK 64
typedef struct {
    int nnack; uint16_t nack[TGL_RTCP_MAX_NACK];    /* asked again of stream our_ssrc */
    int key_request;                                /* PLI or FIR for our_ssrc */
    uint32_t remb_bps;                              /* 0 = no REMB in this packet */
    int have_report; uint32_t fraction_lost;        /* a report block about our_ssrc */
} tgl_rtcp_fb;
/* Walks a compound packet; TGL_ERR_PROTO when the lengths do not add up. */
int tgl_rtcp_parse_fb(const uint8_t *p, size_t n, uint32_t our_ssrc, tgl_rtcp_fb *out);
#endif
