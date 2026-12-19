/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_jitter.h"
#include <stdlib.h>
#include <string.h>

typedef struct { int used; uint32_t seq, ts, dur; uint16_t len; uint8_t data[TGL_JB_MAX_PAYLOAD]; } slot;

struct tgl_jb {
    tgl_jb_cfg cfg; int rate;
    slot s[TGL_JB_SLOTS];
    int have_first, started;
    uint32_t next_seq, max_seq;                 /* extended sequence numbers */
    int have_ts; uint32_t exp_ts, last_dur; int delivered;     /* delivered: next_seq - 1 was handed out as a PACKET */
    int target_ms;
    int64_t first_arrival, last_trouble_ms, last_up_ms;
    int have_transit; int32_t transit; uint32_t jit16;          /* RFC 3550 estimate x16, in clock units */
    int plc_run, excess;
    tgl_jb_stats st;
};

static slot *find(tgl_jb *jb, uint32_t seq)
{
    slot *p = &jb->s[seq % TGL_JB_SLOTS];
    return p->used && p->seq == seq ? p : NULL;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static int to_ms(const tgl_jb *jb, uint32_t samples) { return (int)(((uint64_t)samples * 1000) / (uint32_t)jb->rate); }

tgl_jb *tgl_jb_new(const tgl_jb_cfg *cfg, int clock_rate)
{
    tgl_jb *jb;
    if (clock_rate < 8000 || clock_rate > 96000) return NULL;
    jb = (tgl_jb *)calloc(1, sizeof *jb);
    if (!jb) return NULL;
    if (cfg) jb->cfg = *cfg;
    if (jb->cfg.min_ms <= 0) jb->cfg.min_ms = 40;
    if (jb->cfg.max_ms < jb->cfg.min_ms) jb->cfg.max_ms = jb->cfg.min_ms > 200 ? jb->cfg.min_ms : 200;
    if (jb->cfg.start_ms <= 0) jb->cfg.start_ms = 60;
    jb->cfg.start_ms = clampi(jb->cfg.start_ms, jb->cfg.min_ms, jb->cfg.max_ms);
    jb->rate = clock_rate;
    jb->target_ms = jb->cfg.start_ms;
    return jb;
}

void tgl_jb_free(tgl_jb *jb) { free(jb); }

void tgl_jb_reset(tgl_jb *jb)
{
    int i;
    for (i = 0; i < TGL_JB_SLOTS; i++) jb->s[i].used = 0;
    jb->have_first = jb->started = jb->have_ts = jb->delivered = jb->have_transit = 0;
    jb->plc_run = jb->excess = 0;
    jb->next_seq = jb->max_seq = 0;
    jb->jit16 = 0;
}

static int depth_ms(const tgl_jb *jb)
{
    uint32_t q, total = 0;
    if (!jb->have_first) return 0;
    for (q = jb->next_seq; q != jb->max_seq + 1 && q - jb->next_seq < TGL_JB_SLOTS; q++) {
        const slot *p = &jb->s[q % TGL_JB_SLOTS];
        if (p->used && p->seq == q) total += p->dur;
    }
    return to_ms(jb, total);
}

static void trouble(tgl_jb *jb, int64_t now, int grow)
{
    jb->last_trouble_ms = now;
    if (grow && now - jb->last_up_ms >= 1000) { jb->target_ms = clampi(jb->target_ms + 20, jb->cfg.min_ms, jb->cfg.max_ms); jb->last_up_ms = now; }
}

int tgl_jb_put(tgl_jb *jb, uint16_t seq, uint32_t ts, const uint8_t *data, size_t len, uint32_t dur, int64_t now)
{
    uint32_t ext;
    slot *p;
    if (!data || len == 0 || len > TGL_JB_MAX_PAYLOAD || dur == 0 || dur > (uint32_t)jb->rate * 2) return -1;
    if (!jb->have_first) {
        jb->have_first = 1; jb->max_seq = jb->next_seq = 0x10000u + seq; jb->first_arrival = now;
        ext = jb->max_seq;
    } else {
        int32_t d = (int16_t)(uint16_t)(seq - (uint16_t)jb->max_seq);
        if (d > 1000 || d < -1000) { jb->st.resets++; tgl_jb_reset(jb); return tgl_jb_put(jb, seq, ts, data, len, dur, now); }
        ext = jb->max_seq + (uint32_t)d;
    }
    /* interarrival jitter, RFC 3550 (clock units) */
    {
        int32_t tr = (int32_t)((uint32_t)(now * (jb->rate / 1000)) - ts);
        if (jb->have_transit) {
            int64_t dd = (int32_t)((uint32_t)tr - (uint32_t)jb->transit);
            if (dd < 0) dd = -dd;
            jb->jit16 = (uint32_t)((int64_t)jb->jit16 + dd - (int64_t)(jb->jit16 >> 4));
        }
        jb->transit = tr; jb->have_transit = 1;
    }
    if ((jb->started || jb->have_ts) && ext < jb->next_seq) { jb->st.late++; trouble(jb, now, 1); return 1; }
    if (!jb->started && !jb->have_ts && ext < jb->next_seq) jb->next_seq = ext;      /* reordered before playout began */
    if (ext - jb->next_seq >= TGL_JB_SLOTS - 4) {                    /* the sender is far ahead: skip what cannot be kept */
        jb->st.overflow++;
        jb->next_seq = ext - (TGL_JB_SLOTS / 2);
        jb->delivered = 0;
        { uint32_t q; for (q = 0; q < TGL_JB_SLOTS; q++) if (jb->s[q].used && (int32_t)(jb->s[q].seq - jb->next_seq) < 0) jb->s[q].used = 0; }
    }
    p = &jb->s[ext % TGL_JB_SLOTS];
    if (p->used && p->seq == ext) { jb->st.duplicate++; return 2; }
    p->used = 1; p->seq = ext; p->ts = ts; p->dur = dur; p->len = (uint16_t)len; memcpy(p->data, data, len);
    if ((int32_t)(ext - jb->max_seq) > 0) jb->max_seq = ext;
    jb->st.received++;
    {   /* a sender that bursts (or packets of absurd length) must not stretch the delay without limit: keep at most twice the maximum */
        int guard;
        for (guard = 0; guard < TGL_JB_SLOTS && depth_ms(jb) > 2 * jb->cfg.max_ms && (int32_t)(jb->max_seq - jb->next_seq) > 0; guard++) {
            slot *o = find(jb, jb->next_seq);
            if (o) o->used = 0;
            jb->next_seq++; jb->delivered = 0; jb->have_ts = jb->have_ts && jb->started; jb->st.overflow++;
        }
    }
    return 0;
}

static void adapt(tgl_jb *jb, int64_t now)
{
    int jit_ms = (int)(((uint64_t)(jb->jit16 >> 4) * 1000) / (uint32_t)jb->rate);
    int est = clampi(20 + 4 * jit_ms, jb->cfg.min_ms, jb->cfg.max_ms);
    jb->st.jitter_ms = jit_ms;
    if (est > jb->target_ms) jb->target_ms = (est + 19) / 20 * 20 > jb->cfg.max_ms ? jb->cfg.max_ms : (est + 19) / 20 * 20;
    else if (jb->target_ms > est && now - jb->last_trouble_ms > 8000 && now - jb->last_up_ms > 8000) {
        jb->target_ms = clampi(jb->target_ms - 20, jb->cfg.min_ms, jb->cfg.max_ms);
        jb->last_up_ms = now;                                      /* one step per 8 s */
    }
}

int tgl_jb_get(tgl_jb *jb, int64_t now, tgl_jb_out *out)
{
    slot *p;
    memset(out, 0, sizeof *out);
    out->kind = TGL_JB_EMPTY;
    if (!jb->have_first) return 0;
    adapt(jb, now);
    if (!jb->started) {
        int d = depth_ms(jb);
        if (d == 0) return 0;
        if (d < jb->target_ms && now - jb->first_arrival < jb->target_ms + 60) return 0;
        jb->started = 1; jb->plc_run = 0; jb->excess = 0;
        if (!jb->have_ts) jb->delivered = 0;
    }
    /* clock drift: a queue that stays well above the target loses one packet every 0.5 s */
    if (depth_ms(jb) > jb->target_ms + 60) {
        if (++jb->excess >= 25 && find(jb, jb->next_seq) && find(jb, jb->next_seq + 1)) {
            find(jb, jb->next_seq)->used = 0;
            jb->next_seq++; jb->delivered = 0; jb->excess = 0; jb->st.dropped_fast++;
            jb->have_ts = 0;
        }
    } else jb->excess = 0;
    p = find(jb, jb->next_seq);
    if (p) {
        if (jb->have_ts && jb->delivered) {                       /* a DTX pause: contiguous sequence numbers, jumped time stamp */
            int32_t gap = (int32_t)(p->ts - jb->exp_ts);
            if (gap >= (int32_t)(jb->rate / 100) && gap <= jb->rate * 4) {
                out->kind = TGL_JB_GAP; out->samples = (uint32_t)gap; jb->exp_ts = p->ts; jb->st.gaps++;
                return 0;
            }
        }
        out->kind = TGL_JB_PACKET; out->data = p->data; out->len = p->len; out->samples = p->dur;
        jb->exp_ts = p->ts + p->dur; jb->last_dur = p->dur; jb->have_ts = 1; jb->delivered = 1;
        p->used = 0;
        jb->next_seq++; jb->plc_run = 0;
        return 0;
    }
    if ((int32_t)(jb->max_seq - jb->next_seq) > 0) {              /* later packets are here: this one is lost */
        slot *nx = find(jb, jb->next_seq + 1);
        out->samples = jb->last_dur ? jb->last_dur : (uint32_t)jb->rate / 50;
        if (nx) { out->kind = TGL_JB_LOST_FEC; out->data = nx->data; out->len = nx->len; jb->st.fec++; }
        else { out->kind = TGL_JB_LOST_PLC; jb->st.plc++; }
        jb->st.lost++; trouble(jb, now, 0);
        jb->exp_ts += out->samples; jb->next_seq++; jb->delivered = 0;
        return 0;
    }
    /* dry: conceal for a while, then rebuffer */
    if (++jb->plc_run > 5) {
        jb->started = 0; jb->st.underruns++; trouble(jb, now, 1);
        jb->first_arrival = now; jb->plc_run = 0; jb->delivered = 0;     /* after a dry spell the time stamps carry no information about a pause */
        return 0;
    }
    out->kind = TGL_JB_LOST_PLC; out->samples = jb->last_dur ? jb->last_dur : (uint32_t)jb->rate / 50;
    jb->st.plc++;
    return 0;
}

void tgl_jb_stats_get(const tgl_jb *jb, tgl_jb_stats *s)
{
    *s = jb->st;
    s->target_ms = jb->target_ms;
    s->depth_ms = depth_ms(jb);
}
