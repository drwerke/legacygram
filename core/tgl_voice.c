/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* OGG/Opus voice messages. See tgl_voice.h for the contract. */
#include "tgl_voice.h"
#include <opus/opus.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PACKET      61440            /* largest Opus packet we accept (spec maximum is 120 ms of 1275-byte frames) */
#define PAGE_MAX_PKTS   50               /* 1 s of 20 ms packets */
#define SERIAL          0x4C47524Du      /* fixed: a single logical stream, nothing to disambiguate */
#define PCM48_MAX       5760             /* 120 ms at 48 kHz */

/* Ogg CRC-32 (poly 0x04C11DB7, no reflection, init 0, no final xor), nibble at a time so there is no table to initialise
 * lazily (a lazily filled table would be a data race between two threads). */
static const uint32_t crc_tab[16] = {
    0x00000000u, 0x04c11db7u, 0x09823b6eu, 0x0d4326d9u, 0x130476dcu, 0x17c56b6bu, 0x1a864db2u, 0x1e475005u,
    0x2608edb8u, 0x22c9f00fu, 0x2f8ad6d6u, 0x2b4bcb61u, 0x350c9b64u, 0x31cd86d3u, 0x3c8ea00au, 0x384fbdbdu };
static uint32_t crc_upd(uint32_t c, const uint8_t *p, size_t n) {
    while (n--) {
        c = (c << 4) ^ crc_tab[(c >> 28) ^ (*p >> 4)];
        c = (c << 4) ^ crc_tab[(c >> 28) ^ (*p & 15)];
        p++;
    }
    return c;
}
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void wr16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

/* ---------------------------------------------------------------- waveform */

int tgl_voice_waveform_pack(const uint8_t *values, size_t n, uint8_t *out, size_t cap) {
    if ((!values && n) || !out) return TGL_ERR_ARG;
    size_t bytes = (n * 5 + 7) / 8;
    if (cap < bytes) return TGL_ERR_ARG;
    memset(out, 0, bytes);
    for (size_t i = 0; i < n; i++) {
        unsigned v = values[i] & 31u, bit = (unsigned)((i * 5) & 7);
        size_t b = (i * 5) >> 3;
        out[b] = (uint8_t)(out[b] | (v << bit));
        if (bit > 3) out[b + 1] = (uint8_t)(out[b + 1] | (v >> (8 - bit)));
    }
    return (int)bytes;
}

int tgl_voice_waveform_unpack(const uint8_t *packed, size_t nbytes, uint8_t *values, size_t max) {
    if ((!packed && nbytes) || (!values && max)) return 0;
    size_t cnt = nbytes * 8 / 5;
    if (cnt > max) cnt = max;
    for (size_t i = 0; i < cnt; i++) {
        unsigned bit = (unsigned)((i * 5) & 7);
        size_t b = (i * 5) >> 3;
        unsigned v = packed[b] >> bit;
        if (bit > 3) v |= (unsigned)packed[b + 1] << (8 - bit);   /* b+1 exists: (i+1)*5 <= nbytes*8 */
        values[i] = (uint8_t)(v & 31u);
    }
    return (int)cnt;
}

void tgl_voice_waveform_fit(const uint8_t *values, size_t n, uint8_t *out, size_t bars) {
    for (size_t i = 0; i < bars; i++) {
        if (!values || n == 0) { out[i] = 0; continue; }
        size_t a = i * n / bars, b = (i + 1) * n / bars;
        if (b <= a) b = a + 1;
        if (b > n) b = n;
        if (a >= n) a = n - 1;
        uint8_t m = 0;
        for (size_t k = a; k < b; k++) if (values[k] > m) m = values[k];
        out[i] = m;
    }
}

/* ---------------------------------------------------------------- encoder */

struct tgl_voice_enc {
    OpusEncoder *oe;
    int16_t frame[TGL_VOICE_FRAME]; int fill;
    uint8_t *out; size_t out_len, out_cap;
    /* page under construction: whole packets only */
    uint8_t seg[255]; int nseg; uint8_t *body; size_t body_len; int npk;
    uint32_t seq; int64_t frames;            /* packets encoded so far (each 960 samples at 48 kHz) */
    int preskip;                             /* 48 kHz samples */
    uint16_t *peaks; size_t npeaks, cap_peaks;   /* one per 20 ms frame of INPUT */
    int64_t fed, max_fed;                    /* input samples */
    int peak_meter;
    int finished, taken;
};

