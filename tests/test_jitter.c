/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Host tests for core/tgl_jitter.c on a simulated clock: a sender of 20 ms packets, a network that loses, reorders, duplicates and
 * delays them, and a player that asks for audio every 20 ms. Checks what the player hears (order, no repeats, how much is lost or
 * concealed, how late it starts), the adaptation of the delay, DTX pauses, sequence wrap, a clock that runs fast, late and duplicate
 * packets, resets, and a million random operations. */
#include "tgl_jitter.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check_fail(const char *f, int l, const char *e) { fprintf(stderr, "FAIL %s:%d: %s\n", f, l, e); exit(1); }
#define CHECK(c) do { if (!(c)) check_fail(__FILE__, __LINE__, #c); } while (0)

static unsigned rng = 1;
static unsigned rnd(void) { rng = rng * 1664525u + 1013904223u; return rng >> 8; }

typedef struct { int64_t at; uint16_t seq; int id; } ev;       /* a packet in flight */
typedef struct {
    unsigned played, lost_fec, lost_plc, gaps, empty;           /* what the player got */
    int64_t first_play;                                        /* time of the first PACKET */
    int order_ok, dup_played;                                  /* delivered ids strictly increasing, no id twice */
    int last_id;
} heard;

/* payload = 4 bytes of the packet id so the player can check the order */
static void put_packet(tgl_jb *jb, int id, uint16_t seq, int64_t now, int *rc)
{
    uint8_t d[4] = { (uint8_t)(id >> 24), (uint8_t)(id >> 16), (uint8_t)(id >> 8), (uint8_t)id };
    int r = tgl_jb_put(jb, seq, 960u * (uint32_t)id, d, 4, 960, now);
    if (rc) *rc = r;
}

static int id_of(const tgl_jb_out *o) { return (int)((uint32_t)o->data[0] << 24 | o->data[1] << 16 | o->data[2] << 8 | o->data[3]); }

/* runs `total` packets through a network and a player; netfn decides the fate of packet id: returns delay in ms, or -1 for lost
 * (dup[0] = 1 sends a second copy 5 ms later) */
typedef int (*netfn)(int id, int *dup);
static heard run(tgl_jb *jb, int total, netfn net, uint16_t seq0, int64_t *end_ms)
{
    ev q[4096];
    int nq = 0, next_id = 0, i;
    int64_t t;
    heard h;
    memset(&h, 0, sizeof h);
    h.order_ok = 1; h.last_id = -1; h.first_play = -1;
    for (t = 0; t < (int64_t)total * 20 + 3000; t += 10) {
        /* the sender */
        while (next_id < total && (int64_t)next_id * 20 <= t) {
            int dup = 0, d = net(next_id, &dup);
            if (d >= 0 && nq < 4090) { q[nq].at = (int64_t)next_id * 20 + d; q[nq].seq = (uint16_t)(seq0 + next_id); q[nq].id = next_id; nq++; if (dup) { q[nq] = q[nq - 1]; q[nq].at += 5; nq++; } }
            next_id++;
        }
        /* the network delivers */
        for (i = 0; i < nq; i++) if (q[i].at <= t) { put_packet(jb, q[i].id, q[i].seq, t, NULL); q[i] = q[--nq]; i--; }
        /* the player: one request per 20 ms */
        if (t % 20 == 0 && t > 0 && h.last_id < total - 1) {
            tgl_jb_out o;
            tgl_jb_get(jb, t, &o);
            switch (o.kind) {
            case TGL_JB_PACKET: {
                int id = id_of(&o);
                if (h.first_play < 0) h.first_play = t;
                if (id <= h.last_id) { h.order_ok = 0; if (id == h.last_id) h.dup_played++; }
                h.last_id = id; h.played++;
                break;
            }
            case TGL_JB_LOST_FEC: h.lost_fec++; CHECK(o.data && o.len == 4); break;
            case TGL_JB_LOST_PLC: h.lost_plc++; break;
            case TGL_JB_GAP: h.gaps++; break;
            default: h.empty++; break;
            }
        }
    }
    if (end_ms) *end_ms = t;
    return h;
}

