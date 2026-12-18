/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* tgl_wakebudget: pure decision logic that keeps the app under iOS's limit on background wake-ups.
 *
 * WHY. iOS 6 kills a VoIP app that is resumed too often (exception 0xbad22222, roughly 15 wake-ups in 300 s). Every burst of
 * data on the watched socket costs one wake, and busy muted groups send data all the time. So the app counts its wakes and,
 * when the budget is nearly used up, does NOT go back to sleep with the socket watcher armed (the next packet would be one
 * more wake). It stays awake under the wake's background task and keeps serving the connection until a sleep is affordable
 * again. If the task is about to end before that happens, the watcher is left disarmed instead (the 600 s keep-alive timer
 * still wakes us): late notifications are better than a dead app.
 *
 * No clock, no threads, no allocation: the caller passes "now" (seconds, any monotone-ish origin) and holds its own lock. */
#ifndef TGL_WAKEBUDGET_H
#define TGL_WAKEBUDGET_H

#define TGL_WB_WINDOW_S   300.0     /* sliding window the iOS limit refers to */
#define TGL_WB_LIMIT      8         /* wakes we allow ourselves per window (iOS kills at about 15) */
#define TGL_WB_RESERVE    1         /* kept free for wakes we cannot refuse: the 600 s timer and network changes */
#define TGL_WB_MAX_EVENTS 32        /* ring size; older entries are forgotten (only ever makes the budget optimistic past 32) */

typedef struct {
    double t[TGL_WB_MAX_EVENTS];    /* wake times, ascending */
    unsigned n;
} tgl_wb;

typedef enum {
    TGL_WB_SLEEP = 0,               /* sleeping with the watcher armed is affordable */
    TGL_WB_HOLD,                    /* not yet: keep serving the connection awake until *until */
    TGL_WB_DISARMED                 /* not before the task ends: sleep with the watcher disarmed */
} tgl_wb_action;

void tgl_wb_init(tgl_wb *b);
/* A wake-up happened at `now` (any reason). A clock that went backwards is clamped to the newest entry. */
void tgl_wb_record(tgl_wb *b, double now);
/* Wakes in the window (now - 300, now]. Entries from the "future" (clock stepped back) count as happening now. */
unsigned tgl_wb_count(const tgl_wb *b, double now);
/* Earliest time at which sleeping armed is affordable: `now` if it already is. */
double tgl_wb_affordable_at(const tgl_wb *b, double now);
/* What to do when the work of a wake is done at `now` and the background task must be over by `task_end`.
 * HOLD sets *until (>= now) to the time to serve until, then call again. */
tgl_wb_action tgl_wb_decide(const tgl_wb *b, double now, double task_end, double *until);

#endif