static int out_reserve(tgl_voice_enc *e, size_t extra) {
    if (extra > (size_t)TGL_VOICE_MAX_FILE || e->out_len > (size_t)TGL_VOICE_MAX_FILE - extra) return TGL_VOICE_ERR_LIMIT;
    size_t need = e->out_len + extra;
    if (need <= e->out_cap) return TGL_OK;
    size_t cap = e->out_cap ? e->out_cap : 4096;
    while (cap < need) cap *= 2;
    uint8_t *p = realloc(e->out, cap);
    if (!p) return TGL_ERR_MEM;
    e->out = p; e->out_cap = cap;
    return TGL_OK;
}

static int put_page(tgl_voice_enc *e, int flags, int64_t granule, const uint8_t *seg, int nseg, const uint8_t *body, size_t blen) {
    size_t total = 27 + (size_t)nseg + blen;
    int rc = out_reserve(e, total);
    if (rc) return rc;
    uint8_t *h = e->out + e->out_len;
    memcpy(h, "OggS", 4); h[4] = 0; h[5] = (uint8_t)flags;
    wr32(h + 6, (uint32_t)((uint64_t)granule & 0xffffffffu)); wr32(h + 10, (uint32_t)((uint64_t)granule >> 32));
    wr32(h + 14, SERIAL); wr32(h + 18, e->seq++); wr32(h + 22, 0);
    h[26] = (uint8_t)nseg;
    if (nseg) memcpy(h + 27, seg, (size_t)nseg);
    if (blen) memcpy(h + 27 + nseg, body, blen);
    wr32(h + 22, crc_upd(0, h, total));
    e->out_len += total;
    return TGL_OK;
}

static int flush_page(tgl_voice_enc *e, int eos) {
    int64_t gran = e->frames * 960;
    if (eos) {
        int64_t real = e->preskip + e->fed * 3;      /* trim the zero padding: the decoder stops here */
        if (real < gran) gran = real;
    }
    int rc = put_page(e, eos ? 4 : 0, gran, e->seg, e->nseg, e->body, e->body_len);
    e->nseg = 0; e->body_len = 0; e->npk = 0;
    return rc;
}

static int add_packet(tgl_voice_enc *e, const uint8_t *pk, int n) {
    int need = n / 255 + 1;
    if (e->npk >= PAGE_MAX_PKTS || e->nseg + need > 255) {
        int rc = flush_page(e, 0);
        if (rc) return rc;
    }
    memcpy(e->body + e->body_len, pk, (size_t)n); e->body_len += (size_t)n;
    for (int i = 0; i < n / 255; i++) e->seg[e->nseg++] = 255;
    e->seg[e->nseg++] = (uint8_t)(n % 255);
    e->npk++; e->frames++;
    return TGL_OK;
}

static int encode_frame(tgl_voice_enc *e, const int16_t *pcm) {
    uint8_t pk[1276];
    int n = opus_encode(e->oe, pcm, TGL_VOICE_FRAME, pk, sizeof pk);
    if (n < 1) return TGL_VOICE_ERR_CODEC;
    return add_packet(e, pk, n);
}

