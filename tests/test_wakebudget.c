/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Tests for the wake budget: unit cases, then hours of simulated chatty traffic against a model of the app's behaviour. */
#include "tgl_wakebudget.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static unsigned long long rng = 88172645463325252ULL;
static double urand(void)                                 /* xorshift64: deterministic */
{
    rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
    return ((rng >> 11) + 1) / 9007199254740994.0;
}
static double expo(double mean) { return -mean * log(urand()); }

static void unit(void)
{
    tgl_wb b;
    double until = -1;
    int i;
    tgl_wb_init(&b);
    CHECK(tgl_wb_count(&b, 100) == 0);
    CHECK(tgl_wb_decide(&b, 100, 1000, &until) == TGL_WB_SLEEP);
    for (i = 0; i < 6; i++) tgl_wb_record(&b, 100 + i);     /* 6 wakes: one more (7th) is still fine */
    CHECK(tgl_wb_count(&b, 106) == 6);
    CHECK(tgl_wb_decide(&b, 106, 1000, &until) == TGL_WB_SLEEP);
    tgl_wb_record(&b, 106);                                  /* 7th: sleeping armed could mean 8 + a timer wake = 9 */
    CHECK(tgl_wb_decide(&b, 107, 1000, &until) == TGL_WB_HOLD);
    CHECK(fabs(until - 400.0) < 1e-9);                       /* the oldest (t=100) leaves the window at 400 */
    CHECK(tgl_wb_decide(&b, 107, 400, &until) == TGL_WB_DISARMED);       /* not before the task must be over */
    CHECK(tgl_wb_decide(&b, 107, -2, &until) == TGL_WB_DISARMED);        /* the task is already over (the app passes 0 - 2) */
    CHECK(tgl_wb_decide(&b, 1000, -2, &until) == TGL_WB_SLEEP);
    CHECK(tgl_wb_decide(&b, 107, 400.5, &until) == TGL_WB_HOLD);
    CHECK(tgl_wb_count(&b, 399.9) == 7);
    CHECK(tgl_wb_count(&b, 400.0) == 6);                     /* exactly 300 s old: outside */
    CHECK(tgl_wb_decide(&b, 400.0, 1000, &until) == TGL_WB_SLEEP);
    /* clock stepped back by an hour: the old entries must not block us for an hour */
    CHECK(tgl_wb_count(&b, -3500) == 7);
    CHECK(tgl_wb_affordable_at(&b, -3500) <= -3500 + TGL_WB_WINDOW_S + 1e-9);
    tgl_wb_record(&b, -3500);                                /* clamped, list stays sorted */
    CHECK(b.t[b.n - 1] >= b.t[b.n - 2]);
    /* overflow of the ring keeps the newest */
    tgl_wb_init(&b);
    for (i = 0; i < 100; i++) tgl_wb_record(&b, i);
    CHECK(b.n == TGL_WB_MAX_EVENTS && b.t[b.n - 1] == 99);
}

typedef struct { unsigned max_all, max_socket; unsigned long wakes, socket_wakes, holds, disarms; double max_hold_over; } stats;

/* Model of the app. Packets arrive as a Poisson process (mean gap `gap`). Armed and asleep: a packet is a wake. A wake works
 * `work` s, then asks the budget: SLEEP (armed), HOLD (awake, packets cost nothing) or DISARMED (asleep, packets are only
 * read at the next timer/network wake). The timer wakes every 600 s, a network change on average every `netgap` s (0 = never);
 * both are wakes we cannot refuse. The task of a wake lasts `task` s, minus the 15 s safety margin and 2 s of ours. */
