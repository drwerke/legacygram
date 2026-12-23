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

/* ------------------------------------------------------------------ video feedback */
static size_t fb_head(uint8_t *out, size_t cap, int fmt, int pt, size_t n, uint32_t sender, uint32_t media)
{
    if (!out || cap < n) return 0;
    out[0] = (uint8_t)(0x80 | fmt); out[1] = (uint8_t)pt;
    out[2] = (uint8_t)((n / 4 - 1) >> 8); out[3] = (uint8_t)(n / 4 - 1);
    w32(out + 4, sender); w32(out + 8, media);
    return n;
}

size_t tgl_rtcp_build_pli(uint8_t *out, size_t cap, uint32_t sender, uint32_t media) { return fb_head(out, cap, 1, 206, 12, sender, media); }

size_t tgl_rtcp_build_nack(uint8_t *out, size_t cap, uint32_t sender, uint32_t media, const uint16_t *seq, int n)
{
    size_t o = 12;
    int i = 0;
    if (!out || !seq || n <= 0 || cap < 16) return 0;
    while (i < n && o + 4 <= cap) {                      /* one item covers a packet and the 16 after it */
        uint16_t pid = seq[i++], blp = 0;
        while (i < n && (uint16_t)(seq[i] - pid) >= 1 && (uint16_t)(seq[i] - pid) <= 16) { blp |= (uint16_t)(1 << ((uint16_t)(seq[i] - pid) - 1)); i++; }
        out[o] = (uint8_t)(pid >> 8); out[o + 1] = (uint8_t)pid; out[o + 2] = (uint8_t)(blp >> 8); out[o + 3] = (uint8_t)blp;
        o += 4;
    }
    return fb_head(out, cap, 1, 205, o, sender, media);
}

size_t tgl_rtcp_build_remb(uint8_t *out, size_t cap, uint32_t sender, uint32_t media, uint32_t bps)
{
    uint32_t mantissa = bps, exp = 0;
    if (!fb_head(out, cap, 15, 206, 24, sender, 0)) return 0;
    while (mantissa > 0x3FFFF) { mantissa >>= 1; exp++; }
    memcpy(out + 12, "REMB", 4);
    w32(out + 16, (1u << 24) | (exp << 18) | mantissa);
    w32(out + 20, media);
    return 24;
}

int tgl_rtcp_parse_fb(const uint8_t *p, size_t n, uint32_t our, tgl_rtcp_fb *o)
{
    size_t off = 0;
    memset(o, 0, sizeof *o);
    if (!p || n < 4) return TGL_ERR_PROTO;
    while (off < n) {
        const uint8_t *k;
        size_t len, i;
        int pt, fmt;
        if (n - off < 4 || (p[off] >> 6) != 2) return TGL_ERR_PROTO;
        k = p + off;
        len = ((size_t)k[2] << 8 | k[3]) * 4 + 4;
        if (len > n - off) return TGL_ERR_PROTO;
        pt = k[1]; fmt = k[0] & 0x1f;
        if ((pt == 200 || pt == 201) && len >= 8) {
            size_t body = pt == 200 ? 28 : 8;
            for (i = 0; i < (size_t)fmt && body + 24 * (i + 1) <= len; i++)
                if (r32(k + body + 24 * i) == our) { o->have_report = 1; o->fraction_lost = k[body + 24 * i + 4]; }
        } else if (pt == 205 && fmt == 1 && len >= 16 && r32(k + 8) == our) {
            for (i = 12; i + 4 <= len; i += 4) {
                uint16_t pid = (uint16_t)((k[i] << 8) | k[i + 1]), blp = (uint16_t)((k[i + 2] << 8) | k[i + 3]);
                int b;
                if (o->nnack < TGL_RTCP_MAX_NACK) o->nack[o->nnack++] = pid;
                for (b = 0; b < 16; b++) if ((blp >> b) & 1 && o->nnack < TGL_RTCP_MAX_NACK) o->nack[o->nnack++] = (uint16_t)(pid + b + 1);
            }
        } else if (pt == 206 && fmt == 1 && len >= 12 && r32(k + 8) == our) {
            o->key_request = 1;
        } else if (pt == 206 && fmt == 4) {
            for (i = 12; i + 8 <= len; i += 8) if (r32(k + i) == our) o->key_request = 1;
        } else if (pt == 206 && fmt == 15 && len >= 24 && memcmp(k + 12, "REMB", 4) == 0) {
            uint32_t v = r32(k + 16), num = v >> 24, exp = (v >> 18) & 0x3f, mant = v & 0x3FFFF;
            for (i = 0; i < num && 20 + 4 * (i + 1) <= len; i++)
                if (r32(k + 20 + 4 * i) == our) {
                    uint64_t b = exp > 30 ? 0xFFFFFFFFull : (uint64_t)mant << exp;
                    o->remb_bps = b > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)b;
                }
        }
        off += len;
    }
    return TGL_OK;
}
