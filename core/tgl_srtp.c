/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_srtp.h"
#include "tgl_crypto.h"
#include <string.h>

static uint32_t rd32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

int tgl_srtp_kdf(const uint8_t key[16], const uint8_t salt[14], int label, uint8_t *out, size_t n)
{
    uint8_t iv[16];
    if (!key || !salt || !out || label < 0 || label > 5 || n == 0 || n > 64) return TGL_ERR_ARG;
    memset(out, 0, n);                         /* the keystream is the encryption of zeros */
    memcpy(iv, salt, 14);
    iv[14] = iv[15] = 0;
    iv[7] ^= (uint8_t)label;                   /* key_id = label || 48-bit index DIV rate (rate 0 -> zeros), right aligned under the salt */
    return tgl_aes128_ctr(key, iv, out, out, n);
}

int tgl_srtp_init(tgl_srtp *s, int profile, const uint8_t mk[16], const uint8_t ms[14])
{
    int rc;
    if (!s || !mk || !ms) return TGL_ERR_ARG;
    if (profile != TGL_SRTP_AES128_CM_SHA1_80 && profile != TGL_SRTP_AES128_CM_SHA1_32) return TGL_ERR_ARG;
    memset(s, 0, sizeof *s);
    s->profile = profile;
    s->rtp_tag = profile == TGL_SRTP_AES128_CM_SHA1_80 ? 10 : 4;
    if ((rc = tgl_srtp_kdf(mk, ms, 0, s->rtp_key, 16)) != TGL_OK || (rc = tgl_srtp_kdf(mk, ms, 1, s->rtp_auth, 20)) != TGL_OK ||
        (rc = tgl_srtp_kdf(mk, ms, 2, s->rtp_salt, 14)) != TGL_OK || (rc = tgl_srtp_kdf(mk, ms, 3, s->rtcp_key, 16)) != TGL_OK ||
        (rc = tgl_srtp_kdf(mk, ms, 4, s->rtcp_auth, 20)) != TGL_OK || (rc = tgl_srtp_kdf(mk, ms, 5, s->rtcp_salt, 14)) != TGL_OK) {
        tgl_srtp_wipe(s);
        return rc;
    }
    s->ready = 1;
    return TGL_OK;
}

void tgl_srtp_wipe(tgl_srtp *s) { if (s) tgl_wipe(s, sizeof *s); }

size_t tgl_rtp_header_len(const uint8_t *p, size_t n)
{
    size_t h;
    if (n < 12 || (p[0] >> 6) != 2) return 0;
    h = 12 + 4 * (size_t)(p[0] & 0x0F);
    if (p[0] & 0x10) {
        if (n < h + 4) return 0;
        h += 4 + 4 * (size_t)((p[h + 2] << 8) | p[h + 3]);
    }
    return h <= n ? h : 0;
}

/* IV of AES-CM: (salt * 2^16) xor (ssrc * 2^64) xor (index * 2^16), index = 48 bits (RTP) or 32 bits (RTCP) right aligned at byte 13. */
static void make_iv(uint8_t iv[16], const uint8_t salt[14], uint32_t ssrc, uint32_t idx_hi, uint32_t idx_lo)
{
    memcpy(iv, salt, 14);
    iv[14] = iv[15] = 0;
    iv[4] ^= (uint8_t)(ssrc >> 24); iv[5] ^= (uint8_t)(ssrc >> 16); iv[6] ^= (uint8_t)(ssrc >> 8); iv[7] ^= (uint8_t)ssrc;
    iv[8] ^= (uint8_t)(idx_hi >> 24); iv[9] ^= (uint8_t)(idx_hi >> 16); iv[10] ^= (uint8_t)(idx_hi >> 8); iv[11] ^= (uint8_t)idx_hi;
    iv[12] ^= (uint8_t)(idx_lo >> 8); iv[13] ^= (uint8_t)idx_lo;
}

static tgl_srtp_stream *find(tgl_srtp_stream *t, uint32_t ssrc)
{
    int i;
    for (i = 0; i < TGL_SRTP_MAX_SSRC; i++) if (t[i].init && t[i].ssrc == ssrc) return &t[i];
    return NULL;
}
/* A free slot, else the one unused for longest. Only reached by packets that authenticated (or are ours). */
static tgl_srtp_stream *alloc(tgl_srtp_stream *t, uint32_t ssrc)
{
    int i, best = 0;
    for (i = 0; i < TGL_SRTP_MAX_SSRC; i++) {
        if (!t[i].init) { best = i; break; }
        if (t[i].used < t[best].used) best = i;
    }
    memset(&t[best], 0, sizeof t[best]);
    t[best].ssrc = ssrc; t[best].init = 1;
    return &t[best];
}