static stats sim(double hours, double gap, double task, double netgap, int timer, double work)
{
    stats s = {0};
    tgl_wb b, bs;                                          /* b: everything; bs: socket wakes only (for the bound on those) */
    double t = 0, horizon = hours * 3600, np = expo(gap), nt = timer ? 600 : 1e18, nn = netgap > 0 ? expo(netgap) : 1e18;
    int armed = 1;
    tgl_wb_init(&b); tgl_wb_init(&bs);
    while (t < horizon) {
        double start, end, until, tend;
        int by_socket = 0;
        if (armed && np <= nt && np <= nn) { t = np; by_socket = 1; }
        else if (nt <= nn) t = nt;
        else t = nn;
        if (t >= horizon) break;
        start = t;
        tgl_wb_record(&b, t);
        if (by_socket) { tgl_wb_record(&bs, t); s.socket_wakes++; }
        s.wakes++;
        { unsigned c = tgl_wb_count(&b, t), cs = tgl_wb_count(&bs, t);
          if (c > s.max_all) s.max_all = c;
          if (cs > s.max_socket) s.max_socket = cs; }
        tend = start + task - 15;
        end = start + work;
        for (;;) {
            tgl_wb_action a;
            while (np <= end) np += expo(gap);              /* read while awake */
            while (nt <= end) nt += 600;
            while (nn <= end) nn += expo(netgap);
            a = tgl_wb_decide(&b, end, tend - 2, &until);
            if (a == TGL_WB_SLEEP) { armed = 1; break; }
            if (a == TGL_WB_DISARMED) { armed = 0; s.disarms++; break; }
            s.holds++;
            end = until + 1;                                /* the client serves until just after the budget is back */
            if (end > tend) { double o = end - tend; if (o > s.max_hold_over) s.max_hold_over = o; }
            /* a timer or network wake in the middle of a hold is one more wake, recorded now */
            while (nt <= end || nn <= end) {
                double w = nt < nn ? nt : nn;
                tgl_wb_record(&b, w);
                s.wakes++;
                if (nt < nn) nt += 600; else nn += expo(netgap);
            }
            { unsigned c = tgl_wb_count(&b, end); if (c > s.max_all) s.max_all = c; }
        }
        t = end;
    }
    return s;
}

static void run(const char *name, double hours, double gap, double task, double netgap, int timer)
{
    stats s = sim(hours, gap, task, netgap, timer, 2.0);
    printf("  %-34s wakes %6lu (socket %5lu) holds %5lu disarmed %4lu  max/300s: all %u socket %u\n", name, s.wakes, s.socket_wakes,
           s.holds, s.disarms, s.max_all, s.max_socket);
    CHECK(s.max_socket <= TGL_WB_LIMIT - TGL_WB_RESERVE);   /* what we control is bound by the limit minus the reserve */
    CHECK(s.max_hold_over <= 0);                            /* a hold never runs past the end of the task */
    if (netgap <= 0) CHECK(s.max_all <= TGL_WB_LIMIT);      /* with the 600 s timer as the only other wake: never above 8 */
    CHECK(s.max_all < 15);                                  /* and far below what iOS kills for, even with network changes */
}

int main(void)
{
    double gaps[] = { 0.2, 1, 5, 20, 60, 200 }, tasks[] = { 20, 60, 180, 600 };
    unsigned i, j;
    unit();
    printf("simulation: 6 hours each, timer every 600 s\n");
    for (i = 0; i < sizeof gaps / sizeof gaps[0]; i++)
        for (j = 0; j < sizeof tasks / sizeof tasks[0]; j++) {
            char nm[64];
            snprintf(nm, sizeof nm, "gap %.1f s, task %.0f s", gaps[i], tasks[j]);
            run(nm, 6, gaps[i], tasks[j], 0, 1);
        }
    printf("with a network change every ~90 s on average, 12 hours:\n");
    run("gap 1 s, task 180 s, net 90 s", 12, 1, 180, 90, 1);
    run("gap 20 s, task 60 s, net 90 s", 12, 20, 60, 90, 1);
    printf("no timer at all (worst case for the socket bound), 12 hours:\n");
    run("gap 0.5 s, task 180 s", 12, 0.5, 180, 0, 0);
    printf("test_wakebudget: ok\n");
    return 0;
}