static int net_perfect(int id, int *dup) { (void)id; (void)dup; return 5; }
static int net_loss10(int id, int *dup) { (void)id; (void)dup; return rnd() % 10 == 0 ? -1 : 5; }
static int net_reorder(int id, int *dup) { (void)dup; return id % 4 == 1 ? 45 : 5; }                 /* every fourth packet is 40 ms late: arrives behind two others */
static int net_jitter(int id, int *dup) { (void)id; (void)dup; return 5 + (int)(rnd() % 61); }       /* 0..60 ms of jitter */
static int net_dups(int id, int *dup) { (void)id; *dup = rnd() % 3 == 0; return 5; }
static int net_burst(int id, int *dup) { (void)dup; return (id % 100 >= 50 && id % 100 < 54) ? -1 : 5; }   /* 4 lost in a row every 100 */

static void test_perfect(void)
{
    tgl_jb *jb = tgl_jb_new(NULL, 48000);
    tgl_jb_stats s;
    heard h;
    CHECK(jb);
    h = run(jb, 500, net_perfect, 100, NULL);
    tgl_jb_stats_get(jb, &s);
    CHECK(h.order_ok && h.played == 500 && h.lost_fec == 0 && h.lost_plc == 0 && h.gaps == 0 && s.underruns == 0 && s.late == 0 && s.duplicate == 0);
    CHECK(h.first_play >= 0 && h.first_play <= 120);               /* about the 60 ms target after the first packet, never a second */
    CHECK(s.target_ms == 40 || s.target_ms == 60);                 /* settles at the floor when there is no jitter */
    tgl_jb_free(jb);
}

static void test_loss(void)
{
    tgl_jb *jb = tgl_jb_new(NULL, 48000);
    tgl_jb_stats s;
    heard h;
    rng = 7;
    h = run(jb, 1000, net_loss10, 0, NULL);
    tgl_jb_stats_get(jb, &s);
    CHECK(h.order_ok);
    CHECK(s.lost > 60 && s.lost < 140);                            /* about 10 % */
    CHECK(h.lost_fec == s.fec && h.played + s.lost >= 995 && h.played + s.lost <= 1000);
    CHECK(h.lost_fec > h.lost_plc * 3);                            /* isolated losses can be repaired from the next packet */
    tgl_jb_free(jb);

    jb = tgl_jb_new(NULL, 48000);
    h = run(jb, 1000, net_burst, 0, NULL);
    tgl_jb_stats_get(jb, &s);
    CHECK(h.order_ok && s.lost == 40 && s.fec == 10 && h.played == 960);                 /* only the last of each burst has a successor to carry FEC */
    tgl_jb_free(jb);
}

static void test_reorder_dup(void)
{
    tgl_jb *jb = tgl_jb_new(NULL, 48000);
    tgl_jb_stats s;
    heard h = run(jb, 400, net_reorder, 65500, NULL);               /* also crosses the 16-bit wrap */
    tgl_jb_stats_get(jb, &s);
    CHECK(h.order_ok && h.played == 400 && h.lost_fec + h.lost_plc == 0 && s.late == 0);
    tgl_jb_free(jb);
    jb = tgl_jb_new(NULL, 48000);
    rng = 3;
    h = run(jb, 400, net_dups, 0, NULL);
    tgl_jb_stats_get(jb, &s);
    CHECK(h.order_ok && h.dup_played == 0 && h.played == 400 && s.duplicate > 80);
    tgl_jb_free(jb);
}