/* RFC 3711 3.3.1: the rollover counter that goes with seq, given the highest sequence number so far. */
static int est_roc(const tgl_srtp_stream *st, uint16_t seq, uint32_t *v)
{
    if (st->last_seq < 32768) {
        if ((int)seq - (int)st->last_seq > 32768) { if (st->roc == 0) return 0; *v = st->roc - 1; }
        else *v = st->roc;
    } else {
        if ((int)st->last_seq - 32768 > (int)seq) *v = st->roc + 1; else *v = st->roc;
    }
    return 1;
}

static int mac_rtp(const tgl_srtp *s, const uint8_t *pkt, size_t n, uint32_t roc, uint8_t out[20])
{
    uint8_t r[4];
    tgl_slice p[2];
    wr32(r, roc);
    p[0].p = pkt; p[0].n = n; p[1].p = r; p[1].n = 4;
    return tgl_hmac_sha1(s->rtp_auth, 20, p, 2, out);
}

int tgl_srtp_protect(tgl_srtp *s, uint8_t *buf, size_t n, size_t cap, size_t *outn)
{
    size_t h = tgl_rtp_header_len(buf, n);
    tgl_srtp_stream *st;
    uint32_t ssrc, roc = 0;
    uint16_t seq;
    uint8_t iv[16], mac[20];
    if (!s || !s->ready || !buf || !outn || h == 0 || cap < n + (size_t)s->rtp_tag) return TGL_ERR_ARG;
    seq = (uint16_t)((buf[2] << 8) | buf[3]);
    ssrc = rd32(buf + 8);
    st = find(s->rtp, ssrc);
    if (!st) { st = alloc(s->rtp, ssrc); if (!st) return TGL_ERR_ARG; st->last_seq = seq; }
    else {
        uint32_t v;
        if (!est_roc(st, seq, &v)) return TGL_ERR_ARG;
        roc = v;
        if (v == st->roc) { if (seq > st->last_seq) st->last_seq = seq; }
        else if (v == st->roc + 1) { st->roc = v; st->last_seq = seq; }      /* the sequence number wrapped */
        /* v == roc - 1: a late packet of the previous cycle, protected with the old counter, no state change */
    }
    st->used = ++s->clock;
    make_iv(iv, s->rtp_salt, ssrc, roc, seq);
    if (tgl_aes128_ctr(s->rtp_key, iv, buf + h, buf + h, n - h) != TGL_OK) return TGL_ERR_CRYPTO;
    if (mac_rtp(s, buf, n, roc, mac) != TGL_OK) return TGL_ERR_CRYPTO;
    memcpy(buf + n, mac, (size_t)s->rtp_tag);
    *outn = n + (size_t)s->rtp_tag;
    return TGL_OK;
}

/* Replay window over the 48-bit index. Returns 0 fine, nonzero replay; only checks (does not update). */
static int replay_check(const tgl_srtp_stream *st, uint64_t idx, uint64_t hi)
{
    uint64_t d;
    if (idx > hi) return 0;
    d = hi - idx;
    if (d >= 64) return 1;
    return (st->window >> d) & 1;
}
static void replay_update(tgl_srtp_stream *st, uint64_t idx, uint64_t hi)
{
    if (idx > hi) {
        uint64_t d = idx - hi;
        st->window = d >= 64 ? 1 : (st->window << d) | 1;
    } else st->window |= (uint64_t)1 << (hi - idx);
}

int tgl_srtp_unprotect(tgl_srtp *s, uint8_t *buf, size_t n, size_t *outn)
{
    size_t h, plain;
    tgl_srtp_stream *st;
    uint32_t ssrc, roc = 0;
    uint16_t seq;
    uint64_t idx, hi = 0;
    uint8_t iv[16], mac[20];
    int fresh = 0;
    if (!s || !s->ready || !buf || !outn) return TGL_ERR_ARG;
    if (n < 12 + (size_t)s->rtp_tag) return TGL_ERR_PROTO;
    plain = n - (size_t)s->rtp_tag;
    h = tgl_rtp_header_len(buf, plain);
    if (h == 0) return TGL_ERR_PROTO;
    seq = (uint16_t)((buf[2] << 8) | buf[3]);
    ssrc = rd32(buf + 8);
    st = find(s->rtp, ssrc);
    if (st) {
        if (!est_roc(st, seq, &roc)) return TGL_ERR_SRTP_REPLAY;
        idx = ((uint64_t)roc << 16) | seq;
        hi = ((uint64_t)st->roc << 16) | st->last_seq;
        if (replay_check(st, idx, hi)) return TGL_ERR_SRTP_REPLAY;
    } else { fresh = 1; roc = 0; idx = seq; }
    if (mac_rtp(s, buf, plain, roc, mac) != TGL_OK) return TGL_ERR_CRYPTO;
    if (!tgl_ct_equal(mac, buf + plain, (size_t)s->rtp_tag)) return TGL_ERR_SRTP_AUTH;
    if (fresh) {
        st = alloc(s->rtp, ssrc);
        if (!st) return TGL_ERR_PROTO;
        st->last_seq = seq; st->roc = 0; st->window = 1;
    } else {
        replay_update(st, idx, hi);
        if (idx > hi) { st->roc = roc; st->last_seq = seq; }
    }
    st->used = ++s->clock;
    make_iv(iv, s->rtp_salt, ssrc, roc, seq);
    if (tgl_aes128_ctr(s->rtp_key, iv, buf + h, buf + h, plain - h) != TGL_OK) return TGL_ERR_CRYPTO;
    *outn = plain;
    return TGL_OK;
}

