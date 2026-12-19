/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_rtcp.h"
#include "tgl_common.h"
#include <string.h>

static void w32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static uint32_t r32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

uint32_t tgl_ntp_mid32(uint64_t ntp) { return (uint32_t)(ntp >> 16); }

void tgl_rtcp_rx_init(tgl_rtcp_rx *r, int clock_rate) { memset(r, 0, sizeof *r); r->rate = clock_rate > 0 ? clock_rate : 48000; }

void tgl_rtcp_rx_start(tgl_rtcp_rx *r, uint32_t ssrc)
{
    int rate = r->rate;
    tgl_rtcp_rx_init(r, rate);
    r->ssrc = ssrc;
}

void tgl_rtcp_rx_packet(tgl_rtcp_rx *r, uint16_t seq, uint32_t ts, int64_t arrival_ms)
{
    int64_t transit, d;
    if (!r->started) { r->started = 1; r->base_seq = seq; r->max_seq = seq; r->cycles = 0; r->received = 1; }
    else {
        uint16_t delta = (uint16_t)(seq - r->max_seq);
        if (delta < 0x8000) {                       /* in order or a small jump forward */
            if (seq < r->max_seq) r->cycles += 0x10000;
            r->max_seq = seq;
        }
        r->received++;
    }
    transit = arrival_ms * (r->rate / 1000) - (int64_t)ts;
    if (r->have_transit) {
        d = transit - r->transit;
        d = (int64_t)(int32_t)d;                    /* the 32-bit time stamp wraps */
        if (d < 0) d = -d;
        r->jitter16 = (uint32_t)((int64_t)r->jitter16 + d - (int64_t)(r->jitter16 >> 4));
    }
    r->transit = transit; r->have_transit = 1;
}

uint32_t tgl_rtcp_rx_extended_seq(const tgl_rtcp_rx *r) { return r->cycles + r->max_seq; }
uint32_t tgl_rtcp_rx_jitter(const tgl_rtcp_rx *r) { return r->jitter16 >> 4; }

size_t tgl_rtcp_build(uint8_t *out, size_t cap, uint32_t our_ssrc, const tgl_rtcp_tx *tx, tgl_rtcp_rx *rx, int64_t now_ms, uint64_t ntp)
{
    int sr = tx && tx->packets > 0, rep = rx && rx->started;
    size_t n = 8 + (sr ? 20 : 0) + (rep ? 24 : 0), o;
    if (!out || cap < n) return 0;
    out[0] = (uint8_t)(0x80 | (rep ? 1 : 0)); out[1] = sr ? 200 : 201;
    out[2] = (uint8_t)((n / 4 - 1) >> 8); out[3] = (uint8_t)(n / 4 - 1);
    w32(out + 4, our_ssrc);
    o = 8;
    if (sr) {
        w32(out + o, (uint32_t)(ntp >> 32)); w32(out + o + 4, (uint32_t)ntp);
        w32(out + o + 8, tx->rtp_ts); w32(out + o + 12, tx->packets); w32(out + o + 16, tx->octets);
        o += 20;
    }
    if (rep) {
        uint32_t ext = tgl_rtcp_rx_extended_seq(rx), expected = ext - rx->base_seq + 1, ex_int = expected - rx->expected_prior, rc_int = rx->received - rx->received_prior;
        int32_t lost = (int32_t)(expected - rx->received);
        uint32_t frac = 0, dlsr = 0;
        if (ex_int > 0 && rc_int < ex_int) frac = ((ex_int - rc_int) << 8) / ex_int;
        if (frac > 255) frac = 255;
        rx->expected_prior = expected; rx->received_prior = rx->received;
        if (lost > 0x7fffff) lost = 0x7fffff;
        if (lost < -0x800000) lost = -0x800000;
        if (rx->lsr_at_ms && now_ms >= rx->lsr_at_ms) dlsr = (uint32_t)(((now_ms - rx->lsr_at_ms) * 65536) / 1000);
        w32(out + o, rx->ssrc);
        w32(out + o + 4, (frac << 24) | ((uint32_t)lost & 0xffffff));
        w32(out + o + 8, ext); w32(out + o + 12, tgl_rtcp_rx_jitter(rx));
        w32(out + o + 16, rx->lsr); w32(out + o + 20, rx->lsr ? dlsr : 0);
    }
    return n;
}

int tgl_rtcp_parse(const uint8_t *p, size_t n, uint32_t our_ssrc, tgl_rtcp_info *o)
{
    size_t off = 0;
    memset(o, 0, sizeof *o);
    if (!p || n < 4) return TGL_ERR_PROTO;
    while (off < n) {
        size_t len, rc, i, body;
        int pt;
        if (n - off < 4 || (p[off] >> 6) != 2) return TGL_ERR_PROTO;
        len = ((size_t)p[off + 2] << 8 | p[off + 3]) * 4 + 4;
        if (len > n - off) return TGL_ERR_PROTO;
        pt = p[off + 1]; rc = p[off] & 0x1f;
        o->packets++;
        if ((pt == 200 || pt == 201) && len >= 8) {
            body = 8;
            if (pt == 200) {
                if (len < 28) return TGL_ERR_PROTO;
                o->have_sr = 1; o->sr_ssrc = r32(p + off + 4);
                o->sr_mid32 = (r32(p + off + 8) << 16) | (r32(p + off + 12) >> 16);
                body = 28;
            }
            for (i = 0; i < rc; i++) {
                const uint8_t *b = p + off + body + 24 * i;
                if (body + 24 * (i + 1) > len) return TGL_ERR_PROTO;
                if (r32(b) == our_ssrc) {
                    o->have_report = 1; o->fraction_lost = b[4]; o->cum_lost = r32(b + 4) & 0xffffff;
                    o->jitter = r32(b + 12); o->lsr = r32(b + 16); o->dlsr = r32(b + 20);
                }
            }
        } else if (pt == 203) o->bye = 1;
        off += len;
    }
    return TGL_OK;
}

int tgl_rtcp_rtt_ms(uint32_t now_mid32, uint32_t lsr, uint32_t dlsr)
{
    uint32_t a;
    if (!lsr) return -1;
    a = now_mid32 - lsr - dlsr;
    if (a > 30u * 65536u) return -1;               /* negative (wrapped) or absurd */
    return (int)(((uint64_t)a * 1000) >> 16);
}