static void test_jitter(void)
{
    tgl_jb *jb = tgl_jb_new(NULL, 48000);
    tgl_jb_stats s;
    heard h;
    rng = 11;
    h = run(jb, 1500, net_jitter, 0, NULL);
    tgl_jb_stats_get(jb, &s);
    CHECK(h.order_ok);
    CHECK(s.target_ms >= 100 && s.target_ms <= 200);               /* it learned that 60 ms of jitter needs a deep buffer */
    CHECK(s.jitter_ms > 5 && s.jitter_ms < 40);
    CHECK((h.lost_fec + h.lost_plc) * 100 < h.played * 8);         /* under 8 % concealed once it adapted (the first seconds count) */
    printf("  jitter 0..60 ms: target %d ms, concealed %u of %u, underruns %u, late %u\n", s.target_ms, h.lost_fec + h.lost_plc, h.played, s.underruns, s.late);
    tgl_jb_free(jb);
}

static void test_dtx(void)
{
    tgl_jb *jb = tgl_jb_new(NULL, 48000);
    uint8_t d[4] = { 0, 0, 0, 1 };
    tgl_jb_out o;
    int i, gaps = 0, packets = 0;
    int64_t now = 0;
    /* packets 0..9 with the time stamps of 0..9, then 10..19 with a 400 ms jump (contiguous sequence numbers): while they sit in the queue the
     * jump is reported as a GAP of exactly 400 ms */
    for (i = 0; i < 20; i++) CHECK(tgl_jb_put(jb, (uint16_t)i, 960u * (uint32_t)i + (i >= 10 ? 19200u : 0), d, 4, 960, now) == 0);
    for (i = 0; i < 25; i++) {
        tgl_jb_get(jb, now, &o);
        now += 20;
        if (o.kind == TGL_JB_GAP) { CHECK(o.samples == 19200); gaps++; }
        if (o.kind == TGL_JB_PACKET) packets++;
    }
    CHECK(gaps == 1 && packets == 20);
    tgl_jb_free(jb);

    /* a pause while the player is dry: no GAP afterwards (the player already played silence for that time) */
    jb = tgl_jb_new(NULL, 48000);
    now = 0;
    for (i = 0; i < 10; i++) { tgl_jb_put(jb, (uint16_t)i, 960u * (uint32_t)i, d, 4, 960, now); now += 20; }
    for (i = 0; i < 40; i++) { tgl_jb_get(jb, now, &o); now += 20; }        /* drains, conceals, rebuffers */
    for (i = 10; i < 20; i++) { tgl_jb_put(jb, (uint16_t)i, 960u * (uint32_t)i + 48000u, d, 4, 960, now); now += 20; }
    gaps = 0; packets = 0;
    for (i = 0; i < 30; i++) { tgl_jb_get(jb, now, &o); now += 20; gaps += o.kind == TGL_JB_GAP; packets += o.kind == TGL_JB_PACKET; }
    CHECK(gaps == 0 && packets == 10);
    tgl_jb_free(jb);
}

static void test_late_reset_args(void)
{
    tgl_jb *jb = tgl_jb_new(NULL, 48000);
    uint8_t d[4] = { 1, 2, 3, 4 }, big[TGL_JB_MAX_PAYLOAD + 1] = { 0 };
    tgl_jb_out o;
    tgl_jb_stats s;
    int i;
    int64_t now = 0;
    for (i = 0; i < 6; i++) tgl_jb_put(jb, (uint16_t)i, 960u * (uint32_t)i, d, 4, 960, now);
    for (i = 0; i < 4; i++) { tgl_jb_get(jb, now, &o); now += 20; }
    CHECK(tgl_jb_put(jb, 0, 0, d, 4, 960, now) == 1);               /* already played: late */
    CHECK(tgl_jb_put(jb, 5, 960 * 5, d, 4, 960, now) == 2);         /* still queued: duplicate */
    CHECK(tgl_jb_put(jb, 9, 0, big, sizeof big, 960, now) == -1 && tgl_jb_put(jb, 9, 0, d, 0, 960, now) == -1 && tgl_jb_put(jb, 9, 0, d, 4, 0, now) == -1 && tgl_jb_put(jb, 9, 0, NULL, 4, 960, now) == -1);
    tgl_jb_stats_get(jb, &s);
    CHECK(s.late == 1 && s.duplicate == 1);
    /* a jump of thousands: a new stream */
    CHECK(tgl_jb_put(jb, 40000, 0, d, 4, 960, now) == 0);
    tgl_jb_stats_get(jb, &s);
    CHECK(s.resets == 1);
    for (i = 0; i < 20; i++) { tgl_jb_put(jb, (uint16_t)(40001 + i), 960u * (uint32_t)(i + 1), d, 4, 960, now); now += 20; tgl_jb_get(jb, now, &o); }
    CHECK(o.kind == TGL_JB_PACKET || o.kind == TGL_JB_EMPTY);
    tgl_jb_free(jb);
    CHECK(tgl_jb_new(NULL, 100) == NULL);
}