/* ------------------------------------------------------------------ SRTCP */
int tgl_srtp_protect_rtcp(tgl_srtp *s, uint8_t *buf, size_t n, size_t cap, size_t *outn)
{
    tgl_srtp_stream *st;
    uint32_t ssrc, idx;
    uint8_t iv[16], mac[20];
    tgl_slice sl;
    if (!s || !s->ready || !buf || !outn || n < 8 || (buf[0] >> 6) != 2 || cap < n + 4 + TGL_SRTP_RTCP_TAG) return TGL_ERR_ARG;
    ssrc = rd32(buf + 4);
    st = find(s->rtcp, ssrc);
    if (!st) { st = alloc(s->rtcp, ssrc); if (!st) return TGL_ERR_ARG; }
    idx = st->rtcp_idx & 0x7FFFFFFFu;
    st->rtcp_idx = (idx + 1) & 0x7FFFFFFFu;
    make_iv(iv, s->rtcp_salt, ssrc, 0, 0);
    iv[10] ^= (uint8_t)(idx >> 24); iv[11] ^= (uint8_t)(idx >> 16); iv[12] ^= (uint8_t)(idx >> 8); iv[13] ^= (uint8_t)idx;
    if (tgl_aes128_ctr(s->rtcp_key, iv, buf + 8, buf + 8, n - 8) != TGL_OK) return TGL_ERR_CRYPTO;
    wr32(buf + n, 0x80000000u | idx);                       /* E flag + index */
    sl.p = buf; sl.n = n + 4;
    if (tgl_hmac_sha1(s->rtcp_auth, 20, &sl, 1, mac) != TGL_OK) return TGL_ERR_CRYPTO;
    memcpy(buf + n + 4, mac, TGL_SRTP_RTCP_TAG);
    *outn = n + 4 + TGL_SRTP_RTCP_TAG;
    return TGL_OK;
}

int tgl_srtp_unprotect_rtcp(tgl_srtp *s, uint8_t *buf, size_t n, size_t *outn)
{
    tgl_srtp_stream *st;
    size_t body;
    uint32_t ssrc, e, idx;
    uint8_t iv[16], mac[20];
    tgl_slice sl;
    int fresh = 0;
    if (!s || !s->ready || !buf || !outn) return TGL_ERR_ARG;
    if (n < 8 + 4 + TGL_SRTP_RTCP_TAG || (buf[0] >> 6) != 2) return TGL_ERR_PROTO;
    body = n - 4 - TGL_SRTP_RTCP_TAG;                       /* header + payload */
    e = rd32(buf + body);
    idx = e & 0x7FFFFFFFu;
    ssrc = rd32(buf + 4);
    st = find(s->rtcp, ssrc);
    if (st) {
        uint64_t hi = st->rtcp_idx;
        if (replay_check(st, idx, hi)) return TGL_ERR_SRTP_REPLAY;
    } else fresh = 1;
    sl.p = buf; sl.n = body + 4;
    if (tgl_hmac_sha1(s->rtcp_auth, 20, &sl, 1, mac) != TGL_OK) return TGL_ERR_CRYPTO;
    if (!tgl_ct_equal(mac, buf + body + 4, TGL_SRTP_RTCP_TAG)) return TGL_ERR_SRTP_AUTH;
    if (fresh) {
        st = alloc(s->rtcp, ssrc);
        if (!st) return TGL_ERR_PROTO;
        st->rtcp_idx = idx; st->window = 1;
    } else {
        uint64_t hi = st->rtcp_idx;
        replay_update(st, idx, hi);
        if (idx > hi) st->rtcp_idx = idx;
    }
    if (e & 0x80000000u) {
        make_iv(iv, s->rtcp_salt, ssrc, 0, 0);
        iv[10] ^= (uint8_t)(idx >> 24); iv[11] ^= (uint8_t)(idx >> 16); iv[12] ^= (uint8_t)(idx >> 8); iv[13] ^= (uint8_t)idx;
        if (tgl_aes128_ctr(s->rtcp_key, iv, buf + 8, buf + 8, body - 8) != TGL_OK) return TGL_ERR_CRYPTO;
    }
    *outn = body;
    return TGL_OK;
}
