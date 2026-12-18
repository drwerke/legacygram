/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_wakebudget.h"
#include <string.h>

void tgl_wb_init(tgl_wb *b) { memset(b, 0, sizeof *b); }

void tgl_wb_record(tgl_wb *b, double now)
{
    if (b->n && now < b->t[b->n - 1]) now = b->t[b->n - 1];      /* keep the list sorted whatever the clock does */
    if (b->n == TGL_WB_MAX_EVENTS) {
        memmove(b->t, b->t + 1, (TGL_WB_MAX_EVENTS - 1) * sizeof b->t[0]);
        b->n--;
    }
    b->t[b->n++] = now;
}

/* An event is "in the window" when its (clamped) age is below the window length. */
static double eff(double t, double now) { return t > now ? now : t; }

unsigned tgl_wb_count(const tgl_wb *b, double now)
{
    unsigned i, c = 0;
    for (i = 0; i < b->n; i++)
        if (now - eff(b->t[i], now) < TGL_WB_WINDOW_S) c++;
    return c;
}

/* Sleeping armed means: the next packet wakes us at once, as wake number count+1. That must still fit under the limit, with
 * TGL_WB_RESERVE left for the wakes we cannot refuse. Counts only go down as time passes, so what is affordable now stays
 * affordable until that wake happens: no later check is needed. */
double tgl_wb_affordable_at(const tgl_wb *b, double now)
{
    unsigned c = tgl_wb_count(b, now), allowed = TGL_WB_LIMIT - TGL_WB_RESERVE - 1;     /* wakes we may already have */
    unsigned first = b->n - c;                                                          /* index of the oldest event in the window */
    if (c <= allowed) return now;
    /* the (c - allowed) oldest events in the window must expire; the last of them is at first + (c - allowed) - 1 */
    return eff(b->t[first + (c - allowed) - 1], now) + TGL_WB_WINDOW_S;
}

tgl_wb_action tgl_wb_decide(const tgl_wb *b, double now, double task_end, double *until)
{
    double at = tgl_wb_affordable_at(b, now);
    if (at <= now) return TGL_WB_SLEEP;
    if (at < task_end) {                                          /* the budget comes back while the task is still ours */
        if (until) *until = at;
        return TGL_WB_HOLD;
    }
    return TGL_WB_DISARMED;
}