static void test_drift(void)
{
    /* the sender's clock is 0.5 % fast: one packet more every 4 s. The queue must not grow without bound. */
    tgl_jb *jb = tgl_jb_new(NULL, 48000);
    tgl_jb_stats s;
    uint8_t d[4] = { 0, 0, 0, 0 };
    tgl_jb_out o;
    int64_t t;
    int id = 0, maxdepth = 0;
    double next_send = 0;
    for (t = 0; t < 60000; t += 10) {
        while (next_send <= (double)t) { tgl_jb_put(jb, (uint16_t)id, 960u * (uint32_t)id, d, 4, 960, t); id++; next_send += 19.9; }
        if (t % 20 == 0) {
            tgl_jb_get(jb, t, &o);
            tgl_jb_stats_get(jb, &s);
            if (t > 20000 && s.depth_ms > maxdepth) maxdepth = s.depth_ms;
        }
    }
    tgl_jb_stats_get(jb, &s);
    CHECK(s.dropped_fast > 5);
    CHECK(maxdepth < s.target_ms + 120);
    tgl_jb_free(jb);
}

static void test_fuzz(void)
{
    tgl_jb *jb = tgl_jb_new(NULL, 48000);
    uint8_t d[TGL_JB_MAX_PAYLOAD];
    int64_t now = 0;
    int i;
    unsigned seq = 0;
    rng = 99;
    for (i = 0; i < 1000000; i++) {
        unsigned r = rnd();
        now += r % 15;
        if (r % 3) {
            size_t len = 1 + rnd() % (TGL_JB_MAX_PAYLOAD + 8);
            unsigned k = rnd() % 100;
            seq = k < 70 ? seq + 1 : k < 85 ? seq - (rnd() % 5) : k < 98 ? seq + (rnd() % 30) : rnd();
            memset(d, (int)(rnd() & 255), sizeof d);
            (void)tgl_jb_put(jb, (uint16_t)seq, rnd() % 4 ? seq * 960u : rnd(), d, len, rnd() % 5 ? 960 : (rnd() % 200000), now);
        } else {
            tgl_jb_out o;
            tgl_jb_get(jb, now, &o);
            if (o.kind == TGL_JB_PACKET || o.kind == TGL_JB_LOST_FEC) { CHECK(o.data && o.len >= 1 && o.len <= TGL_JB_MAX_PAYLOAD); volatile uint8_t x = o.data[o.len - 1]; (void)x; }
            CHECK(o.kind == TGL_JB_EMPTY || o.samples > 0);
        }
        if (i % 250000 == 0) tgl_jb_reset(jb);
    }
    tgl_jb_free(jb);
}

int main(void)
{
    test_perfect();
    test_loss();
    test_reorder_dup();
    test_jitter();
    test_dtx();
    test_late_reset_args();
    test_drift();
    test_fuzz();
    printf("test_jitter: ok\n");
    return 0;
}