tgl_voice_enc *tgl_voice_enc_new(int max_ms, int bitrate) {
    if (max_ms <= 0) max_ms = TGL_VOICE_DEFAULT_MS;
    if (max_ms > TGL_VOICE_MAX_MS) max_ms = TGL_VOICE_MAX_MS;
    if (bitrate <= 0) bitrate = 24000;
    if (bitrate < 6000) bitrate = 6000;
    if (bitrate > 64000) bitrate = 64000;
    tgl_voice_enc *e = calloc(1, sizeof *e);
    if (!e) return NULL;
    int err = 0;
    e->body = malloc(255 * 255);
    e->oe = opus_encoder_create(TGL_VOICE_RATE, 1, OPUS_APPLICATION_VOIP, &err);
    if (!e->body || !e->oe || err != OPUS_OK) { tgl_voice_enc_free(e); return NULL; }
    opus_encoder_ctl(e->oe, OPUS_SET_BITRATE(bitrate));
    opus_encoder_ctl(e->oe, OPUS_SET_VBR(1));
    opus_encoder_ctl(e->oe, OPUS_SET_COMPLEXITY(5));           /* an iPhone 3GS has to keep up in real time */
    opus_encoder_ctl(e->oe, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
    opus_int32 look = 0;
    opus_encoder_ctl(e->oe, OPUS_GET_LOOKAHEAD(&look));
    if (look < 0 || look > 2000) { tgl_voice_enc_free(e); return NULL; }
    e->preskip = look * 3;                                     /* 16 kHz -> 48 kHz */
    e->max_fed = (int64_t)max_ms * (TGL_VOICE_RATE / 1000);
    /* OpusHead and OpusTags, each alone on its page (RFC 7845 section 3) */
    uint8_t head[19]; memcpy(head, "OpusHead", 8); head[8] = 1; head[9] = 1;
    wr16(head + 10, (unsigned)e->preskip); wr32(head + 12, TGL_VOICE_RATE); wr16(head + 16, 0); head[18] = 0;
    uint8_t tags[8 + 4 + 10 + 4]; memcpy(tags, "OpusTags", 8); wr32(tags + 8, 10); memcpy(tags + 12, "Legacygram", 10); wr32(tags + 22, 0);
    uint8_t seg[1];
    int ok = 1;
    seg[0] = sizeof head; ok = ok && put_page(e, 2, 0, seg, 1, head, sizeof head) == TGL_OK;
    seg[0] = sizeof tags; ok = ok && put_page(e, 0, 0, seg, 1, tags, sizeof tags) == TGL_OK;
    if (!ok) { tgl_voice_enc_free(e); return NULL; }
    return e;
}

void tgl_voice_enc_free(tgl_voice_enc *e) {
    if (!e) return;
    if (e->oe) opus_encoder_destroy(e->oe);
    if (e->out) { memset(e->out, 0, e->out_cap); free(e->out); }   /* the speech of a user: do not leave it behind in freed memory */
    free(e->body); free(e->peaks);
    memset(e->frame, 0, sizeof e->frame);
    free(e);
}

static int peaks_add(tgl_voice_enc *e, int pk) {
    if (e->npeaks == e->cap_peaks) {
        size_t cap = e->cap_peaks ? e->cap_peaks * 2 : 1024;
        uint16_t *p = realloc(e->peaks, cap * sizeof *p);
        if (!p) return TGL_ERR_MEM;
        e->peaks = p; e->cap_peaks = cap;
    }
    e->peaks[e->npeaks++] = (uint16_t)(pk > 32767 ? 32767 : pk);
    return TGL_OK;
}

int tgl_voice_enc_feed(tgl_voice_enc *e, const int16_t *pcm, size_t n) {
    if (!e || (!pcm && n)) return TGL_ERR_ARG;
    if (e->finished) return TGL_VOICE_ERR_STATE;
    int rc = TGL_OK;
    if ((int64_t)n > e->max_fed - e->fed) { n = (size_t)(e->max_fed - e->fed); rc = TGL_VOICE_ERR_LIMIT; }
    for (size_t i = 0; i < n; i++) {
        int16_t s = pcm[i];
        int a = s < 0 ? -(int)s : s;
        if (a > e->peak_meter) e->peak_meter = a;
        e->frame[e->fill++] = s;
        e->fed++;
        if (e->fill == TGL_VOICE_FRAME) {
            int pk = 0;
            for (int k = 0; k < TGL_VOICE_FRAME; k++) { int v = e->frame[k] < 0 ? -(int)e->frame[k] : e->frame[k]; if (v > pk) pk = v; }
            int r = peaks_add(e, pk);
            if (!r) r = encode_frame(e, e->frame);
            e->fill = 0;
            if (r) return r;
        }
    }
    return rc;
}

int tgl_voice_enc_ms(const tgl_voice_enc *e) { return e ? (int)(e->fed / (TGL_VOICE_RATE / 1000)) : 0; }
int tgl_voice_enc_peak(tgl_voice_enc *e) { if (!e) return 0; int p = e->peak_meter; e->peak_meter = 0; return p; }
const uint8_t *tgl_voice_enc_data(const tgl_voice_enc *e, size_t *len) {
    if (len) *len = e ? e->out_len : 0;
    return e ? e->out : NULL;
}

int tgl_voice_enc_finish(tgl_voice_enc *e, tgl_voice_info *info) {
    if (!e) return TGL_ERR_ARG;
    if (e->finished) return TGL_VOICE_ERR_STATE;
    if (e->fed < TGL_VOICE_RATE / 10) return TGL_VOICE_ERR_EMPTY;
    int64_t fed = e->fed;
    if (e->fill) {
        int pk = 0;
        for (int k = 0; k < e->fill; k++) { int v = e->frame[k] < 0 ? -(int)e->frame[k] : e->frame[k]; if (v > pk) pk = v; }
        int rc = peaks_add(e, pk);
        if (rc) return rc;
        memset(e->frame + e->fill, 0, (size_t)(TGL_VOICE_FRAME - e->fill) * sizeof e->frame[0]);
        e->fill = 0;
        if ((rc = encode_frame(e, e->frame))) return rc;
    }
    /* The encoder delays the signal by the lookahead: feed silence until the last real sample has been emitted. */
    int16_t zero[TGL_VOICE_FRAME]; memset(zero, 0, sizeof zero);
    while (e->frames * 960 < e->preskip + fed * 3) { int rc = encode_frame(e, zero); if (rc) return rc; }
    int rc = flush_page(e, 1);
    if (rc) return rc;
    e->finished = 1;
    if (info) {
        memset(info, 0, sizeof *info);
        info->duration_ms = (int)(fed / (TGL_VOICE_RATE / 1000));
        info->bytes = e->out_len;
        /* 100 bars: the loudest 20 ms frame of each slice, scaled to 0..31 against the loudest slice (but never boosting
         * very quiet recordings above a floor, so room noise does not become a full-height wall). */
        size_t n = e->npeaks; unsigned bins[TGL_VOICE_WAVE_VALUES], mx = 0;
        for (size_t i = 0; i < TGL_VOICE_WAVE_VALUES; i++) {
            size_t a = i * n / TGL_VOICE_WAVE_VALUES, b = (i + 1) * n / TGL_VOICE_WAVE_VALUES;
            if (b <= a) b = a + 1;
            if (b > n) b = n;
            if (a >= n) a = n - 1;
            unsigned m = 0;
            for (size_t k = a; k < b; k++) if (e->peaks[k] > m) m = e->peaks[k];
            bins[i] = m; if (m > mx) mx = m;
        }
        unsigned ref = mx < 1024 ? 1024 : mx;
        for (size_t i = 0; i < TGL_VOICE_WAVE_VALUES; i++) info->wave_values[i] = (uint8_t)((bins[i] * 31u + ref / 2) / ref);
        tgl_voice_waveform_pack(info->wave_values, TGL_VOICE_WAVE_VALUES, info->waveform, sizeof info->waveform);
    }
    return TGL_OK;
}

int tgl_voice_enc_take(tgl_voice_enc *e, uint8_t **data, size_t *len) {
    if (!e || !data || !len) return TGL_ERR_ARG;
    if (!e->finished || e->taken) return TGL_VOICE_ERR_STATE;
    *data = e->out; *len = e->out_len;
    e->out = NULL; e->out_len = e->out_cap = 0; e->taken = 1;
    return TGL_OK;
}

/* ---------------------------------------------------------------- demuxer + decoder */

typedef struct { uint32_t off, len, start; } pkt_t;      /* start: 48 kHz sample index of the packet's first sample */

struct tgl_voice_dec {
    uint8_t *pay; size_t pay_len;
    pkt_t *pk; size_t npk;
    int channels, preskip, gain, rate;
    int64_t total48;                 /* playable samples at 48 kHz, after pre-skip and end trimming */
    int64_t total_out, pos;          /* at the output rate */
    OpusDecoder *od; int need_reset;
    size_t idx;                      /* next packet to decode */
    int64_t skip;                    /* output frames still to throw away (pre-skip, seek pre-roll) */
    int16_t tmp[PCM48_MAX]; int tmp_pos, tmp_n;
};

typedef struct {
    uint8_t *pay; size_t pay_len;
    pkt_t *pk; size_t npk, cap_pk;
    int state;                       /* 0 head, 1 tags, 2 audio */
    int channels, preskip, gain;
    int64_t sum48;
    size_t cur_len;                  /* bytes of the packet being assembled */
    size_t cur_off;
    uint8_t tag8[8];                 /* first bytes of OpusTags (the packet itself is never stored: it may be large) */
} scan_t;

static int scan_packet(scan_t *s) {
    if (s->state == 0) {
        const uint8_t *h = s->pay + s->cur_off;
        if (s->cur_len < 19 || memcmp(h, "OpusHead", 8) != 0) return TGL_VOICE_ERR_FORMAT;
        if ((h[8] & 0xF0) != 0) return TGL_VOICE_ERR_UNSUPPORTED;      /* major version != 0 */
        s->channels = h[9];
        s->preskip = h[10] | h[11] << 8;
        s->gain = (int16_t)(h[16] | h[17] << 8);
        int fam = h[18];
        if (s->channels < 1) return TGL_VOICE_ERR_FORMAT;
        if (s->channels > 2) return TGL_VOICE_ERR_UNSUPPORTED;
        if (fam == 1) { if (s->cur_len < 21u + (unsigned)s->channels) return TGL_VOICE_ERR_FORMAT; }
        else if (fam != 0) return TGL_VOICE_ERR_UNSUPPORTED;
        s->pay_len = s->cur_off;                                      /* header bytes are not audio */
        s->state = 1;
        return TGL_OK;
    }
    if (s->state == 1) {
        if (s->cur_len < 8 || memcmp(s->tag8, "OpusTags", 8) != 0) return TGL_VOICE_ERR_FORMAT;
        s->pay_len = s->cur_off; s->state = 2;
        return TGL_OK;
    }
    if (s->cur_len == 0) return TGL_VOICE_ERR_FORMAT;
    int nb = opus_packet_get_nb_samples(s->pay + s->cur_off, (opus_int32)s->cur_len, 48000);
    if (nb <= 0) return TGL_VOICE_ERR_FORMAT;
    if (s->sum48 + nb > (int64_t)TGL_VOICE_MAX_MS * 48) return TGL_VOICE_ERR_LIMIT;
    if (s->npk == s->cap_pk) {
        size_t cap = s->cap_pk ? s->cap_pk * 2 : 512;
        pkt_t *p = realloc(s->pk, cap * sizeof *p);
        if (!p) return TGL_ERR_MEM;
        s->pk = p; s->cap_pk = cap;
    }
    s->pk[s->npk].off = (uint32_t)s->cur_off; s->pk[s->npk].len = (uint32_t)s->cur_len; s->pk[s->npk].start = (uint32_t)s->sum48;
    s->npk++; s->sum48 += nb;
    return TGL_OK;
}

static int scan_file(const uint8_t *d, size_t len, scan_t *s, int64_t *final_granule) {
    size_t p = 0; int have = 0, eos = 0, in_pkt = 0; uint32_t serial = 0, seq_next = 0;
    int64_t last_gran = -1;
    while (p < len && !eos) {
        size_t rem = len - p;
        if (rem < 27) return have ? TGL_VOICE_ERR_TRUNCATED : TGL_VOICE_ERR_FORMAT;
        const uint8_t *h = d + p;
        if (memcmp(h, "OggS", 4) != 0 || h[4] != 0 || (h[5] & ~7u)) return TGL_VOICE_ERR_FORMAT;
        size_t nseg = h[26];
        if (rem < 27 + nseg) return TGL_VOICE_ERR_TRUNCATED;
        size_t blen = 0;
        for (size_t i = 0; i < nseg; i++) blen += h[27 + i];
        size_t total = 27 + nseg + blen;
        if (rem < total) return TGL_VOICE_ERR_TRUNCATED;
        uint32_t crc = rd32(h + 22);
        uint32_t c = crc_upd(0, h, 22);
        static const uint8_t z4[4] = {0, 0, 0, 0};
        c = crc_upd(c, z4, 4);
        c = crc_upd(c, h + 26, total - 26);
        if (c != crc) return TGL_VOICE_ERR_FORMAT;
        int flags = h[5];
        uint32_t ser = rd32(h + 14), seq = rd32(h + 18);
        int64_t gran = (int64_t)((uint64_t)rd32(h + 6) | (uint64_t)rd32(h + 10) << 32);
        if (!have) {
            if (!(flags & 2) || (flags & 1)) return TGL_VOICE_ERR_FORMAT;   /* must open with a BOS page, not a continuation */
            have = 1; serial = ser; seq_next = seq;
        } else if (ser != serial) { p += total; continue; }                  /* another logical stream: not ours, skipped */
        else if (flags & 2) return TGL_VOICE_ERR_FORMAT;
        if (seq != seq_next) return TGL_VOICE_ERR_FORMAT;                    /* lost or reordered page */
        seq_next = seq + 1;
        if (in_pkt != (flags & 1)) return TGL_VOICE_ERR_FORMAT;           /* continuation flag must match the previous page */
        const uint8_t *b = h + 27 + nseg;
        int ended = 0;
        for (size_t i = 0; i < nseg; i++) {
            size_t l = h[27 + i];
            if (s->cur_len == 0 && !in_pkt) s->cur_off = s->pay_len;
            if (s->cur_len + l > MAX_PACKET) {
                if (s->state != 1) return TGL_VOICE_ERR_FORMAT;   /* OpusTags may be large (cover art): it is never stored */
            }
            if (s->state != 1) { memcpy(s->pay + s->pay_len, b, l); s->pay_len += l; }
            else for (size_t k = 0; k < l && s->cur_len + k < 8; k++) s->tag8[s->cur_len + k] = b[k];
            if (s->state == 0 && s->cur_len + l > 1024) return TGL_VOICE_ERR_FORMAT;
            s->cur_len += l; b += l;
            if (l < 255) {
                int rc = scan_packet(s);
                if (rc) return rc;
                s->cur_len = 0; in_pkt = 0; ended++;
            } else in_pkt = 1;
        }
        if (nseg && h[27 + nseg - 1] != 255) in_pkt = 0;
        if (ended && gran < 0) return TGL_VOICE_ERR_FORMAT;
        if (s->state == 2 && gran >= 0) {
            if (gran < last_gran || gran > s->sum48) return TGL_VOICE_ERR_FORMAT;
            last_gran = gran;
        }
        if (flags & 4) { if (in_pkt) return TGL_VOICE_ERR_TRUNCATED; eos = 1; }
        p += total;
    }
    /* Files from other encoders or bots may lack the EOS flag. The media layer already checks the full size, so a stream that
     * ends exactly on a page boundary with no packet left open is accepted; a page or packet cut in the middle stays an error
     * (returned above, or here when a packet is still continued). */
    if (!eos && in_pkt) return TGL_VOICE_ERR_TRUNCATED;
    if (s->state != 2 || s->npk == 0) return s->state == 2 ? TGL_VOICE_ERR_EMPTY : TGL_VOICE_ERR_FORMAT;
    *final_granule = last_gran;
    return TGL_OK;
}

int tgl_voice_dec_open(const uint8_t *data, size_t len, int rate, tgl_voice_dec **out) {
    if (!out) return TGL_ERR_ARG;
    *out = NULL;
    if (!data || len == 0 || (rate != 8000 && rate != 12000 && rate != 16000 && rate != 24000 && rate != 48000)) return TGL_ERR_ARG;
    if (len > (size_t)TGL_VOICE_MAX_FILE) return TGL_VOICE_ERR_LIMIT;
    scan_t s; memset(&s, 0, sizeof s);
    s.pay = malloc(len);                      /* the audio is a subset of the file, so len bytes always suffice */
    if (!s.pay) return TGL_ERR_MEM;
    int64_t gran = -1;
    int rc = scan_file(data, len, &s, &gran);
    if (rc == TGL_OK) {
        int64_t end = s.sum48;
        if (gran >= 0 && gran < end) end = gran;                  /* trimmed last packet (or a stream whose last page says so) */
        end -= s.preskip;
        if (end <= 0) rc = TGL_VOICE_ERR_EMPTY;
        else {
            tgl_voice_dec *d = calloc(1, sizeof *d);
            if (!d) rc = TGL_ERR_MEM;
            else {
                d->pay = s.pay; d->pay_len = s.pay_len; d->pk = s.pk; d->npk = s.npk;
                d->channels = s.channels; d->preskip = s.preskip; d->gain = s.gain; d->rate = rate;
                d->total48 = end; d->total_out = end * rate / 48000;
                tgl_voice_dec_seek_ms(d, 0);
                *out = d;
                return TGL_OK;
            }
        }
    }
    free(s.pay); free(s.pk);
    return rc;
}

void tgl_voice_dec_free(tgl_voice_dec *d) {
    if (!d) return;
    if (d->od) opus_decoder_destroy(d->od);
    if (d->pay) { memset(d->pay, 0, d->pay_len); free(d->pay); }
    free(d->pk);
    memset(d->tmp, 0, sizeof d->tmp);
    free(d);
}

int tgl_voice_dec_duration_ms(const tgl_voice_dec *d) { return d ? (int)(d->total48 / 48) : 0; }
int tgl_voice_dec_channels(const tgl_voice_dec *d) { return d ? d->channels : 0; }
int tgl_voice_dec_position_ms(const tgl_voice_dec *d) { return d ? (int)(d->pos * 1000 / d->rate) : 0; }

int tgl_voice_dec_seek_ms(tgl_voice_dec *d, int ms) {
    if (!d) return TGL_ERR_ARG;
    int64_t t = ms < 0 ? 0 : (int64_t)ms * d->rate / 1000;
    if (t > d->total_out) t = d->total_out;
    int64_t t48 = t * 48000 / d->rate + d->preskip;          /* position in the decoder's own timeline */
    int64_t from = t48 - 3840;                               /* 80 ms of pre-roll so the codec state has converged */
    if (from < 0) from = 0;
    size_t lo = 0, hi = d->npk;                              /* last packet with start <= from */
    while (hi - lo > 1) { size_t mid = lo + (hi - lo) / 2; if ((int64_t)d->pk[mid].start <= from) lo = mid; else hi = mid; }
    d->idx = lo;
    d->skip = (t48 - (int64_t)d->pk[lo].start) * d->rate / 48000;
    d->pos = t; d->tmp_pos = d->tmp_n = 0; d->need_reset = 1;
    return TGL_OK;
}

int tgl_voice_dec_read(tgl_voice_dec *d, int16_t *pcm, int max_frames) {
    if (!d || (!pcm && max_frames > 0) || max_frames < 0) return TGL_ERR_ARG;
    int done = 0;
    while (done < max_frames && d->pos < d->total_out) {
        if (d->tmp_pos < d->tmp_n) {
            int64_t n = d->tmp_n - d->tmp_pos;
            if (n > max_frames - done) n = max_frames - done;
            if (n > d->total_out - d->pos) n = d->total_out - d->pos;       /* end trimming */
            memcpy(pcm + done, d->tmp + d->tmp_pos, (size_t)n * sizeof(int16_t));
            d->tmp_pos += (int)n; done += (int)n; d->pos += n;
            continue;
        }
        if (d->idx >= d->npk) break;                         /* index shorter than the declared length: stop cleanly */
        if (!d->od) {
            int err = 0;
            d->od = opus_decoder_create(d->rate, 1, &err);   /* 1 channel: a stereo packet is downmixed by libopus */
            if (!d->od || err != OPUS_OK) { d->od = NULL; return TGL_ERR_MEM; }
            opus_decoder_ctl(d->od, OPUS_SET_GAIN(d->gain));
            d->need_reset = 0;
        } else if (d->need_reset) { opus_decoder_ctl(d->od, OPUS_RESET_STATE); opus_decoder_ctl(d->od, OPUS_SET_GAIN(d->gain)); d->need_reset = 0; }
        const pkt_t *p = &d->pk[d->idx++];
        int r = opus_decode(d->od, d->pay + p->off, (opus_int32)p->len, d->tmp, PCM48_MAX * d->rate / 48000, 0);
        if (r < 0) return TGL_VOICE_ERR_CODEC;
        d->tmp_n = r; d->tmp_pos = 0;
        if (d->skip > 0) { int s = d->skip > r ? r : (int)d->skip; d->tmp_pos = s; d->skip -= s; }
    }
    return done;
}
